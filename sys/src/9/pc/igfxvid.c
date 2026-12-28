/*
 * H.264 decoding on the video engine (MFX) of Sandy Bridge and Skylake
 * graphics, for devdraw's video file. The engine has a ring of its own, set up
 * here; the registers and the GTT are igfxtri.c's. mfxavc.c makes a
 * frame's commands.
 *
 * It decodes into its own frames, NV12 in Y tiles, which only the
 * commands and copy see. The last-level cache is shared, so its
 * memory is kernel memory, read without flushes.
 *
 * How the ring is driven: Linux's i915, intel_ring_submission.c and
 * gen6_engine_cs.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <avc.h>
#include "mfx.h"
#include "../port/video.h"

extern ulong	igfxvideo(u32int**, int*, int*);
extern void	igfxmap(ulong, void*, ulong);

enum {
	Psmi	= 0x12050/4,	/* bit 0, masked: no idle messages; bit 3: asleep */
	Rncid	= 0x12198/4,
	Rtail	= 0x12030/4,
	Rhead	= 0x12034/4,
	Rstart	= 0x12038/4,
	Rctl	= 0x1203c/4,
	Ipehr	= 0x12068/4,
	Acthd	= 0x12074/4,
	Eir	= 0x120b0/4,
	Instpm	= 0x120c0/4,
	Hwspga	= 0x14080/4,
	/* Gen9 (igfx9.c) */
	Fwake	= 0xa270/4,	/* the video engine's forcewake, and its ack */
	Fwack	= 0xd88/4,
	Hwspga9	= 0x12080/4,
	Mimode	= 0x1209c/4,
	Resetctl	= 0x120d0/4,	/* masked: 0 asks for a reset, 1 ready for it */
	Gfxmode	= 0x1229c/4,
	Mtcr	= 0x4264/4,	/* 1 drops the engine's translations */
	Mocs	= 0xc900/4,
	Gdrst	= 0x941c/4,	/* bit 2 resets the video engine */
	Tlbinval	= 1<<9,
	Syncflush	= 1<<5,

	Nstream	= 2,
	Ringsz	= 4096,
	/* bytes in the status page */
	Seqno	= 0x30*4,	/* the last frame done */
	Tstamp	= 0x400,	/* when each stream's frame started and ended, 8 bytes each */

	/* graphics addresses, from vd.ga */
	Hws	= Ringsz,
	Fixed	= 2*4096,
	Streams	= 1<<20,
	Streamsz	= 127<<20,

	Maxmb	= 128,	/* a side: motion vectors are kept 128 to a row */
	Maxbatch	= Mfxlen(Avcmaxslice)*4,
	Maxreset	= 3,	/* resets close together, then off */
	Resetgap	= 60,	/* seconds */
};

typedef struct Stream Stream;
struct Stream
{
	Video	*v;
	int	i;	/* in vd.stream */
	ulong	ga, next, end;	/* its graphics addresses, and those not yet used */
	uchar	*mem[2*Avcmaxsurf+8];
	int	nmem;
	uchar	*surf[Avcmaxsurf];
	u32int	*batch;
	ulong	batchga;
	Mfxaddr	a;
	int	grey[Avcmaxsurf];
	int	busy;		/* a frame is being decoded, */
	u32int	seq;	/* this one */
	Avcpic	pic;
	Avcslice	slice[Avcmaxslice];
};

static struct {
	QLock;
	int	init;	/* 1 ready, -1 off, 0 to start */
	int	stuck;	/* a reset failed: its memory is not ours to free */
	int	resets;
	uvlong	lastreset;	/* fastticks */
	u32int	*mmio;
	int	swizzle;
	int	gen;	/* 6 or 9 */
	ulong	ga;
	uchar	*fixed;	/* the ring and the status page */
	u32int	seq;	/* the last frame's */
	Stream	*stream[Nstream];
} vd;

#define	status(o)	(*(u32int*)(vd.fixed + Hws + (o)))

/* wait up to a ms for the bits of register r to be v */
static int
regwait(int r, u32int bits, u32int v)
{
	int i;

	for(i = 0; i < 1000; i++){
		if((vd.mmio[r] & bits) == v)
			return 0;
		microdelay(1);
	}
	return -1;
}

/* the status page set and old translations dropped */
static void
engine6(void)
{
	u32int *m;

	m = vd.mmio;
	m[Hwspga] = vd.ga + Hws;
	USED(m[Hwspga]);
	m[Instpm] = (Tlbinval|Syncflush)<<16 | Tlbinval | Syncflush;
	if(regwait(Instpm, Syncflush, 0) < 0)
		print("igfx: the video engine's TLB invalidation did not finish\n");
}

static void
engine9(void)
{
	u32int *m;

	m = vd.mmio;
	m[Gfxmode] = (1<<15 | 1<<3)<<16;
	m[Mimode] = 1<<8<<16;
	m[Mocs+1] = 3<<4 | 2<<2 | 3;	/* in the LLC */
	m[Hwspga9] = vd.ga + Hws;
	USED(m[Hwspga9]);
	m[Mtcr] = 1;
	if(regwait(Mtcr, 1, 0) < 0)
		print("igfx: the video engine's TLB invalidation did not finish\n");
}

/* start the ring: 0, or -1 */
static int
ringinit(void)
{
	u32int *m;

	m = vd.mmio;
	if(vd.gen == 9){
		m[Fwake] = 1<<16 | 1;
		if(regwait(Fwack, 1, 1) < 0){
			print("igfx: the video engine does not wake up\n");
			return -1;
		}
	}
	/* a kernel before a reboot may have left it on; idle, it is ours to take */
	if(m[Rctl] & 1){
		if((m[Rhead] & 0x1FFFFC) != (m[Rtail] & 0x1FFFF8)){
			print("igfx: the video ring is busy\n");
			return -1;
		}
		m[Rctl] = 0;
		USED(m[Rctl]);
	}
	if(vd.gen == 9)
		engine9();
	else
		engine6();
	m[Rhead] = 0;
	m[Rtail] = 0;
	m[Rstart] = vd.ga;
	m[Rctl] = 1;	/* enabled, one page */
	if(regwait(Rctl, 1, 1) < 0){
		print("igfx: the video ring did not start\n");
		return -1;
	}
	return 0;
}

/*
 * MI_FLUSH_DW, which then stores at offset o of the status page: v if
 * what is 1, the time if 3.
 */
static u32int*
flush(u32int *r, u32int bits, int what, int o, u32int v)
{
	if(vd.gen == 9){
		*r++ = 0x26<<23 | what<<14 | bits | 2;
		*r++ = vd.ga + Hws + o | 1<<2;	/* in the GTT */
		*r++ = 0;
	}else{
		*r++ = 0x26<<23 | 1<<21 | what<<14 | bits | 1;
		*r++ = o | 1<<2;
	}
	*r++ = v;
	return r;
}

/* run stream s's batch, and have its number stored when it is done */
static void
run(Stream *s)
{
	u32int *r, *r0, *m;
	int t, ts;

	m = vd.mmio;
	r0 = (u32int*)vd.fixed;
	t = m[Rtail]/4;
	if(t + 20 > Ringsz/4){
		while(t < Ringsz/4)
			r0[t++] = 0;
		t = 0;
	}
	r = r0 + t;
	ts = Tstamp + 16*s->i;
	s->seq = ++vd.seq;
	s->busy = 1;
	r = flush(r, 1<<18 | 1<<7, 3, ts, 0);	/* TLB and video caches dropped */
	*r++ = 0x31<<23 | (vd.gen == 9 ? 1 : 2<<6);	/* MI_BATCH_BUFFER_START, in the GTT */
	*r++ = s->batchga;
	if(vd.gen == 9)
		*r++ = 0;
	r = flush(r, 0, 3, ts+8, 0);
	r = flush(r, 0, 1, Seqno, s->seq);
	if((r-r0) & 1)
		*r++ = 0;
	t = r-r0;
	coherence();

	if(vd.gen == 9){
		m[Rtail] = (t*4) % Ringsz;
		USED(m[Rtail]);
		return;
	}
	/* each move of the tail has to wake the ring first (gen6_bsd_submit_request) */
	m[Psmi] = 1<<16 | 1;
	m[Rncid] = 0;
	m[Rncid+1] = 0;
	if(regwait(Psmi, 1<<3, 0) < 0)
		print("igfx: the video ring does not wake up\n");
	m[Rtail] = (t*4) % Ringsz;
	USED(m[Rtail]);
	m[Psmi] = 1<<16;
}

/* the engine hangs: reset it, and count the frames in it as done */
static void
hang(Stream *s)
{
	u32int *m;
	uvlong t;

	m = vd.mmio;
	print("igfx: the video engine did not finish frame %ud in 2 s: head %#ux tail %#ux acthd %#ux (batch %#lux) ipehr %#ux eir %#ux\n",
		s->seq, m[Rhead], m[Rtail], m[Acthd], s->batchga, m[Ipehr], m[Eir]);
	t = fastticks(nil);
	if(fastticks2us(t - vd.lastreset) > Resetgap*1000000ULL)
		vd.resets = 0;
	vd.lastreset = t;
	vd.init = 0;
	if(vd.gen == 9){
		m[Resetctl] = 1<<16 | 1;
		regwait(Resetctl, 1<<1, 1<<1);
	}
	m[Gdrst] = 1<<2;
	if(regwait(Gdrst, 1<<2, 0) < 0){
		print("igfx: video off, the engine did not come out of reset\n");
		vd.init = -1;
		vd.stuck = 1;
	}else if(++vd.resets > Maxreset){
		print("igfx: video off, after %d resets\n", vd.resets-1);
		vd.init = -1;
	}
	if(vd.gen == 9)
		m[Resetctl] = 1<<16;
	status(Seqno) = vd.seq;
}

static int
done(Stream *s)
{
	return (int)(status(Seqno) - s->seq) >= 0;
}

static void
vidwait(Video *v, int)
{
	Stream *s;
	uvlong *ts, t0, ns;
	int bad;

	s = v->aux;
	if(!s->busy)
		return;
	bad = 0;
	t0 = fastticks(nil) + us2fastticks(2000000);	/* 2 s; signed, as in igfxtri's waitseq */
	while(!done(s)){
		if((vlong)(fastticks(nil) - t0) > 0){
			qlock(&vd);
			if(!done(s)){
				hang(s);
				bad = 1;
			}
			qunlock(&vd);
			break;
		}
		while(waserror())	/* a note does not cut it short */
			;
		tsleep(&up->sleep, return0, nil, 1);
		poperror();
	}
	s->busy = 0;
	v->frames++;
	if(bad)
		v->bad++;
	else{
		ts = (uvlong*)(vd.fixed + Hws + Tstamp + 16*s->i);
		ns = (u32int)(ts[1] - ts[0]);	/* the low words: right across a wrap */
		if(vd.gen == 9)
			ns = ns*1000/12;	/* 12 MHz */
		else
			ns *= 640;	/* an 80 ns counter without its low 3 bits */
		v->busy += ns;
		qlock(&vd);
		videodev->busy += ns;
		qunlock(&vd);
	}
}

/* n bytes of zeroed memory for stream s: their graphics address, or 0 */
static ulong
alloc(Stream *s, ulong n, uchar **p)
{
	uchar *q;
	ulong ga;

	n = (n + BY2PG-1) & ~(BY2PG-1);
	if(n > s->end - s->next || s->nmem == nelem(s->mem))
		return 0;
	q = mallocalign(n, BY2PG, 0, 0);
	if(q == nil)
		return 0;
	memset(q, 0, n);
	s->mem[s->nmem++] = q;
	if(p != nil)
		*p = q;
	ga = s->next;
	s->next += n;
	igfxmap(ga, q, n);
	return ga;
}

static void
vidclose(Video *v)
{
	Stream *s;
	int i;

	s = v->aux;
	qlock(&vd);
	vd.stream[s->i] = nil;
	qunlock(&vd);
	if(!vd.stuck)
		for(i = 0; i < s->nmem; i++)
			free(s->mem[i]);
	free(s);
	v->aux = nil;
}

static char*
vidopen(Video *v)
{
	Stream *s;
	ulong ga, surfsz;
	int i, mb;

	if(v->mbw > Maxmb || v->mbh > Maxmb)
		return "video frame too big";
	if(v->nsurf > Avcmaxsurf)
		return "too many video surfaces";
	ga = igfxvideo(&vd.mmio, &vd.swizzle, &vd.gen);
	if(ga == 0 || vd.init < 0)
		return "no video engine";
	if(vd.fixed == nil){
		if((vd.fixed = mallocalign(Fixed, BY2PG, 0, 0)) == nil)
			return Enomem;
		memset(vd.fixed, 0, Fixed);
		vd.ga = ga;
		igfxmap(ga, vd.fixed, Fixed);
	}
	if((s = mallocz(sizeof *s, 1)) == nil)
		return Enomem;
	s->v = v;
	qlock(&vd);
	for(i = 0; i < Nstream; i++)
		if(vd.stream[i] == nil)
			break;
	if(i == Nstream){
		qunlock(&vd);
		free(s);
		return "video engine in use";
	}
	vd.stream[i] = s;
	qunlock(&vd);
	s->i = i;
	s->ga = s->next = vd.ga + Streams + i*Streamsz;
	s->end = s->ga + Streamsz;
	v->aux = s;

	mb = v->mbw*v->mbh;
	s->a.gen = vd.gen;
	s->a.pitch = (v->mbw*16 + 127) & ~127;
	s->a.uvrow = (v->mbh*16 + 31) & ~31;
	surfsz = s->a.pitch*(s->a.uvrow + ((v->mbh*8 + 31) & ~31));
	for(i = 0; i < v->nsurf; i++){
		s->a.surf[i] = alloc(s, surfsz, &s->surf[i]);
		s->a.mv[i] = alloc(s, Mfxmvsize(v->mbh), nil);
		if(s->a.surf[i] == 0 || s->a.mv[i] == 0)
			goto Nomem;
	}
	v->maxparam = Avcparamsz;
	v->maxdata = mb*400 + 64*1024;	/* no macroblock takes more than 400 bytes */
	s->a.intra = alloc(s, Mfxrow(v->mbw), nil);
	s->a.deblock = alloc(s, Mfxrow(v->mbw), nil);
	s->a.bsd = alloc(s, Mfxrow(v->mbw), nil);
	s->a.mpr = alloc(s, Mfxrow(v->mbw), nil);
	s->a.data = alloc(s, v->maxdata + BY2PG, &v->data);	/* the engine reads ahead */
	s->batchga = alloc(s, Maxbatch, (uchar**)&s->batch);
	if(s->a.intra == 0 || s->a.deblock == 0 || s->a.bsd == 0 || s->a.mpr == 0
	|| s->a.data == 0 || s->batchga == 0)
		goto Nomem;
	return nil;

Nomem:
	vidclose(v);
	return Enomem;
}

static char*
viddecode(Video *v, uchar *param, ulong nparam, ulong ndata)
{
	Stream *s;

	s = v->aux;
	s->pic.mbw = v->mbw;
	s->pic.mbh = v->mbh;
	if(avcunpack(param, nparam, ndata, &s->pic, s->slice, v->nsurf) < 0)
		return "bad video parameters";
	if(mfxavc(s->batch, Maxbatch/4, &s->pic, s->slice, &s->a) < 0)
		return "bad video frame";
	s->grey[s->pic.surf] = s->pic.grey;
	qlock(&vd);
	if(vd.init == 0)
		vd.init = ringinit() < 0 ? -1 : 1;
	if(vd.init < 0){
		qunlock(&vd);
		return "no video engine";
	}
	run(s);
	qunlock(&vd);
	return nil;
}

/*
 * Row y of a frame's memory, its first n bytes, rounded up to 16. A Y
 * tile is 4K: 128 bytes by 32 rows, in columns 16 bytes wide; with
 * swizzling, address bit 6 is xored with bit 9.
 */
static void
tilerow(uvlong *d, uchar *t, int pitch, int y, int n)
{
	ulong o, x;
	uvlong *q;

	t += (y & ~31)*pitch;
	for(x = 0; x < n; x += 16){
		o = (x & ~127)*32 + (x & 127)*32 + (y & 31)*16;
		if(vd.swizzle)
			o ^= o>>3 & 64;
		q = (uvlong*)(t + o);
		*d++ = q[0];
		*d++ = q[1];
	}
}

/* every other byte of x, in the low four */
static u32int
evens(uvlong x)
{
	x &= 0x00FF00FF00FF00FFULL;
	x = (x | x>>8) & 0x0000FFFF0000FFFFULL;
	return x | x>>16;
}

/* the part of a frame at p, the size of image y, to three planes */
static void
vidcopy(Video *v, int surf, Point p, Memimage *y, Memimage *cb, Memimage *cr)
{
	uvlong row[Maxmb*16/8];
	u32int u4[Maxmb*8/4], v4[Maxmb*8/4];
	Stream *s;
	uchar *t;
	int i, j, dx, dy;

	s = v->aux;
	t = s->surf[surf];
	dx = Dx(y->r);
	dy = Dy(y->r);
	for(j = 0; j < dy; j++){
		tilerow(row, t, s->a.pitch, p.y+j, p.x+dx);
		memmove(byteaddr(y, addpt(y->r.min, Pt(0, j))), (uchar*)row + p.x, dx);
	}
	dx = Dx(cb->r);
	dy = Dy(cb->r);
	for(j = 0; j < dy; j++){
		if(s->grey[surf]){
			memset(u4, 128, sizeof u4);
			memset(v4, 128, sizeof v4);
		}else{
			tilerow(row, t, s->a.pitch, s->a.uvrow + p.y/2 + j, p.x + 2*dx);
			for(i = 0; i < (p.x + 2*dx + 7)/8; i++){
				u4[i] = evens(row[i]);
				v4[i] = evens(row[i]>>8);
			}
		}
		memmove(byteaddr(cb, addpt(cb->r.min, Pt(0, j))), (uchar*)u4 + p.x/2, dx);
		memmove(byteaddr(cr, addpt(cr->r.min, Pt(0, j))), (uchar*)v4 + p.x/2, dx);
	}
}

static Videodev igfxvid = {
	"h264",
	vidopen,
	vidclose,
	vidcopy,
	viddecode,
	vidwait,
};

void
igfxvidlink(void)
{
	static int did[] = {0x0102, 0x0106, 0x0112, 0x0116, 0x0122, 0x0126, 0x1916};	/* igfxtri.c's */
	int i;

	for(i = 0; i < nelem(did); i++)
		if(pcimatch(nil, 0x8086, did[i]) != nil)
			videodev = &igfxvid;
}
