/*
 * Triangles ('T') on the render engine of Intel graphics, Gen6
 * (igfx6.c) and Gen9 (igfx9.c), as draw3d's protocol §7.1 maps them: the vertex shader off, so a fetched vertex is the vertex URB
 * entry; clipping, the perspective divide and the viewport transform
 * off; 4 subpixel bits, which make the coverage memdraw's.
 *
 * The GPU draws into memdraw's own pixels. The last-level cache is
 * shared, so the pages of an image are mapped into the graphics
 * translation table (GTT) for the call, with no copy and no
 * read-back. The CPU waits for each batch, so between calls imagmem
 * may move blocks freely. The depth buffer is the exception: the
 * GPU draws depth only Y-tiled, so it keeps a tiled copy, and
 * memsync brings memdraw's copy up to date when memdraw touches it.
 * On Gen6 so are colour targets that depth or a program is drawn
 * with (tiletarget).
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"
#include "../../libmemdraw/prog.h"
#include "igfx3d.h"

extern int (*gputri)(Memtriparam*, Rectangle, Point);
extern int (*gpuverts)(Memtriparam*, Rectangle, Point);
extern int gpuleft(char*);
extern int (*gpudraw)(Memdrawparam*);
extern int (*gpuyuv)(Memyuvparam*, Rectangle);
extern int hwaccel;
extern void (*gpuflush)(void);
extern int gpu2d;
extern ulong gpu2ddraws, gpu2dcalls;

struct Igfx ig;

/*
 * Draws of an opaque colour through a GREY8 mask (the glyphs of an
 * anti-aliased font), all with the same dst, mask and colour, queued
 * to go out as one batch: a batch a glyph would be slower than
 * memdraw. They go out before anything else touches dst or writes the
 * mask (dqtouch, at memsync), and before the screen is shown.
 */
enum {
	Far	= 1<<24,	/* where a program's u, v end */

	Maxq	= 2048,
	Mindraw	= 64*64,	/* pixels: below, one draw is left to memdraw */
};

typedef struct Dqent Dqent;
struct Dqent
{
	Rectangle	r;
	Point	mp;
};

static struct {
	Memimage	dst, src, mask;	/* copies: their clipr may change */
	ulong	srgba;
	Rectangle	bbox;	/* of the r's */
	int	n;
	int	replay;	/* memdraw draws them: igfxdraw stays out */
	Dqent	e[Maxq];
} dq;

static void	dqflush(void);
static void	dqtouch(Memdata*, int);

static float
uf(u32int u)
{
	union { float f; u32int u; } x;

	x.u = u;
	return x.f;
}

u32int
fu(float f)
{
	u32int u;

	memmove(&u, &f, 4);
	return u;
}

/* GTT entries for the kernel pages of [p, e), from graphics address ga */
static void
gttwrite(ulong ga, uintptr p, uintptr e)
{
	ulong i;

	i = ga/BY2PG;
	for(p &= ~(uintptr)(BY2PG-1); p < e; p += BY2PG)
		ig.gen->setgtt(i++, PADDR(p));
	USED(ig.gtt[0]);	/* posted: read one back */
	/* and drop the GPU's old translations (GFX_FLSH_CNTL, i915_ggtt_flush) */
	ig.mmio[Gttflush] = 1;
	USED(ig.mmio[Gttflush]);
}

static void
gttmap(ulong ga, uintptr p, uintptr e)
{
	gpuidle();		/* nothing in flight uses the old entries */
	gttwrite(ga, p, e);
	ig.gen->tlbinval();
}

/*
 * The engine reads ahead, past the end of what it is given, so it
 * uses entries next to an image's before anything is mapped there.
 * Until then they hold what was in them at power on, or what a kernel
 * before a kexec left: some are valid and lead to no memory at all,
 * and a read there stops the whole machine. Have every entry the
 * images' mappings may come to use lead to one page, all zeros.
 */
static int
gttfill(void)
{
	void *p;
	ulong i;

	p = mallocalign(BY2PG, BY2PG, 0, 0);
	if(p == nil)
		return -1;
	memset(p, 0, BY2PG);
	for(i = Gmaps/BY2PG; i < ig.ngtt; i++)
		ig.gen->setgtt(i, PADDR(p));
	USED(ig.gtt[0]);
	ig.mmio[Gttflush] = 1;
	USED(ig.mmio[Gttflush]);
	return 0;
}

static int	waitseq(u32int);
static void	hangdump(u32int);
int	igfxbltpending(void);
void	igfxbltwait(void);

/* an image lets go of its mapping */
static void
gdrop(Gmap **o)
{
	if(*o != nil){
		(*o)->owner = nil;
		*o = nil;
	}
}

/*
 * Take back the oldest mapping's space, after its last batch: 0, or -1.
 * One that the call being made uses stays: the next space is past it,
 * and it is the last to come round again. So does one of a call that
 * was left to memdraw half way, which looks the same.
 */
static int
gevict(void)
{
	Gmap *m;

	m = ig.ghead;
	if((int)(m->seq - ig.seq) > 0){
		ig.gnext = m->ga + m->n;
		if(m->next != nil){
			ig.ghead = m->next;
			m->next = nil;
			ig.gtail->next = m;
			ig.gtail = m;
		}
		return 0;
	}
	if(waitseq(m->seq) < 0)
		return -1;
	if(m->owner != nil)
		*m->owner = nil;
	ig.ghead = m->next;
	if(ig.ghead == nil)
		ig.gtail = nil;
	free(m);
	return 0;
}

/*
 * Map the pages [p0, p1) for *o. The space is taken in turn, and
 * what lies there was mapped longest ago, so the list stays in the
 * order of the addresses from gnext on, round to the start. The
 * space is not in use, so the batches in flight need not finish; the
 * next batch drops the GPU's old translations and texture cache
 * (mkbatch's TLB invalidation).
 */
static Gmap*
gmapnew(Gmap **o, uintptr p0, uintptr p1)
{
	Gmap *m;
	ulong n;
	int round;

	n = p1 - p0;
	if(n > ig.ghi - ig.glo)
		return nil;
	round = 0;
	for(;;){
		m = ig.ghead;
		if(n > ig.ghi - ig.gnext){
			if(m == nil || m->ga < ig.gnext){
				if(++round > 2)
					return nil;	/* no room between those in use */
				ig.gnext = ig.glo;
				continue;
			}
		}else if(m == nil || m->ga < ig.gnext || m->ga >= ig.gnext + n)
			break;
		if(gevict() < 0)
			return nil;
	}
	m = malloc(sizeof *m);
	if(m == nil)
		return nil;
	m->ga = ig.gnext;
	m->n = n;
	m->p0 = p0;
	m->p1 = p1;
	m->seq = ig.seq;
	m->owner = o;
	m->next = nil;
	gttwrite(m->ga, p0, p1);
	ig.gnext += n;
	if(ig.gtail != nil)
		ig.gtail->next = m;
	else
		ig.ghead = m;
	ig.gtail = m;
	*o = m;
	return m;
}

/*
 * The graphics address of the bytes [a, a+n) of an image's pixels,
 * in the aperture, or in its mapping *o, made if it does not hold
 * them; ~0 if they can't be mapped. The mapping is the next batch's
 * until gstamp.
 */
static ulong
gaddr(Gmap **o, uchar *a, ulong n)
{
	uintptr p0, p1, v;
	Gmap *m;

	v = (uintptr)ig.scr->vaddr;
	if(v != 0 && (uintptr)a >= v && (uintptr)a + n <= v + ig.scr->apsize)
		return ig.scr->paddr - ig.apbase + ((uintptr)a - v);
	if((uintptr)a < KZERO)
		return ~0;
	p0 = (uintptr)a & ~(uintptr)(BY2PG-1);
	p1 = ((uintptr)a + n + BY2PG-1) & ~(uintptr)(BY2PG-1);
	m = *o;
	if(m == nil || p0 < m->p0 || p1 > m->p1){
		gdrop(o);
		if((m = gmapnew(o, p0, p1)) == nil)
			return ~0;
	}
	m->seq = ig.seq + 1;
	return m->ga + ((uintptr)a - m->p0);
}

/* the GPU is done with what *o maps, which is about to go */
void
gunmap(Gmap **o)
{
	u32int s;

	if(*o == nil)
		return;
	s = (*o)->seq;
	if((int)(s - ig.seq) > 0)	/* of a call that was not made */
		s = ig.seq;
	waitseq(s);
	gdrop(o);
}

/* the mapping was used by the batches up to the last one sent */
static void
gstamp(Gmap *m)
{
	if(m != nil)
		m->seq = ig.seq;
}

/* the image's Hw, made if it has none; nil if it can't be */
static Hw*
gethw(Memdata *md)
{
	if(md->hw == nil)
		md->hw = mallocz(sizeof(Hw), 1);
	return md->hw;
}

/*
 * Wait for batch n, the last that matters. memsyncall goes off once
 * none is in flight.
 */
static int
batchwait(u32int n)
{
	if(waitseq(n) < 0)
		return -1;
	if(ig.init > 0 && (int)(((u32int*)gpage(Hws))[Seqno] - ig.seq) >= 0)
		memsyncall = igfxbltpending() != 0 || dq.n != 0;
	return 0;
}

/* for those that drew on or with an image: one with no Hw never was */
static int
hwwait(Hw *h)
{
	return batchwait(h != nil ? h->seq : 0);
}

/* before it is read, only for those that drew on it */
static int
hwdrawn(Hw *h)
{
	return batchwait(h != nil ? h->drawn : 0);
}

/* the image's depth copy, if any */
static Zcopy*
zof(Memdata *md)
{
	Hw *h;

	h = md->hw;
	return h != nil ? h->z : nil;
}

/* its tiled copy's, if a colour target */
static Zcopy*
cof(Memdata *md)
{
	Hw *h;

	h = md->hw;
	return h != nil ? h->c : nil;
}

/*
 * Wait for the batch numbered s: 0, or -1 if none finished in 2 s.
 * Then the engine is reset, the batches in flight count as done (what
 * they drew may be partly lost), and igfxgo starts it again on the next
 * call. After Maxreset resets each within Resetgap seconds of the
 * one before, or a failed one, the driver stays off: a client that
 * hangs the engine again and again would stall the screen 2 s each
 * time. Hangs farther apart start the count again. The engine is
 * reset before it is left off, so that a kernel booted after (fshalt
 * -r) finds the ring idle and can take it.
 * The process may move to another processor, whose fastticks can be
 * behind: the time left is signed.
 * The batches in flight may touch any image, and memsyncall has
 * memdraw call igfxsync, which waits, before it touches one.
 */
static int
waitseq(u32int s)
{
	u32int *h, done;
	uvlong t0;
	int i;

	if(ig.init < 0)
		return -1;
	h = gpage(Hws);
	done = h[Seqno];
	t0 = fastticks(nil) + us2fastticks(2000000);	/* 2 s */
	for(i = 0;; i++){
		if((int)(h[Seqno] - s) >= 0)
			return 0;
		if((i & 1023) == 1023){
			if(h[Seqno] != done){
				done = h[Seqno];
				t0 = fastticks(nil) + us2fastticks(2000000);
			}
			if((vlong)(fastticks(nil) - t0) > 0)
				break;
			if(islo())
				sched();
		}
	}
	print("igfx: the 3D engine did not finish batch %ud in 2 s: head %#ux tail %#ux acthd %#ux ipehr %#ux eir %#ux\n",
		s, ig.mmio[Rhead], ig.mmio[Rtail], ig.mmio[Acthd], ig.mmio[Ipehr], ig.mmio[Eir]);
	print("igfx: last done %ud, last sent %ud\n", h[Seqno], ig.seq);
	hangdump(ig.mmio[Acthd]);
	memsyncall = dq.n != 0;
	t0 = fastticks(nil);
	if(ig.resets > 0 && fastticks2us(t0 - ig.lastreset) > Resetgap*1000000ULL)
		ig.resets = 0;
	ig.lastreset = t0;
	/* reset even to turn off: a hung ring left to the next kernel keeps 3D off there too */
	if(ig.gen->reset() < 0){
		print("igfx: 3D off, the engine did not come out of reset\n");
		ig.init = -1;
		return -1;
	}
	if(++ig.resets > Maxreset){
		print("igfx: 3D off, after %d resets\n", ig.resets-1);
		ig.init = -1;
		return -1;
	}
	h[Seqno] = ig.seq;
	memset(ig.pend, 0, sizeof ig.pend);
	ig.init = 0;
	print("igfx: the 3D engine reset, %d of %d\n", ig.resets, Maxreset);
	return -1;
}

void	igfxclkup(void);

/* wait for every batch; blits (vgaigfx) keep memsyncall set */
int
gpuidle(void)
{
	if(!memsyncall)
		return 0;
	if(waitseq(ig.seq) < 0)
		return -1;
	memsyncall = igfxbltpending() != 0 || dq.n != 0;
	return 0;
}

/*
 * A batch's time from its start and end timestamps. The counter is
 * 36 bits (about 92 minutes): a batch across its wrap
 * would count as 2^64 less a little, and gpubusy would go back.
 */
static uvlong
tdiff(uvlong *t)
{
	return (t[1] - t[0]) & ((1ULL<<36) - 1);
}

/* wait for the slot's last batch, before filling it */
static int
slotfree(void)
{
	uvlong *t;

	if(waitseq(ig.slotseq[ig.slot]) < 0)
		return -1;
	if(ig.pend[ig.slot]){
		t = (uvlong*)((uchar*)gpage(Hws) + Tstamp + 16*ig.slot);
		ig.busy += tdiff(t);
		ig.pend[ig.slot] = 0;
	}
	return 0;
}

/* vgactl's gpubusy: the batches' time on the GPU, done ones still in their slots too */
static uvlong
igfxbusy(void)
{
	u32int *h;
	uvlong *t, b;
	int s;

	h = gpage(Hws);
	b = ig.busy;
	for(s = 0; s < Nslot; s++){
		t = (uvlong*)((uchar*)h + Tstamp + 16*s);
		if(ig.pend[s] && (int)(h[Seqno] - ig.slotseq[s]) >= 0)
			b += tdiff(t);
	}
	return b*10000/ig.gen->mhz10;
}

/* start the batch of n dwords in the slot, and move to the next */
static void
run(int n)
{
	u32int *r;

	if(n*4 > State-Batch)
		panic("igfx: batch too long");
	igfxbltwait();		/* the batch may touch the screen */
	r = gpage(Ring);
	if(ig.tail + ig.gen->nring > Ringsz/4){
		while(ig.tail < Ringsz/4)
			r[ig.tail++] = 0;
		ig.tail = 0;
	}
	ig.seq++;
	ig.gen->submit(r + ig.tail);
	ig.tail = (ig.tail + ig.gen->nring) % (Ringsz/4);
	coherence();
	ig.mmio[Rtail] = ig.tail*4;
	ig.slotseq[ig.slot] = ig.seq;
	ig.pend[ig.slot] = 1;
	ig.slot = (ig.slot + 1) % Nslot;
	igfxclkup();
	memsyncall = 1;
}

static int
igfxinit(void)
{
	static Igen *gen[] = { &igfx6, &igfx9 };
	VGAscr *scr;
	char *s;
	int i;

	if((s = getconf("*igfx3d")) != nil && atoi(s) == 0)
		return -1;
	scr = &vgascreen[0];
	if(scr->dev == nil || strcmp(scr->dev->name, "igfx") != 0 || scr->mmio == nil)
		return -1;
	ig.scr = scr;
	ig.pci = scr->pci;
	ig.mmio = (u32int*)scr->mmio;
	ig.apbase = scr->pci->mem[2].bar & ~0xFULL;
	for(i = 0; i < nelem(gen); i++)
		if(gen[i]->wake() == 0)
			break;
	if(i == nelem(gen))
		return -1;
	ig.gen = gen[i];
	if((uvlong)ig.ngtt*BY2PG < (uvlong)Gmaps + Gmapmin){
		print("igfx: a GTT of %lud pages is too small\n", ig.ngtt);
		return -1;
	}
	/*
	 * A kernel before a reboot (fshalt -r) may have left the ring
	 * on; idle, it is ours to take. A busy one is left alone: a
	 * reset of a ring hung across a kexec hung the machine.
	 */
	if(ig.mmio[Rctl] & 1){
		if((ig.mmio[Rhead] & 0x1FFFFC) != (ig.mmio[Rtail] & 0x1FFFF8)){
			print("igfx: the render ring is busy\n");
			return -1;
		}
		ig.mmio[Rctl] = 0;
		USED(ig.mmio[Rctl]);
	}
	if(ig.fixed == nil){
		ig.fixed = mallocalign(Fixedend-Gbase, BY2PG, 0, 0);
		if(ig.fixed == nil)
			return -1;
		memset(ig.fixed, 0, Fixedend-Gbase);
	}
	gttmap(Gbase, (uintptr)ig.fixed, (uintptr)ig.fixed + (Fixedend-Gbase));
	if(ig.glo == 0 && gttfill() < 0)
		return -1;
	if(ig.glo == 0){	/* kept, and the mappings, if 3D starts again */
		ig.glo = ig.gnext = Gmaps;
		ig.ghi = (uvlong)ig.ngtt*BY2PG > 0xFFFFF000ULL ? 0xFFFFF000 : ig.ngtt*BY2PG;
		if(ig.ghi - ig.glo >= Gmapmin+Vidsz){
			ig.ghi -= Vidsz;
			ig.vid = ig.ghi;
		}
	}
	ig.gen->sethws();
	ig.gen->tlbinval();
	ig.mmio[Rctl] = 0;
	ig.mmio[Rhead] = 0;
	ig.mmio[Rtail] = 0;
	ig.tail = 0;
	ig.mmio[Rstart] = Ring;
	ig.mmio[Rctl] = 1;	/* enabled, one page */
	for(i = 0; i < 1000 && (ig.mmio[Rctl] & 1) == 0; i++)
		microdelay(10);
	if((ig.mmio[Rctl] & 1) == 0){
		print("igfx: the render ring did not start\n");
		return -1;
	}
	print("igfx: 3D engine on%s\n", ig.swizzle ? ", swizzled tiles" : "");
	return 1;
}

/*
 * The pixel shader, assembled by the generation's inst, sample and
 * rtwrite. Both generations hand a SIMD16 thread the same registers.
 *
 * The thread's payload: g0-g1 the header;
 * then four registers for each set of barycentrics enabled,
 * perspective first (the u, v plane's), then non-perspective (c's,
 * linear on the screen, §5.2): pixels 0-7 in the first two, 8-15 in
 * the next. Then the attributes' setup: c, attribute 0, in two
 * registers, a channel's plane (dx, dy, -, C0) in four floats, R at
 * byte 0, G 16, B 0 of the next, A 16; u v, attribute 1, in one, u's
 * plane at byte 0, v's at 16. Constant interpolation (flat c) leaves
 * the provoking vertex's value as C0. A shader that kills pixels gets
 * the source depth, two registers, between the barycentrics and the
 * setup: killing makes Gen6 test and write depth after the shader,
 * from the depth the shader returns, and without that the depth it
 * writes is wrong.
 *
 * The message registers: m2-m5 u, v for the sampler; m2-m9 R, G, B, A
 * for the render target write, two registers a channel. Gen9 has none, and igfx9.c puts them
 * in high registers.
 */
Op
igop(int file, int nr, int sub, int region)
{
	Op o;

	o.file = file;
	o.type = Tf;
	if(file == Fnone){
		file = Farf;
		o.type = 0;
	}
	o.file = file;
	o.nr = nr;
	o.sub = sub;
	o.region = region;
	o.neg = 0;
	return o;
}

u32int*
iginst(u32int *k, int op, int esize, int qtr, Op d, Op s0, Op s1)
{
	return ig.gen->inst(k, op, esize, qtr, d, s0, s1);
}

/* a plane (attribute channel) at the pixels' barycentrics b, into d and, of 16 pixels, d+1 */
u32int*
pln(u32int *k, int esize, Op d, int reg, int sub, int b)
{
	k = iginst(k, Ofpln, 3, 0, d, grf(reg, sub, Rscalar), grf(b, 0, Rvec8));
	if(esize == 3)
		return k;
	d.nr++;
	return iginst(k, Ofpln, 3, 1, d, grf(reg, sub, Rscalar), grf(b+2, 0, Rvec8));
}

/*
 * The kernel for a 'V'. Attribute 1 is the pixel's column and row in
 * a table of two rows, then the constants 1/4 and 3/4, the middles of
 * those: a column's or a row's texel holds where to sample the luma
 * plane, and where the chroma planes, worked out by memdraw's code so
 * that both take the same samples; only the sampler's fractions, of 8
 * bits, differ. m holds what each channel takes of y, u, v and 1.
 *
 * g20 is the column's texel, g28 the row's, g36 y, g44 u, g52 v.
 */
void
mkyuvkernel(u32int *k, double m[3][4])
{
	int i, ch;
	Op t;

	for(i = 0; i < 2; i++){		/* the table, sampler 3 */
		k = pln(k, 4, mrf(2), 8, 16*i, 2);
		k = iginst(k, Ofmov, 4, 0, mrf(4), grf(9, 16*i+12, Rscalar), none);
		k = ig.gen->sample(k, 4, 0, 3, 4, 20+8*i);
	}
	for(i = 0; i < 3; i++){		/* the planes, 0 to 2 */
		ch = 2*(i != 0);
		k = iginst(k, Ofmov, 4, 0, mrf(2), grf(20+ch, 0, Rvec8), none);
		k = iginst(k, Ofmov, 4, 0, mrf(4), grf(28+ch, 0, Rvec8), none);
		k = ig.gen->sample(k, 4, 0, i, i+1, 36+8*i);
	}
	for(ch = 0; ch < 3; ch++){
		t = grf(60, 0, 0);
		k = iginst(k, Ofmul, 4, 0, t, grf(36, 0, Rvec8), imm);
		k[-1] = fu(m[ch][0]);
		for(i = 1; i < 3; i++){
			if(m[ch][i] == 0)
				continue;
			k = iginst(k, Ofmul, 4, 0, grf(62, 0, 0), grf(36+8*i, 0, Rvec8), imm);
			k[-1] = fu(m[ch][i]);
			k = iginst(k, Ofadd, 4, 0, t, grf(60, 0, Rvec8), grf(62, 0, Rvec8));
		}
		k = iginst(k, Ofadd, 4, 0, mrf(2+2*ch), grf(60, 0, Rvec8), imm);
		k[-4] |= Sat;
		k[-1] = fu(m[ch][3]);
	}
	/* alpha: c's, 1; then the write, as mkkernel's */
	k = iginst(k, Ofmov, 4, 0, mrf(8), grf(7, 16+12, Rscalar), none);
	k = ig.gen->rtwrite(k, 4, 8, 0);
	for(ch = 0; ch < 8; ch++){	/* the EU prefetches past the end */
		k[0] = Ofnop;
		k[1] = k[2] = k[3] = 0;
		k += 4;
	}
}

/*
 * What the discard rule (§4) does to the call's fragments: Kclear if
 * none has alpha 0, Kkill if some may be transparent black, which it
 * drops, Kadd if some may be additive (alpha 0, colour not), which
 * it draws but keeps out of the depth buffer.
 */
enum {
	Kclear,
	Kkill,
	Kadd,
};

static int
alphazero(u32int t)
{
	return (t & 0xFF) == 0 ? (t == 0 ? Kkill : Kadd) : Kclear;
}

/* the rule for the texels of src alone: a plain loop over words */
static int
texdiscards(Memimage *src)
{
	int x, y, r, sh, w;
	u32int t, *p;

	r = Kclear;
	sh = src->chan == RGBA32 ? 0 : 24;
	w = Dx(src->r);
	for(y = src->r.min.y; y < src->r.max.y; y++){
		p = (u32int*)byteaddr(src, Pt(src->r.min.x, y));
		for(x = 0; x < w; x++){
			t = p[x];
			if((t>>sh & 0xFF) == 0 && t != 0)
				return Kadd;
			if(t == 0)
				r = Kkill;
		}
	}
	return r;
}

static int
discards(Memimage *src, Vertex *v, int n, int plain, ulong srgba)
{
	int i, k, r;
	Hw *h;

	r = Kclear;
	for(i = 0; i < n; i++)
		if((k = alphazero(v[i].c)) > r)
			r = k;
	if(plain){
		if((k = alphazero(srgba)) > r)
			r = k;
		return r;
	}
	if(src->depth != 32 || src->chan == XRGB32 || src->chan == XBGR32 || r == Kadd)
		return r;
	/*
	 * Looking at every texel takes long for a big texture drawn
	 * often (Warzone 2100's take a whole CPU): the answer is kept
	 * with the image until it is drawn on (igfxsync, or by the GPU).
	 */
	if(cof(src->data) != nil)
		memsync(src, src->r, Mread);
	h = ishwimage(src) ? nil : gethw(src->data);
	if(h != nil && h->disc != 0 && eqrect(h->discr, src->r))
		k = h->disc - 1;
	else{
		k = texdiscards(src);
		if(h != nil){
			h->disc = k + 1;
			h->discr = src->r;
		}
	}
	return k > r ? k : r;
}

/*
 * Tiled depth: a 4K tile is 128 bytes by 32 rows, stored as columns
 * 16 bytes wide; tiles go row by row across the pitch. With swizzling
 * on, address bit 6 is xored with bit 9.
 */
static ulong
ztile(Zcopy *z, int x, int y)
{
	ulong o, xb;

	xb = x*z->bpp;
	o = (y/32)*z->pitch*32 + (xb/128)*4096 + (xb%128/16)*512 + (y%32)*16 + xb%16;
	if(ig.swizzle)
		o ^= o>>3 & 64;
	return o;
}

/*
 * Where a stencil of its own has x, y: a tile is 64 by 64 bytes, in
 * squares of 8, 4 and 2, columns of eight squares of 8 first.
 */
static ulong
stile(Zcopy *z, int x, int y)
{
	ulong o;

	o = (y/64)*z->spitch*32 + (x/64)*4096 + (x%64/8)*512 + (y%64/8)*64;
	return o | (y & 4)<<3 | (x & 4)<<2 | (y & 2)<<2 | (x & 2)<<1 | (y & 1)<<1 | x & 1;
}

/*
 * memdraw's depth to the GPU's, and back: the 24 bits at the top go to
 * the bottom, and a stencil the other way.
 */
static void
zupload(Memimage *i, Zcopy *z)
{
	int x, y;
	uchar *p;
	u32int v;

	for(y = 0; y < Dy(z->r); y++){
		p = byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		for(x = 0; x < Dx(z->r); x++){
			if(z->bpp == 2){
				*(u16int*)(z->t + ztile(z, x, y)) = p[0] | p[1]<<8;
				p += 2;
			}else{
				v = p[0] | p[1]<<8 | p[2]<<16 | p[3]<<24;
				if(z->s != nil)
					z->s[stile(z, x, y)] = v;
				*(u32int*)(z->t + ztile(z, x, y)) = v>>8 | (z->stencil ? v<<24 : 0);
				p += 4;
			}
		}
	}
}

static void
zdownload(Memimage *i, Zcopy *z)
{
	int x, y;
	uchar *p;
	u32int v;

	for(y = 0; y < Dy(z->r); y++){
		p = byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		for(x = 0; x < Dx(z->r); x++){
			if(z->bpp == 2){
				v = *(u16int*)(z->t + ztile(z, x, y));
				p[0] = v;
				p[1] = v>>8;
				p += 2;
			}else{
				v = *(u32int*)(z->t + ztile(z, x, y));
				v = v<<8 | (z->stencil ? v>>24 : 0);
				if(z->s != nil)
					v = v & ~0xFF | z->s[stile(z, x, y)];
				p[0] = v;
				p[1] = v>>8;
				p[2] = v>>16;
				p[3] = v>>24;
				p += 4;
			}
		}
	}
}

/* the GPU's copy of zbuf, made the first time; nil if it can't be */
static Zcopy*
getz(Memimage *zb)
{
	Zcopy *z;
	Hw *h;
	int bpp, rows;

	if((h = gethw(zb->data)) == nil)
		return nil;
	z = h->z;
	if(z != nil){
		if(!eqrect(z->r, zb->r) || z->zero != zb->zero || z->width != zb->width)
			return nil;	/* another image of the same data */
		return z;
	}
	switch(zb->chan){
	case Z16:
		bpp = 2;
		break;
	case Z24X8:
	case Z24S8:
	case ZAUTO:	/* the best the GPU has: D24, as Z24X8 */
		bpp = 4;
		break;
	default:
		return nil;
	}
	if(Dx(zb->r) > Maxside || Dy(zb->r) > Maxside)
		return nil;
	z = mallocz(sizeof *z, 1);
	if(z == nil)
		return nil;
	z->bpp = bpp;
	z->r = zb->r;
	z->zero = zb->zero;
	z->width = zb->width;
	z->pitch = (Dx(zb->r)*bpp + 127) & ~127;
	rows = (Dy(zb->r) + 31) & ~31;
	z->size = z->pitch*rows;
	z->stencil = zb->chan == Z24S8;
	if(z->stencil && ig.gen->gen == 9){
		z->spitch = (Dx(zb->r)+63)/64*128;
		z->size += z->spitch*32*((Dy(zb->r)+63)/64);
	}
	if(z->size > ig.ghi - ig.glo || (z->t = mallocalign(z->size, BY2PG, 0, 0)) == nil){
		free(z);
		return nil;
	}
	if(z->spitch != 0)
		z->s = z->t + z->pitch*rows;
	z->state = Zcpu;
	h->z = z;
	return z;
}

/*
 * A colour target that depth or a program is drawn with gets a tiled
 * copy as well: Gen6 may draw on that with every pixel shader thread
 * (mkbatch), on a linear one with 8. The copy is what the GPU draws
 * on and reads; copytiled brings one side up to date from the other
 * on the GPU, so that no wait is needed until the CPU touches it.
 */
enum {
	Maxcpu	= 8,	/* a copy the CPU wanted back so often goes */
};

static int	copytiled(Memdata*, Zcopy*, int);
static void	todraw(Memimage*);

static int
sameview(Zcopy *z, Memimage *i)
{
	return eqrect(z->r, i->r) && z->zero == i->zero && z->width == i->width && z->chan == i->chan;
}

/* i's own pixels are what the GPU is to use: bring them up to date */
static void
untile(Memimage *i)
{
	Zcopy *z;

	z = cof(i->data);
	if(z != nil && z->state == Zgpu)
		copytiled(i->data, z, 1);
}

/* the CPU is to touch them, and write them or all of them */
static void
cpucolour(Memdata *md, Rectangle r, int mode)
{
	Zcopy *z;
	Hw *h;

	h = md->hw;
	z = h->c;
	if(z->state == Zgpu && !(mode == Mover && rectinrect(z->r, r))){
		copytiled(md, z, 1);
		z->ncpu++;
	}
	if(mode != Mread)
		z->state = Zcpu;
	if(z->ncpu > Maxcpu){
		gunmap(&z->m);
		free(z->t);
		free(z);
		h->c = nil;
		h->untiled = 1;
	}
}

/*
 * The copy to draw on, made if i should have one and brought up to
 * date unless all of it is drawn over; nil to draw on i.
 */
static Zcopy*
tiletarget(Memimage *i, int make, int all)
{
	Zcopy *z;
	Hw *h;

	if(!ig.tilecolour || (h = gethw(i->data)) == nil)
		return nil;
	z = h->c;
	if(z == nil){
		if(!make || h->untiled || ishwimage(i) || i->data == ig.scr->gscreendata
		|| i->chan != XRGB32 && i->chan != ARGB32 || i->flags & (Fbuf|Frepl)
		|| Dx(i->r)*Dy(i->r) < Mindraw || Dx(i->r) > Maxrt || Dy(i->r) > Maxrt)
			return nil;
		if((z = mallocz(sizeof *z, 1)) == nil)
			return nil;
		z->bpp = 4;
		z->chan = i->chan;
		z->r = i->r;
		z->zero = i->zero;
		z->width = i->width;
		z->pitch = (Dx(i->r)*4 + 127) & ~127;
		z->size = z->pitch*((Dy(i->r) + 31) & ~31);
		if((z->t = mallocalign(z->size, BY2PG, 0, 0)) == nil){
			free(z);
			return nil;
		}
		z->state = Zcpu;
		h->c = z;
	}
	if(!sameview(z, i) || z->state == Zcpu && !make)
		return nil;
	if(z->state == Zcpu && !all && !copytiled(i->data, z, 0))
		return nil;
	return z;
}

static int	seqdone(ulong);
static void	drophw(Memdata*);

/* memsynchook: memdraw is about to touch r of i */
static void
igfxsync(Memimage *i, Rectangle r, int mode)
{
	Zcopy *z;

	if(dq.n != 0)
		dqtouch(i != nil ? i->data : nil, mode);
	if(i == nil){		/* the image pool may move blocks */
		gpuidle();
		igfxbltwait();
		memreap(seqdone, drophw);
		return;
	}
	if(ishwimage(i))
		igfxbltwait();	/* the blits, on the screen */
	if(mode != Mwait && cof(i->data) != nil)
		cpucolour(i->data, r, mode);
	if(mode == Mread)
		hwdrawn(i->data->hw);
	else
		hwwait(i->data->hw);
	if(mode == Mwait)
		return;
	if(mode != Mread && i->data->hw != nil)
		((Hw*)i->data->hw)->disc = 0;	/* the CPU draws on it */
	z = zof(i->data);
	if(z == nil || !eqrect(z->r, i->r))
		return;
	switch(mode){
	case Mread:
		if(z->state == Zgpu){
			zdownload(i, z);
			z->state = Zsame;
		}
		break;
	case Mwrite:
		if(z->state == Zgpu)
			zdownload(i, z);
		z->state = Zcpu;
		break;
	case Mover:
		if(z->state == Zgpu && !rectinrect(z->r, r))
			zdownload(i, z);	/* the rest of it */
		z->state = Zcpu;
		break;
	}
}

/* s's batch is done, or the engine is off */
static int
seqdone(ulong s)
{
	return ig.init <= 0 || (int)(((u32int*)gpage(Hws))[Seqno] - (u32int)s) >= 0;
}

static void
dropcopy(Zcopy *z)
{
	if(z == nil)
		return;
	gdrop(&z->m);
	free(z->t);
	free(z);
}

/* the GPU is done with md, and md is about to go */
static void
drophw(Memdata *md)
{
	Hw *h;

	h = md->hw;
	md->hw = nil;
	if(h == nil)
		return;
	gdrop(&h->rt);
	gdrop(&h->tex);
	dropcopy(h->z);
	dropcopy(h->c);
	free(h);
}

/* memfreehook: 1 if the pixels are still used and freed later */
static int
igfxfreed(Memdata *md)
{
	Hw *h;

	if(dq.n != 0)
		dqtouch(md, Mwrite);
	memreap(seqdone, drophw);
	h = md->hw;
	if(h != nil && md->allocd && !seqdone(h->seq)){
		memkeep(md, h->seq);
		return 1;
	}
	hwwait(h);
	drophw(md);
	return 0;
}

/*
 * gpudraw: a depth buffer the GPU keeps, cleared whole from a 1×1
 * replicated buffer of its format (the raw copy of §2.2), is cleared
 * in the GPU's copy alone.
 */
static int	igfxzclear(Zcopy*, u32int);
static int	igfxtri(Memtriparam*, Rectangle, Point);
static int	igfxon(void);
static int	may2d(void);

enum {
	Mincopy	= 256*256,	/* pixels: below, the CPU's copy is as fast */
};

/* par's rectangle as two 1:1 triangles, which leave out no pixel */
static int
rectdraw(Memdrawparam *par, int op)
{
	Memtriparam t;
	Vertex v[6];
	Point d;
	int i, r;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	d = subpt(par->r.max, par->r.min);
	memset(v, 0, sizeof v);
	for(i = 0; i < 6; i++){
		v[i].xy.x = (corner[i] & 1 ? par->r.max.x : par->r.min.x) << 4;
		v[i].xy.y = (corner[i] & 2 ? par->r.max.y : par->r.min.y) << 4;
		v[i].uv.x = (corner[i] & 1 ? d.x : 0) << 16;
		v[i].uv.y = (corner[i] & 2 ? d.y : 0) << 16;
		v[i].q = ~0;
		v[i].c = ~0;
	}
	memset(&t, 0, sizeof t);
	t.dst = par->dst;
	t.src = par->src;
	t.sp = par->sr.min;
	t.v = v;
	t.n = 6;
	t.op = op;
	t.r = par->r;
	ig.whole = 1;
	r = igfxtri(&t, par->r, ZP);
	ig.whole = 0;
	return r;
}

/* has the GPU drawn on it? */
static int
gpudrew(Memimage *i)
{
	Hw *h;

	h = i->data->hw;
	return h != nil && (h->rt != nil || h->c != nil);
}

/*
 * gpudraw: a copy from or to an image the GPU drew on (a finished
 * frame, at swap), or one colour over such an image, sampled at the
 * nearest texel, which is exact. It is queued after the batches that
 * drew the frame, with no wait; 0 leaves it to the CPU.
 */
static int
igfxcopy(Memdrawparam *par)
{
	Memimage *src, *dst;
	Point d;
	int min;

	src = par->src;
	dst = par->dst;
	if(!hwaccel || ig.init <= 0 || (par->state & Fullmask) != Fullmask)
		return 0;
	if(par->op != S && !(par->op == SoverD && (src->flags & Falpha) == 0))
		return 0;
	/* the CPU would have to wait for what draws on dst */
	min = gpudrew(dst) ? Mindraw : Mincopy;
	d = subpt(par->r.max, par->r.min);
	if(d.x*d.y < min)
		return 0;
	if(!gpudrew(src) && !(gpudrew(dst) && may2d()))
		return 0;
	if(par->state & Simplesrc)
		return rectdraw(par, S);
	if(src->chan != dst->chan && (src->chan != XRGB32 && src->chan != ARGB32
		|| dst->chan != XRGB32 && dst->chan != ARGB32)
	|| (src->flags & Frepl) != 0)
		return 0;
	if(!eqpt(d, subpt(par->sr.max, par->sr.min)))
		return 0;
	return rectdraw(par, S);
}

/*
 * gpudraw: a big SoverD through a full mask, of an image with alpha
 * or a translucent colour, as rectdraw's two triangles. The shader's
 * colour is the source's, and the blender rounds the rest once; near
 * a half it may go the other way than memdraw, one off.
 */
static int
igfxblend(Memdrawparam *par)
{
	Memimage *src;

	src = par->src;
	if(par->op != SoverD || (par->state & Fullmask) != Fullmask)
		return 0;
	if(par->state & Simplesrc){
		if((par->srgba & 0xFF) == 0xFF)
			return 0;
	}else if((src->flags & Falpha) == 0 || src->depth != 32)
		return 0;
	if(Dx(par->r)*Dy(par->r) < Mindraw || !rectdraw(par, SoverD))
		return 0;
	gpu2ddraws++;
	gpu2dcalls++;
	return 1;
}

/* gpudraw: queue a draw of an opaque colour through a GREY8 mask */
static int
dqadd(Memdrawparam *par)
{
	Memimage *dst, *mask;

	dst = par->dst;
	mask = par->mask;
	if(par->op != SoverD || mask == nil || (par->state & Fullmask) == Fullmask)
		return 0;
	if((par->state & Simplesrc) == 0 || (par->srgba & 0xFF) != 0xFF)
		return 0;
	if(mask->chan != GREY8 || (mask->flags & Frepl) != 0)
		return 0;
	if(dst->chan != XRGB32 && dst->chan != ARGB32 || dst->flags & Fbuf
	|| !memapart(dst->data))
		return 0;
	if(mask->data == dst->data || Dx(mask->r) > Maxside || Dy(mask->r) > Maxside
	|| Dx(dst->r) > Maxrt || Dy(dst->r) > Maxrt)
		return 0;
	if(dq.n != 0 && (dq.n == Maxq || par->srgba != dq.srgba
	|| dst->data != dq.dst.data || dst->zero != dq.dst.zero
	|| dst->width != dq.dst.width || !eqrect(dst->r, dq.dst.r)
	|| mask->data != dq.mask.data || mask->zero != dq.mask.zero
	|| mask->width != dq.mask.width || !eqrect(mask->r, dq.mask.r)))
		dqflush();
	if(dq.n == 0){
		dq.dst = *dst;
		dq.dst.clipr = dst->r;
		dq.dst.layer = nil;
		dq.src = *par->src;
		dq.src.layer = nil;
		dq.mask = *mask;
		dq.mask.clipr = mask->r;
		dq.mask.layer = nil;
		dq.srgba = par->srgba;
		dq.bbox = par->r;
	}else
		combinerect(&dq.bbox, par->r);
	dq.e[dq.n].r = par->r;
	dq.e[dq.n].mp = par->mr.min;
	dq.n++;
	gpu2ddraws++;
	memsyncall = 1;		/* memdraw asks before it touches them */
	return 1;
}

/*
 * Whether a 'd' may go to the GPU now. Not with a Lock held: the
 * console draws under one, where starting the engine, which prints,
 * would wait for that lock for ever, and nothing may sleep.
 */
static int
may2d(void)
{
	return gpu2d && hwaccel && up != nil && islo() && up->nlocks == 0;
}

static int
igfx2d(Memdrawparam *par)
{
	if(!may2d())
		return 0;
	if(ig.init <= 0 && !igfxon())
		return 0;
	return dqadd(par) || igfxblend(par);
}

static int
igfxdraw(Memdrawparam *par)
{
	Memimage *dst;
	Hw *h;
	Zcopy *z;
	u32int v;
	ulong i, n;

	if(dq.replay)
		return 0;
	dst = par->dst;
	z = zof(dst->data);
	if(hwaccel && ig.init > 0 && z != nil && eqrect(par->r, dst->r) && eqrect(z->r, dst->r)
	&& par->op == S && (par->state & (Simplesrc|Fullmask)) == (Simplesrc|Fullmask)
	&& par->src->chan == dst->chan){
		v = par->sval;
		/* on the ring, after the batches using it */
		if(igfxzclear(z, v)){
			h = dst->data->hw;
			h->seq = h->drawn = ig.seq;
			return 1;
		}
		/* else on the CPU, after them */
		if(hwwait(dst->data->hw) < 0)
			return 0;
		if(z->bpp == 2)
			v |= v<<16;
		else if(z->stencil && z->s == nil)
			v = v>>8 | v<<24;
		else
			v >>= 8;
		n = z->s != nil ? z->s - z->t : z->size;
		for(i = 0; i < n; i += 4)
			*(u32int*)(z->t + i) = v;
		if(z->s != nil)
			memset(z->s, par->sval, z->size - n);
		z->state = Zgpu;
		return 1;
	}
	if(igfxcopy(par) || igfx2d(par))
		return 1;
	if(dq.n != 0){
		dqtouch(dst->data, Mwrite);
		if(par->src != nil)
			dqtouch(par->src->data, Mread);
		if(par->mask != nil)
			dqtouch(par->mask->data, Mread);
	}
	/* what the CPU or the blitter draws waits for the batches using its images */
	hwwait(dst->data->hw);
	if(par->src != nil)
		hwdrawn(par->src->data->hw);
	if(par->mask != nil)
		hwdrawn(par->mask->data->hw);
	return 0;
}

typedef struct Pt2 Pt2;
struct Pt2
{
	double	x, y;
	int	on;	/* edges of the triangle it is on: bit i, v[i] to v[i+1] */
};

static int
calc11(int a, int b)
{
	int t;

	t = a*b + 128;
	return (t + (t>>8)) >> 8;
}

/* where a vertex is, for the GPU; x, y in 28.4 from the origin, q in (0, 1] */
static void
place(Map *m, float *g, double x, double y, double z, double q)
{
	g[0] = x*(1.0/16);
	g[1] = y*(1.0/16);
	g[2] = z*m->zs + m->zb;		/* the depth mapping, set in igfxtri */
	g[3] = q;
}

static void
emit(Map *m, float *g, double x, double y, double z, double c[4], double q, double *u, double *v)
{
	double k;
	int i;

	place(m, g, x, y, z, q);
	for(i = 0; i < 4; i++){
		k = c[i];
		if(!m->tex)
			k = calc11(k, m->srgba >> (24-8*i) & 0xFF);
		g[4+i] = k*(1.0/255);
	}
	g[8] = u[0]*m->t[0].itw;
	g[9] = v[0]*m->t[0].ith;
	g[10] = u[1]*m->t[1].itw;
	g[11] = v[1]*m->t[1].ith;
}

static double
grid(double x)
{
	return x < 0 ? -(vlong)(-x+0.5) : (vlong)(x+0.5);
}

static vlong
gcd(vlong a, vlong b)
{
	vlong t;

	if(a < 0)
		a = -a;
	if(b < 0)
		b = -b;
	while(b != 0){
		t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/*
 * A clipped vertex to the 28.4 grid. One on an edge of the triangle
 * goes to the nearest grid point on that edge, so that the edge, and
 * the pixel centres it passes through (ties), stay exactly as they
 * were; the grid points on it are (dx, dy)/gcd(dx, dy) apart. Where
 * they are too far apart, or off the edges, the nearest grid point.
 */
static void
snap(Pt2 *p, vlong *x, vlong *y)
{
	vlong dx, dy, k, d;
	double t;
	int e, f;

	e = p->on == 1 ? 0 : p->on == 2 ? 1 : p->on == 4 ? 2 : -1;
	if(e >= 0){
		f = (e+1)%3;
		dx = x[f] - x[e];
		dy = y[f] - y[e];
		d = gcd(dx, dy);
		if(d != 0){
			dx /= d;
			dy /= d;
			if((double)dx*dx + (double)dy*dy <= 16.0*Maxsnap*16*Maxsnap){
				t = ((p->x - x[e])*dx + (p->y - y[e])*dy) / ((double)dx*dx + (double)dy*dy);
				k = t < 0 ? -(vlong)(-t+0.5) : (vlong)(t+0.5);
				p->x = x[e] + k*dx;
				p->y = y[e] + k*dy;
				return;
			}
		}
	}
	p->x = grid(p->x);
	p->y = grid(p->y);
}

/* a polygon's part on one side of a line x or y = lim */
static int
cliphalf(Pt2 *in, int n, Pt2 *out, int axis, double lim, int keepless)
{
	Pt2 a, b, p;
	double ac, bc, t;
	int i, k, ain, bin;

	k = 0;
	for(i = 0; i < n; i++){
		a = in[i];
		b = in[(i+1)%n];
		ac = axis ? a.y : a.x;
		bc = axis ? b.y : b.x;
		ain = keepless ? ac <= lim : ac >= lim;
		bin = keepless ? bc <= lim : bc >= lim;
		if(ain)
			out[k++] = a;
		if(ain != bin){
			t = (lim - ac)/(bc - ac);
			if(axis){
				p.y = lim;
				p.x = a.x + (b.x - a.x)*t;
			}else{
				p.x = lim;
				p.y = a.y + (b.y - a.y)*t;
			}
			p.on = a.on & b.on;
			out[k++] = p;
		}
	}
	return k;
}

/*
 * The texels uv[0..3) of t, by src's r.min. The base is wrapped: a
 * float keeps the fractions near it. One point for the whole triangle
 * is read at its texel's centre: on an edge, as a client picks a
 * colour from a palette, the sampler's rounding could take the next.
 * If mixed it only goes off the edge, by what a smooth plane won't show.
 */
static void
texels(Mtex *t, Point *uv, double *u, double *v)
{
	vlong eu, ev;
	int i, bu, bv, one;

	bu = uv[0].x >> 16;
	bv = uv[0].y >> 16;
	eu = bu + t->bx;
	ev = bv + t->by;
	one = (t->nearest || t->mixed) && eqpt(uv[0], uv[1]) && eqpt(uv[0], uv[2]);
	if(t->wrapu)
		eu = (eu % t->tw + t->tw) % t->tw;
	if(t->wrapv)
		ev = (ev % t->th + t->th) % t->th;
	for(i = 0; i < 3; i++){
		u[i] = eu + ((vlong)uv[i].x - ((vlong)bu<<16)) / 65536.0;
		v[i] = ev + ((vlong)uv[i].y - ((vlong)bv<<16)) / 65536.0;
		if(one && t->mixed){
			u[i] += 1/256.0;
			v[i] += 1/256.0;
		}else if(one){
			u[i] = eu + 0.5;
			v[i] = ev + 0.5;
		}
	}
}

/*
 * One triangle into g, uv2 its second u, v if any, pass a program's
 * passed-on values; returns its vertices, 0, 3, or a fan's.
 */
static int
tri(Map *m, Vertex *v, Point *uv2, u32int *pass, ulong mode, float *g)
{
	vlong x[3], y[3], o;
	double c[3][4], q[3], u[2][3], vv[2][3], lam[3], A, lc[4], lq, lu[2], lv[2], lz;
	Point uv[3];
	Pt2 a[Maxclip+2], b[Maxclip+2];
	u32int qmax;
	int i, j, k, n, p, r, front, cull, inside;

	o = ((vlong)v[1].xy.x - v[0].xy.x)*((vlong)v[2].xy.y - v[0].xy.y)
		- ((vlong)v[1].xy.y - v[0].xy.y)*((vlong)v[2].xy.x - v[0].xy.x);
	if(o == 0)
		return 0;
	front = (mode&Gcw) ? o > 0 : o < 0;
	cull = mode&Cullmask;
	if((cull == Noback && !front) || (cull == Nofront && front))
		return 0;

	qmax = v[0].q;
	if(v[1].q > qmax)
		qmax = v[1].q;
	if(v[2].q > qmax)
		qmax = v[2].q;
	memset(u, 0, sizeof u);
	memset(vv, 0, sizeof vv);
	for(i = 0; i < 3; i++)
		uv[i] = v[i].uv;
	if(m->tex > 0)
		texels(&m->t[0], uv, u[0], vv[0]);
	if(m->tex > 1)
		texels(&m->t[1], uv2, u[1], vv[1]);
	inside = 1;
	for(i = 0; i < 3; i++){
		x[i] = v[i].xy.x - 16*(vlong)m->o.x;
		y[i] = v[i].xy.y - 16*(vlong)m->o.y;
		if(x[i] < 16*m->clip.min.x || x[i] > 16*m->clip.max.x
		|| y[i] < 16*m->clip.min.y || y[i] > 16*m->clip.max.y)
			inside = 0;
		for(j = 0; j < 4; j++)
			c[i][j] = v[i].c >> (24-8*j) & 0xFF;
		q[i] = (m->tex || m->npass > 0) && qmax != 0 ? (double)v[i].q / qmax : 1;
	}
	if(inside){
		for(i = 0; i < 3; i++){
			if(m->prog){
				place(m, g+i*m->nf, x[i], y[i], v[i].z, q[i]);
				memmove(g+i*m->nf+4, pass+i*4*m->npass, 16*m->npass);
				continue;
			}
			for(k = 0; k < 2; k++){
				lu[k] = u[k][i];
				lv[k] = vv[k][i];
			}
			emit(m, g+i*m->nf, x[i], y[i], v[i].z, c[i], q[i], lu, lv);
		}
		return 3;
	}

	/* clip (§7.3); the vertices the clipping makes to the grid */
	for(i = 0; i < 3; i++){
		a[i].x = x[i];
		a[i].y = y[i];
		a[i].on = 1<<i | 1<<(i+2)%3;
	}
	n = cliphalf(a, 3, b, 0, 16*m->clip.min.x, 0);
	n = cliphalf(b, n, a, 0, 16*m->clip.max.x, 1);
	n = cliphalf(a, n, b, 1, 16*m->clip.min.y, 0);
	n = cliphalf(b, n, a, 1, 16*m->clip.max.y, 1);
	if(n < 3)
		return 0;
	for(j = 0; j < n; j++)
		if(a[j].on != 3 && a[j].on != 6 && a[j].on != 5)	/* not one of v */
			snap(&a[j], x, y);
	A = o;
	for(j = 0; j < n; j++){
		/* the new vertex's attributes from its barycentrics; u·q, v·q, q, z, c linear */
		for(i = 0; i < 3; i++){
			p = (i+1)%3;
			r = (i+2)%3;
			lam[i] = ((double)(x[r] - x[p])*(a[j].y - y[p])
				- (double)(y[r] - y[p])*(a[j].x - x[p])) / A;
		}
		lz = lq = 0;
		if(m->prog){
			for(i = 0; i < 3; i++){
				lz += lam[i]*v[i].z;
				lq += lam[i]*q[i];
			}
			for(i = 0; i < 3; i++)
				lam[i] *= q[i]/lq;
			place(m, g+(3*n+j)*m->nf, a[j].x, a[j].y, lz, lq);
			if(_progbetween((u32int*)g+(3*n+j)*m->nf+4, pass, 4*m->npass, lam) < 0)
				return 0;	/* what it draws is not said (§10.4) */
			continue;
		}
		lu[0] = lu[1] = lv[0] = lv[1] = 0;
		lc[0] = lc[1] = lc[2] = lc[3] = 0;
		for(i = 0; i < 3; i++){
			lz += lam[i]*v[i].z;
			lq += lam[i]*q[i];
			for(k = 0; k < 2; k++){
				lu[k] += lam[i]*q[i]*u[k][i];
				lv[k] += lam[i]*q[i]*vv[k][i];
			}
			for(k = 0; k < 4; k++)
				lc[k] += lam[i]*c[i][k];
		}
		if(m->flat)
			for(k = 0; k < 4; k++)
				lc[k] = c[0][k];
		for(k = 0; k < 2; k++){
			lu[k] /= lq;
			lv[k] /= lq;
		}
		emit(m, g+(3*n+j)*m->nf, a[j].x, a[j].y, lz, lc, lq, lu, lv);
	}
	/* a fan; the polygon's vertices are after the 3(n-2) it needs */
	k = 0;
	for(j = 1; j+1 < n; j++){
		memmove(g+(k++)*m->nf, g+(3*n)*m->nf, m->nf*sizeof(float));
		memmove(g+(k++)*m->nf, g+(3*n+j)*m->nf, m->nf*sizeof(float));
		memmove(g+(k++)*m->nf, g+(3*n+j+1)*m->nf, m->nf*sizeof(float));
	}
	return k;
}

/*
 * The texels the call can sample, in the source's coordinates, before
 * wrapping: at the vertices' second u, v or their first.
 */
static Rectangle
reach(Memtriparam *p, int second, Point sp)
{
	vlong u0, u1, v0, v1;
	Point uv;
	int i;

	u0 = v0 = 1LL<<40;
	u1 = v1 = -(1LL<<40);
	for(i = 0; i < p->n; i++){
		uv = second ? p->uv2[i] : p->v[i].uv;
		if(uv.x < u0) u0 = uv.x;
		if(uv.x > u1) u1 = uv.x;
		if(uv.y < v0) v0 = uv.y;
		if(uv.y > v1) v1 = uv.y;
	}
	return Rect(sp.x + (u0>>16) - 2, sp.y + (v0>>16) - 2,
		sp.x + (u1>>16) + 3, sp.y + (v1>>16) + 3);
}

/*
 * src, read at sp as how says, as t. The sampler's wrapping or edge
 * is src->r's (§5.3): clipr may cut nothing that is reached.
 */
static int
settex(Mtex *t, Memimage *src, Point sp, int how, Rectangle reach)
{
	Rectangle r;

	r = src->r;
	t->wrapu = (src->flags & Frepl) != 0 && !(how & Gclampu);
	t->wrapv = (src->flags & Frepl) != 0 && !(how & Gclampv);
	if(t->wrapu){
		r.min.x = reach.min.x;
		r.max.x = reach.max.x;
	}
	if(t->wrapv){
		r.min.y = reach.min.y;
		r.max.y = reach.max.y;
	}
	if(!rectinrect(r, src->clipr))
		return 0;
	t->nearest = (how & Gsmooth) == 0;
	t->tw = Dx(src->r);
	t->th = Dy(src->r);
	t->itw = 1.0/t->tw;
	t->ith = 1.0/t->th;
	t->bx = sp.x - src->r.min.x;
	t->by = sp.y - src->r.min.y;
	return 1;
}

/* a sampler format for chan, and where its reply puts R G B A */
static int
texfmt(ulong chan, int *sw)
{
	int i;

	for(i = 0; i < 4; i++)
		sw[i] = i;
	switch(chan){
	case ARGB32:	/* bytes B G R A */
		return B8G8R8A8;
	case XRGB32:
		return B8G8R8X8;
	case ABGR32:	/* bytes R G B A */
		return R8G8B8A8;
	case XBGR32:
		return R8G8B8X8;
	case RGBA32:	/* bytes A B G R, read as R G B A */
		sw[0] = 3;
		sw[1] = 2;
		sw[2] = 1;
		sw[3] = 0;
		return R8G8B8A8;
	case GREY8:
		return L8;
	case ABGR64:
		return R16G16B16A16F;
	case ABGR128:
		return R32G32B32A32F;
	}
	return -1;
}

/*
 * The colour of a program ('G', draw3d §10.4) into g52-g59, R G B A.
 * The u, v's setup is from g(s) on, the second's in the register after.
 *
 * Pmul: the product of g20-g27 and g28-g35, a sample of each source.
 * Pyuv: the planes' samples are R of g20, g28 and g36, 0..1; each of
 * red, green and blue takes of them what c->mat says.
 */
static u32int*
progkernel(u32int *k, Call *c, int s)
{
	int i, ch;
	Op d;

	if(c->prog == Pmul){
		for(i = 0; i < 2; i++){
			k = pln(k, 4, mrf(2), s+i, 0, 2);
			k = pln(k, 4, mrf(4), s+i, 16, 2);
			k = ig.gen->sample(k, 4, 0, i, i+1, 20+8*i);
		}
		for(ch = 0; ch < 4; ch++)
			k = iginst(k, Ofmul, 4, 0, grf(52+2*ch, 0, 0),
				grf(20+2*c->sw[ch], 0, Rvec8), grf(28+2*c->sw2[ch], 0, Rvec8));
		return k;
	}
	k = pln(k, 4, grf(60, 0, 0), s, 0, 2);
	k = pln(k, 4, grf(62, 0, 0), s, 16, 2);
	for(i = 0; i < 3; i++){
		k = iginst(k, Ofmul, 4, 0, mrf(2), grf(60, 0, Rvec8), imm);
		k[-1] = fu(i == 0 ? 1 : c->su);
		k = iginst(k, Ofmul, 4, 0, mrf(4), grf(62, 0, Rvec8), imm);
		k[-1] = fu(i == 0 ? 1 : c->sv);
		k = ig.gen->sample(k, 4, 0, i, i+1, 20+8*i);
	}
	for(ch = 0; ch < 3; ch++){
		d = grf(52+2*ch, 0, 0);
		k = iginst(k, Ofmul, 4, 0, d, grf(20, 0, Rvec8), imm);
		k[-1] = fu(c->mat[ch][0]);
		for(i = 1; i < 3; i++){
			k = iginst(k, Ofmul, 4, 0, grf(62, 0, 0), grf(20+8*i, 0, Rvec8), imm);
			k[-1] = fu(c->mat[ch][i]);
			k = iginst(k, Ofadd, 4, 0, d, grf(52+2*ch, 0, Rvec8), grf(62, 0, Rvec8));
		}
		k = iginst(k, Ofadd, 4, 0, d, grf(52+2*ch, 0, Rvec8), imm);
		k[-4] |= Sat;
		k[-1] = fu(c->mat[ch][3]);
	}
	/* alpha 1 */
	k = iginst(k, Ofmul, 4, 0, grf(58, 0, 0), grf(20, 0, Rvec8), imm);
	k[-1] = fu(0);
	k = iginst(k, Ofadd, 4, 0, grf(58, 0, 0), grf(58, 0, Rvec8), imm);
	k[-1] = fu(1);
	return k;
}

/*
 * The kernel for a call: with a texture, its sample, or what a
 * program makes of several, times c; gouraud interpolates c, else c
 * is flat; c->sw[ch] is the sampler's reply channel holding colour
 * channel ch (R, G, B, A), for formats whose bytes the sampler reads
 * in another order.
 */
void
mkkernel(u32int *k, Call *c)
{
	int s, cb, ch, p, sub, mlen, tex, gouraud, zout;
	Op d, t;

	tex = c->m.tex;
	gouraud = c->gouraud;
	zout = c->zdiscard;
	s = tex && gouraud ? 10 : 6;	/* setup data, or source depth */
	if(zout)
		s += 2;			/* setup data past source depth */
	cb = tex ? 6 : 2;		/* c's barycentrics */
	if(c->prog != 0)
		k = progkernel(k, c, s+2);
	else if(tex){
		k = pln(k, 4, mrf(2), s+2, 0, 2);	/* u: m2 m3 */
		k = pln(k, 4, mrf(4), s+2, 16, 2);	/* v: m4 m5 */
		k = ig.gen->sample(k, 4, 0, 0, 1, 20);
	}
	for(ch = 0; ch < 4; ch++){
		p = s + ch/2;
		sub = (ch%2)*16;
		/* with zout, alpha goes to g40-g41 first, as an operand below */
		t = c->prog != 0 ? grf(52+2*ch, 0, Rvec8) : grf(20+2*c->sw[ch], 0, Rvec8);
		d = zout && ch == 3 ? grf(40, 0, 0) : mrf(2+2*ch);
		if(gouraud){
			if(tex)
				k = pln(k, 4, grf(30+2*ch, 0, 0), p, sub, cb);
			else
				k = pln(k, 4, d, p, sub, cb);
		}
		if(tex && gouraud)
			k = iginst(k, Ofmul, 4, 0, d, t, grf(30+2*ch, 0, Rvec8));
		else if(tex)
			k = iginst(k, Ofmul, 4, 0, d, t, grf(p, sub+12, Rscalar));
		else if(!gouraud)
			k = iginst(k, Ofmov, 4, 0, d, grf(p, sub+12, Rscalar), none);
	}
	mlen = 8;
	if(zout){
		/*
		 * The discard rule: a fragment of alpha 0 (below half of
		 * 1/255) gets depth 1.0, the farthest, which fails Zless
		 * and Zless|Zequal against what is there, so that neither
		 * its colour nor its depth is written; the others keep
		 * their source depth.
		 *	mov(16) m8 g40		alpha, to the message
		 *	mul(16) g42 g40 -1e6
		 *	add.sat(16) g42 g42 1960	1 below 0.00196, 0 above
		 *	sel.ge(16) m10 g(s-2) g42	max: depth m10 m11
		 */
		k = iginst(k, Ofmov, 4, 0, mrf(8), grf(40, 0, Rvec8), none);
		k = iginst(k, Ofmul, 4, 0, grf(42, 0, 0), grf(40, 0, Rvec8), imm);
		k[-1] = fu(-1e6);
		k = iginst(k, Ofadd, 4, 0, grf(42, 0, 0), grf(42, 0, Rvec8), imm);
		k[-4] |= Sat;
		k[-1] = fu(1960);
		k = iginst(k, Ofsel, 4, 0, mrf(10), grf(s-2, 0, Rvec8), grf(42, 0, Rvec8));
		k[-4] |= Cge;
		mlen += 2;
	}
	k = ig.gen->rtwrite(k, 4, mlen, 0);
	for(ch = 0; ch < 8; ch++){	/* the EU prefetches past the end */
		k[0] = Ofnop;
		k[1] = k[2] = k[3] = 0;
		k += 4;
	}
}

/* each slot's last call and its vertices, for hangdump */
static Call	slotcall[Nslot];
static int	slotn[Nslot];

/* draw the n vertices at Vbuf */
static void
drawbatch(Call *c, int n)
{
	if(c->m.nf == 0)
		c->m.nf = Vfloats;
	slotcall[ig.slot] = *c;
	slotn[ig.slot] = n;
	run(ig.gen->mkbatch(c, n));
}

/*
 * What the batch the engine stopped in (a, its acthd) draws, to tell
 * which draw did not finish: the call, the units still busy, and the
 * vertices' extent, x y in pixels, z q in millionths.
 */
static void
hangdump(u32int a)
{
	Call *c;
	float *v;
	u32int u;
	int s, i, j, n, bad, lo[4], hi[4], x;

	print("igfx: instdone %#ux instdone1 %#ux instps %#ux\n",
		ig.mmio[Instdone], ig.mmio[Instdone1], ig.mmio[Instps]);
	if(a < Gbase || a >= Fixedend || (a - Gbase)%Slotsz < 0x2000)
		return;
	s = (a - Gbase)/Slotsz;
	c = &slotcall[s];
	n = slotn[s];
	print("igfx: slot %d, batch %ud at dword %d, depth at %#lux, %d vertices: op %d mode %#lux target %dx%d pitch %d dr %d %d %d %d"
		" tex %d fmt %#x %dx%d repl %d how %#x prog %d depth %d"
		" gouraud %d zdiscard %d opaque %d zonly %d\n",
		s, ig.slotseq[s], (a - (Gbase + s*Slotsz + 0x2000))/4, c->zga, n, c->op, c->mode, c->rtw, c->rth, c->rtpitch,
		c->dr.min.x, c->dr.min.y, c->dr.max.x, c->dr.max.y,
		c->ns, c->s[0].fmt, c->s[0].w, c->s[0].h, c->s[0].wrapu, c->s[0].how, c->prog,
		c->m.zbits,
		c->gouraud, c->zdiscard, c->opaque, c->zonly);
	if(c->vert != nil){
		print("igfx: a vertex part of %d fields, %d words, %d uniforms, rel %d\n",
			c->vert->nf, c->vert->nw, c->vert->nuni, c->vert->rel);
		return;
	}
	v = gpage(Gbase + s*Slotsz + 0x20000);
	bad = 0;
	for(j = 0; j < 4; j++){
		lo[j] = 0x7FFFFFFF;
		hi[j] = -0x7FFFFFFF;
	}
	for(i = 0; i < n && (i+1)*c->m.nf*4 <= Vmem; i++)
		for(j = 0; j < c->m.nf; j++){
			u = fu(v[i*c->m.nf+j]);
			if((u>>23 & 0xFF) == 0xFF){
				bad++;
				continue;
			}
			if(j >= 4)
				continue;
			x = j < 2 ? v[i*c->m.nf+j] : v[i*c->m.nf+j]*1e6;
			if(x < lo[j])
				lo[j] = x;
			if(x > hi[j])
				hi[j] = x;
		}
	print("igfx: x %d..%d y %d..%d z %d..%d q %d..%d, %d not finite\n",
		lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3], bad);
}

/* the queued draws by memdraw, when the GPU cannot */
static void
dqmemdraw(int n)
{
	int i;

	dq.replay = 1;
	for(i = 0; i < n; i++)
		memimagedraw(&dq.dst, dq.e[i].r, &dq.src, dq.src.r.min,
			&dq.mask, dq.e[i].mp, SoverD);
	dq.replay = 0;
}

/* the GPU is to draw on i itself, not on a copy */
static void
todraw(Memimage *i)
{
	Zcopy *z;

	z = cof(i->data);
	if(z != nil){
		untile(i);
		z->state = Zcpu;
	}
}

/* the CPU's way to do copytiled's down, with the engine off */
static void
readtiled(Memimage *i, Zcopy *z)
{
	int x, y;
	u32int *p;

	for(y = 0; y < Dy(z->r); y++){
		p = (u32int*)byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		for(x = 0; x < Dx(z->r); x++)
			p[x] = *(u32int*)(z->t + ztile(z, x, y));
	}
}

/*
 * Copy md's pixels to its tiled copy z, or, down, z to them, as one
 * batch of two triangles; as igfxcopy, but of one image. 0 if it
 * can't: only down, never.
 */
static int
copytiled(Memdata *md, Zcopy *z, int down)
{
	static Call c;
	Memimage i;
	Csrc *s;
	Hw *h;
	Gmap **m;
	float *g;
	ulong tiled, linear;
	int j, k, w, y, n;

	h = md->hw;
	memset(&i, 0, sizeof i);
	i.data = md;
	i.r = z->r;
	i.zero = z->zero;
	i.width = z->width;
	i.depth = 32;
	w = Dx(z->r);
	y = Dy(z->r);
	n = z->width*sizeof(ulong);
	m = down ? &h->rt : &h->tex;
	if(ig.init <= 0
	|| (tiled = gaddr(&z->m, z->t, z->size)) == ~0
	|| (linear = gaddr(m, byteaddr(&i, i.r.min), (ulong)(y-1)*n + w*4)) == ~0
	|| slotfree() < 0 || ig.init <= 0){
		if(!down)
			return 0;
		hwwait(h);
		readtiled(&i, z);
		z->state = Zsame;
		return 1;
	}
	memset(&c, 0, sizeof c);
	c.op = S;
	c.m.tex = 1;
	c.m.flat = 1;
	c.m.t[0].nearest = 1;
	c.m.t[0].tw = w;
	c.m.t[0].th = y;
	c.rtw = w;
	c.rth = y;
	c.dr = Rect(0, 0, w, y);
	c.rtfmt = B8G8R8A8;
	c.rttiled = !down;
	c.rtga = down ? linear : tiled;
	c.rtpitch = down ? n : z->pitch;
	c.gm[0] = z->m;
	c.gm[1] = *m;
	c.ns = 1;
	s = &c.s[0];
	s->fmt = texfmt(ARGB32, c.sw);
	s->w = w;
	s->h = y;
	s->ga = down ? tiled : linear;
	s->pitch = down ? z->pitch : n;
	s->tiled = down;
	ig.gen->setstate(&c);
	g = gpage(Vbuf);
	for(j = 0; j < 6; j++){
		k = "\0\1\2\2\1\3"[j];
		*g++ = (k & 1)*w;
		*g++ = (k>>1)*y;
		*g++ = 0;
		*g++ = 1;
		*g++ = 1;		/* c: white */
		*g++ = 1;
		*g++ = 1;
		*g++ = 1;
		*g++ = k & 1;
		*g++ = k>>1;
		*g++ = 0;
		*g++ = 1;
	}
	drawbatch(&c, 6);
	gstamp(c.gm[0]);
	gstamp(c.gm[1]);
	h->seq = ig.seq;
	if(down)
		h->drawn = ig.seq;
	z->state = Zsame;
	return 1;
}

/*
 * The queued draws, as one batch: two triangles each, textured with
 * the mask, whose value the shader multiplies the colour by (sw takes
 * all four channels from the mask's). The colour is opaque, so the
 * alpha is the mask's value, and the blender's one rounding of
 * colour·mask + dst·(1 - mask) is memdraw's CALC12.
 */
static void
dqflush(void)
{
	static Call c;
	Memimage *dst, *mask;
	Dqent *e;
	Hw *hd, *hm;
	float *g, col[4], x, y, u, v;
	int i, j, k, n, w, h;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	n = dq.n;
	if(n == 0)
		return;
	dq.n = 0;	/* a memsync from here on does not come back */
	dst = &dq.dst;
	mask = &dq.mask;
	memset(&c, 0, sizeof c);
	c.op = SoverD;
	c.m.tex = 1;
	c.m.o = dst->r.min;
	c.m.t[0].tw = Dx(mask->r);
	c.m.t[0].th = Dy(mask->r);
	c.ns = 1;
	c.s[0].fmt = L8;	/* sw is 0: the value, for all four */
	c.s[0].w = c.m.t[0].tw;
	c.s[0].h = c.m.t[0].th;
	c.s[0].pitch = mask->width*sizeof(ulong);
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	c.rtfmt = B8G8R8A8;
	c.rtpitch = dst->width*sizeof(ulong);
	c.dr = rectsubpt(dq.bbox, c.m.o);
	if(!rectclip(&c.dr, Rect(0, 0, c.rtw, c.rth)))
		return;
	todraw(dst);
	if(ig.init <= 0 || (hd = gethw(dst->data)) == nil || (hm = gethw(mask->data)) == nil
	|| (c.rtga = gaddr(&hd->rt, byteaddr(dst, dst->r.min),
		(ulong)(c.rth-1)*c.rtpitch + c.rtw*4)) == ~0
	|| (c.s[0].ga = gaddr(&hm->tex, byteaddr(mask, mask->r.min),
		(ulong)(c.s[0].h-1)*c.s[0].pitch + c.s[0].w)) == ~0
	|| (c.s[0].ga & 3) != 0
	|| slotfree() < 0 || ig.init <= 0){
		dqmemdraw(n);
		return;
	}
	c.gm[0] = hd->rt;
	c.gm[1] = hm->tex;
	ig.gen->setstate(&c);
	for(i = 0; i < 4; i++)
		col[i] = (dq.srgba >> (24-8*i) & 0xFF)*(1.0/255);
	g = gpage(Vbuf);
	for(e = dq.e; e < dq.e + n; e++){
		w = Dx(e->r);
		h = Dy(e->r);
		x = e->r.min.x - c.m.o.x;
		y = e->r.min.y - c.m.o.y;
		u = e->mp.x - mask->r.min.x;
		v = e->mp.y - mask->r.min.y;
		for(j = 0; j < 6; j++){
			k = corner[j];
			g[0] = x + (k & 1)*w;
			g[1] = y + (k>>1)*h;
			g[2] = 0;
			g[3] = 1;
			g[4] = col[0];
			g[5] = col[1];
			g[6] = col[2];
			g[7] = col[3];
			g[8] = (u + (k & 1)*w)/c.m.t[0].tw;
			g[9] = (v + (k>>1)*h)/c.m.t[0].th;
			g[10] = 0;
			g[11] = 1;
			g += Vfloats;
		}
	}
	drawbatch(&c, 6*n);
	gstamp(c.gm[0]);
	gstamp(c.gm[1]);
	hd->seq = hd->drawn = ig.seq;
	hd->disc = 0;
	hm->seq = ig.seq;
	gpu2dcalls++;
}

/*
 * The image of md (any, if nil) is about to be touched: the queue goes
 * out if it draws on it, or if it reads what is to be written. Reads
 * of the colour and the mask can go first: memimagedraw reads the
 * colour before every glyph.
 */
static void
dqtouch(Memdata *md, int mode)
{
	if(md == nil || md == dq.dst.data
	|| mode != Mread && (md == dq.mask.data || md == dq.src.data))
		dqflush();
}

/* gpuflush: the screen is about to be shown, with softscreen or without */
static void
dqscreen(void)
{
	if(dq.n != 0 && dq.dst.data == ig.scr->gscreendata)
		dqflush();
}

/*
 * What p->code needs, but for its sources' places: its shader, and
 * what that takes. 0 if memdraw must draw it.
 */
static int
setcode(Call *c, Memtriparam *p, Memimage **im, Memimage **tex)
{
	float s[Maxsrc][4];
	ulong swap;
	int i, sw[4];
	Memimage *m;

	swap = 0;
	for(i = 0; i < c->ns; i++){
		m = im[i];
		sw[0] = 0;
		if(m->flags & Fbuf && !isfloatchan(m->chan)){
			c->s[i].fmt = m->depth == 16 ? R16 : R24X8;
			c->s[i].tiled = 1;
		}else if((c->s[i].fmt = texfmt(tex[i]->chan, sw)) < 0)
			return gpuleft("src");
		if(sw[0] != 0)
			swap |= 1<<i;
		/* past an edge, a surface without alpha answers alpha 1, not 0; a depth's is 1 */
		if((c->s[i].how & (Gclampu|Gclampv)) != (Gclampu|Gclampv)
		&& ((m->flags & Frepl) == 0 && (m->flags & (Falpha|Fbuf)) == 0
			|| (m->flags & Frepl) != 0 && tex[i] == m && !rectinrect(Rect(-Far, -Far, Far, Far), m->clipr)))
			return gpuleft("src");
		if(tex[i] == m && !rectinrect(m->r, m->clipr))
			return gpuleft("src");
		s[i][0] = -m->r.min.x;
		s[i][1] = -m->r.min.y;
		s[i][2] = 1.0/Dx(m->r);
		s[i][3] = 1.0/Dy(m->r);
	}
	if((c->kern = progkern(p->code, swap)) == nil)
		return gpuleft("program");
	c->kga = gaddr(&c->kern->m, (uchar*)c->kern->k, c->kern->n*sizeof(u32int));
	if(c->kga == ~0)
		return 0;
	c->gm[4+Maxsrc] = c->kern->m;
	for(i = 0; i < c->kern->s->nuni; i++)
		c->push[i] = _progunival(p->code, c->kern->s, i, s, p->arg);
	c->m.prog = 1;
	c->m.npass = p->code->npass;
	return 1;
}

/*
 * The vertex part of p's program: its shader, and its buffers, whose
 * Hws are for igfxtri to mark. 0 if the CPU must run it.
 */
static int
setvert(Call *c, Memtriparam *p, Hw **hv, Hw **hi)
{
	Memprogtris *t;
	uvlong n;

	t = p->verts;
	if(t->p->vtex || (c->vert = vertkern(t->p)) == nil)
		return gpuleft("program");
	c->narg = t->p->narg;
	c->args = t->arg;
	if(c->vert->rel && c->narg > (Vmem - Vargs)/4)
		return gpuleft("program");
	vertpush(c->vert, t->p, t->arg, p->o.x - c->m.o.x, p->o.y - c->m.o.y, c->vpush);
	c->nv = t->nv;
	c->vsize = t->p->vsize;
	c->base = t->base;
	c->first = t->first;
	n = (uvlong)t->nv*c->vsize;
	if(t->vb == nil || t->n > 1<<30 || n >= 1<<30 || (*hv = gethw(t->vb->data)) == nil
	|| (c->vga = gaddr(&(*hv)->tex, t->v, n)) == ~0)
		return 0;
	c->gm[2+Maxsrc] = (*hv)->tex;
	if(t->i == nil)
		return 1;
	if(t->ib == nil)
		return 0;
	c->ibytes = Dx(t->ib->r)*Dy(t->ib->r);
	if((*hi = gethw(t->ib->data)) == nil
	|| (c->iga = gaddr(&(*hi)->tex, t->i, c->ibytes)) == ~0)
		return 0;
	c->gm[3+Maxsrc] = (*hi)->tex;
	return 1;
}

/* where the GPU has zb's copy z, with what memdraw drew in it; ~0 if it can't */
static ulong
zuse(Memimage *zb, Zcopy *z)
{
	ulong ga;

	ga = gaddr(&z->m, z->t, z->size);
	if(ga != ~0 && z->state == Zcpu){
		if(hwwait(zb->data->hw) < 0)
			return ~0;
		zupload(zb, z);
		z->state = Zsame;
	}
	return ga;
}

/*
 * The blender's factors of the source and of the destination, colour
 * and alpha alike (premultiplied), as Gen6 and Gen9 number them; 0 if
 * the draw op needs no blending.
 */
int
blendfactors(Call *c, int *src, int *dst)
{
	switch(c->op){
	case SoverD:
		if(c->opaque)
			return 0;
		*src = 0x01;	/* one */
		*dst = 0x13;	/* 1 - source alpha */
		return 1;
	case DinS:
		*src = 0x11;	/* zero */
		*dst = 0x03;	/* source alpha */
		return 1;
	case DoutS:
		*src = 0x11;
		*dst = 0x13;
		return 1;
	}
	return 0;
}

/* st changes a stencil where a test fails, as for a fragment that is discarded it must not */
static int
failwrites(Stencil *st)
{
	return st->front.fail != Stkeep || st->front.zfail != Stkeep
		|| st->back.fail != Stkeep || st->back.zfail != Stkeep;
}

/*
 * p's triangles into p->dst, clipped to r; the depth of dst pixel q
 * is at q+zoff in p->zbuf. 0 leaves the call to memdraw.
 */
static int
igfxtri(Memtriparam *p, Rectangle r, Point zoff)
{
	static Call c;
	Memimage *dst, *zb, *src, *im[Maxsrc], *tex[Maxsrc];	/* tex: im, or all its levels */
	Memmips *mip[Maxsrc];
	Memprog *code;
	Memprogtris *vt;
	Zcopy *z, *sz, *tt, *ts[Maxsrc];	/* the tiled copies: dst's, the sources' */
	Hw *hd, *hs[Maxsrc], *hv, *hi;
	float *g;
	ulong ga;
	int i, n, k, plain, nim, prog;

	dst = p->dst;
	zb = p->zbuf;
	src = p->src;
	code = p->code;
	vt = p->verts;
	if(vt != nil && code == nil)
		return gpuleft("program");
	if(dq.n != 0)
		dqflush();
	switch(p->op){
	case S:
	case SoverD:
		break;
	case D:			/* for its depth and stencil alone */
		if(zb == nil)
			return 1;
		break;
	case DinS:
	case DoutS:
		/* what the discard rule drops with depth written: not done */
		if(zb != nil && (p->mode & Zwrite))
			return gpuleft("drawop");
		break;
	default:
		return gpuleft("drawop");
	}
	if(zb != nil && !(zb->flags&Fbuf))
		return gpuleft("dst");
	if(dst->chan != XRGB32 && dst->chan != ARGB32 && dst->chan != ABGR64 || !memapart(dst->data))
		return gpuleft("dst");
	im[0] = src;
	mip[0] = p->mip;
	prog = p->op == D ? 0 : p->prog;
	nim = code != nil ? code->nsrc : p->op == D ? 1 : 1+p->nmore;
	if(nim > Maxsrc || code != nil && code->npass > Maxpass)
		return gpuleft("program");
	for(i = 1; i < nim; i++){
		im[i] = p->more[i-1].i;
		mip[i] = p->more[i-1].mip;
	}
	for(i = 0; i < nim; i++)
		if(im[i]->data == dst->data || im[i]->flags & Fbuf && code == nil)
			return gpuleft("src");
	if(!rectclip(&r, p->r))
		return 1;

	/* the copies first: they are batches of their own */
	for(i = 0; i < nim; i++){
		ts[i] = nil;
		tex[i] = mip[i] != nil ? mip[i]->i : im[i];
		if((ts[i] = cof(tex[i]->data)) == nil)
			continue;
		if(ts[i]->state == Zcpu || mip[i] != nil || !sameview(ts[i], tex[i])){
			untile(tex[i]);
			ts[i] = nil;
		}
	}
	tt = nil;
	if(zb == nil || eqpt(subpt(zb->r.min, zoff), dst->r.min))
		tt = tiletarget(dst, zb != nil || code != nil, p->op == S && ig.whole && eqrect(r, dst->r));
	if(tt == nil)
		todraw(dst);

	memset(&c, 0, sizeof c);
	c.op = p->op;
	c.mode = p->mode;
	c.prog = prog;
	c.ns = nim;
	for(i = 0; i < nim; i++){
		if(mip[i] != nil)
			c.s[i].lod = mip[i]->n;
		c.s[i].how = i > 0 ? p->more[i-1].how : p->mode & (Gsmooth|Gclampu|Gclampv);
	}

	/* the source: a plain colour, or a texture the sampler can read (§5.3) */
	plain = code == nil && (p->op == D || prog == 0 && (src->flags & (Frepl|Fsimple)) == (Frepl|Fsimple));
	if(code != nil){
		if(!setcode(&c, p, im, tex))
			return 0;
	}else if(p->op == D){
		c.ns = 0;
		c.m.srgba = ~0;
	}else if(!settex(&c.m.t[0], src, p->sp, c.s[0].how, reach(p, 0, p->sp)))
		return gpuleft("src");
	else if(plain){
		c.ns = 0;
		/* a 1×1 colour the GPU does not draw on: no need to wait (memsync) */
		if(zof(src->data) != nil)
			memsync(src, src->r, Mread);
		c.m.srgba = _imgtorgba(src, _pixelbits(src, src->r.min));
		if(c.m.srgba == 0 && p->op == SoverD)
			return 1;	/* every fragment 0, discarded */
	}else{
		if((c.s[0].fmt = texfmt(tex[0]->chan, c.sw)) < 0)
			return gpuleft("src");
		c.m.tex = 1;
	}
	switch(prog){
	case Pmul:
		c.m.tex = 2;
		if(!settex(&c.m.t[1], im[1], p->more[0].sp, c.s[1].how, reach(p, 1, p->more[0].sp)))
			return gpuleft("src");
		break;
	case Pyuv:
		/* one u, v for all three, 0 to 1 over the luma plane */
		n = ((p->mode&Gsmooth) != 0) + ((p->more[0].how&Gsmooth) != 0)
			+ ((p->more[1].how&Gsmooth) != 0);
		c.m.t[0].mixed = n == 1 || n == 2;
		if(c.m.t[0].wrapu || c.m.t[0].wrapv)
			return gpuleft("src");
		c.su = c.sv = 1;
		if(Dx(im[1]->r) != Dx(src->r))
			c.su = Dx(src->r)*0.5/Dx(im[1]->r);
		if(Dy(im[1]->r) != Dy(src->r))
			c.sv = Dy(src->r)*0.5/Dy(im[1]->r);
		for(i = 0; i < 12; i++){
			if((p->arg[i]>>23 & 0xFF) > 127+20)
				return gpuleft("program");	/* floats would not do */
			c.mat[i/4][i%4] = uf(p->arg[i]);
		}
		for(i = 0; i < 3; i++)
			c.mat[i][3] *= 1.0/255;
		break;
	}
	/* past an edge, a surface without alpha answers alpha 1, not 0 */
	if(code == nil && !plain && prog != Pyuv && (p->op != S || dst->chan != XRGB32))
		for(i = 0; i < nim; i++)
			if(!(im[i]->flags&Falpha) && _memtripast(p, i))
				return gpuleft("src");
	for(i = 1; i < nim && code == nil; i++)
		if((im[i]->flags & Frepl) != 0 && prog == Pyuv
		|| !rectinrect(im[i]->r, im[i]->clipr) && prog == Pyuv
		|| (c.s[i].fmt = texfmt(tex[i]->chan, c.sw2)) < 0)
			return gpuleft("src");
	for(i = 0; i < c.ns; i++){
		if(Dx(im[i]->r) > Maxside || Dy(im[i]->r) > Maxside)
			return gpuleft("size");
		c.s[i].w = Dx(im[i]->r);
		c.s[i].h = Dy(im[i]->r);
		c.s[i].pitch = tex[i]->width*sizeof(ulong);
		c.s[i].wrapu = (im[i]->flags & Frepl) != 0 && !(c.s[i].how & Gclampu);
		c.s[i].wrapv = (im[i]->flags & Frepl) != 0 && !(c.s[i].how & Gclampv);
	}

	/* the target's origin: where the depth buffer lines up with dst */
	z = nil;
	c.m.o = dst->r.min;
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	if(zb != nil){
		if((z = getz(zb)) == nil)
			return gpuleft("depth");
		c.m.o = subpt(zb->r.min, zoff);
		if(c.m.o.x < dst->r.min.x || c.m.o.y < dst->r.min.y)
			return gpuleft("depth");
		c.rtw = Dx(zb->r);
		c.rth = Dy(zb->r);
		if(c.rtw > dst->r.max.x - c.m.o.x)
			c.rtw = dst->r.max.x - c.m.o.x;
		if(c.rth > dst->r.max.y - c.m.o.y)
			c.rth = dst->r.max.y - c.m.o.y;
		c.m.zbits = z->bpp == 2 ? 16 : 24;
	}
	if(c.rtw > Maxrt || c.rth > Maxrt || c.rtw <= 0 || c.rth <= 0)
		return gpuleft("size");
	c.dr = rectsubpt(r, c.m.o);
	if(!rectclip(&c.dr, Rect(0, 0, c.rtw, c.rth)))
		return 1;
	c.m.clip = insetrect(c.dr, -Margin);
	c.z = z;
	if(z != nil && z->stencil)
		c.stencil = p->stencil;
	c.zonly = p->op == D && (code == nil || !c.kern->kil);

	/*
	 * The discard rule (§4) under SoverD: the shader sends a far
	 * depth for what it drops (mkkernel), which only Zless and
	 * Zless|Zequal reject, and which costs about four times the fill
	 * rate, so only where something is discarded.
	 */
	if(code == nil && p->op == SoverD && z != nil && (p->mode & Zwrite || c.stencil != nil)){
		if(prog == Pyuv)
			n = discards(src, p->v, p->n, 1, 0xFF);	/* opaque but for c */
		else
			n = discards(tex[0], p->v, p->n, plain, c.m.srgba);
		if(prog == Pmul && (k = discards(tex[1], p->v, 0, 0, 0)) > n)
			n = k;
		if(n == Kclear && !plain && prog != Pyuv
		&& (_memtripast(p, 0) || prog == Pmul && _memtripast(p, 1)))
			n = Kkill;
		switch(n){
		case Kadd:
			return gpuleft("depth");	/* for now */
		case Kkill:
			if((p->mode & Zalways) != Zless && (p->mode & Zalways) != (Zless|Zequal))
				return gpuleft("depth");
			if(c.stencil != nil && failwrites(c.stencil))
				return gpuleft("stencil");
			c.zdiscard = 1;
			break;
		}
	}

	/* the pages: the target's rows, the texture's, the depth copy */
	if((hd = gethw(dst->data)) == nil)
		return 0;
	if(tt != nil)
		ga = gaddr(&tt->m, tt->t, tt->size);
	else
		ga = gaddr(&hd->rt, byteaddr(dst, c.m.o), (ulong)(c.rth-1)*dst->width*sizeof(ulong) + c.rtw*(dst->depth/8));
	if(ga == ~0)
		return 0;
	c.gm[0] = tt != nil ? tt->m : hd->rt;
	c.rtga = ga;
	c.rtfmt = dst->chan == ABGR64 ? R16G16B16A16F : B8G8R8A8;
	c.rtpitch = tt != nil ? tt->pitch : dst->width*sizeof(ulong);
	c.rttiled = tt != nil;
	for(i = 0; i < c.ns; i++){
		if((hs[i] = gethw(tex[i]->data)) == nil)
			return 0;
		if(c.s[i].tiled){
			if((sz = getz(tex[i])) == nil)
				return gpuleft("src");
			if((c.s[i].ga = zuse(tex[i], sz)) == ~0)
				return 0;
			c.gm[2+i] = sz->m;
			c.s[i].pitch = sz->pitch;
			continue;
		}
		if(ts[i] != nil){
			if((c.s[i].ga = gaddr(&ts[i]->m, ts[i]->t, ts[i]->size)) == ~0)
				return 0;
			c.gm[2+i] = ts[i]->m;
			c.s[i].pitch = ts[i]->pitch;
			c.s[i].tiled = 1;
			continue;
		}
		ga = gaddr(&hs[i]->tex, byteaddr(tex[i], tex[i]->r.min),
			(ulong)(Dy(tex[i]->r)-1)*tex[i]->width*sizeof(ulong) + (Dx(tex[i]->r)*tex[i]->depth+7)/8);
		if(ga == ~0)
			return 0;
		c.gm[2+i] = hs[i]->tex;
		if(ga & 3)
			return 0;	/* a surface starts on 4 bytes */
		c.s[i].ga = ga;
	}
	if(z != nil){
		if((c.zga = zuse(zb, z)) == ~0)
			return 0;
		c.gm[1] = z->m;
	}

	hv = hi = nil;
	if(vt != nil && !setvert(&c, p, &hv, &hi))
		return 0;

	/* the vertices, clipped where they leave the guard band */
	c.m.nf = code != nil ? 4 + 4*(code->npass > 0 ? code->npass : 1) : Vfloats;
	i = (p->n/3)*3*(Maxclip-2)*c.m.nf;
	if(ig.ngv < i){
		g = malloc((i + 4*Maxclip*c.m.nf)*sizeof(float));
		if(g == nil)
			return 0;
		free(ig.gv);
		ig.gv = g;
		ig.ngv = i;
	}
	c.gouraud = 0;
	for(i = 0; i+3 <= p->n; i += 3)
		if(p->v[i].c != p->v[i+1].c || p->v[i].c != p->v[i+2].c){
			c.gouraud = 1;
			break;
		}
	c.m.flat = !c.gouraud;
	/* an opaque source and opaque c: no blending, no read of dst */
	c.opaque = code == nil && plain && (c.m.srgba & 0xFF) == 0xFF || prog == Pyuv;
	for(i = 0; c.opaque && i < p->n; i++)
		if((p->v[i].c & 0xFF) != 0xFF)
			c.opaque = 0;
	/*
	 * Depth with the biased mapping (arith/t420 §3.2): for D16,
	 * (z·2⁻¹⁶ − ½)/(2¹⁶ − 1), so that the hardware's rounding of
	 * f·(2¹⁶ − 1) is z>>16, memdraw's truncation; D24 alike.
	 */
	c.m.zs = c.m.zb = 0;
	if(c.m.zbits == 16){
		c.m.zs = 1.0/65536/65535;
		c.m.zb = -0.5/65535;
	}else if(c.m.zbits == 24){
		c.m.zs = 1.0/256/16777215;
		c.m.zb = -0.5/16777215;
	}
	c.zs = 4294967296.0*c.m.zs;
	c.zb = c.m.zb;
	n = 0;
	for(i = 0; i+3 <= p->n; i += 3)
		n += tri(&c.m, &p->v[i], p->uv2 != nil ? &p->uv2[i] : nil,
			code != nil ? p->pass + i*4*code->npass : nil, p->mode, ig.gv + n*c.m.nf);
	if(vt != nil)
		n = vt->n;

	for(i = 0; i < n; i += k){
		k = n - i;
		if(vt == nil && k > Vmem/(4*c.m.nf))
			k = Vmem/(4*c.m.nf)/3*3;
		if(slotfree() < 0 || ig.init <= 0)	/* off, or reset by a wait above */
			break;
		ig.gen->setstate(&c);
		if(vt == nil)
			memmove(gpage(Vbuf), ig.gv + i*c.m.nf, k*c.m.nf*sizeof(float));
		drawbatch(&c, k);
	}
	for(k = 0; k < nelem(c.gm); k++)
		gstamp(c.gm[k]);
	if(i > 0){
		hd->seq = hd->drawn = ig.seq;
		hd->disc = 0;
		if(tt != nil)
			tt->state = Zgpu;
		for(k = 0; k < c.ns; k++)
			hs[k]->seq = ig.seq;
		if(hv != nil)
			hv->seq = ig.seq;
		if(hi != nil)
			hi->seq = ig.seq;
		if(z != nil){
			hd = zb->data->hw;
			hd->seq = hd->drawn = ig.seq;
		}
	}
	if(i < n)
		return i == 0 ? 0 : 1;
	if(z != nil && (p->mode & Zwrite || c.stencil != nil) && n > 0)
		z->state = Zgpu;
	return 1;
}

/* a table row's n texels: where between texels 0 and 1 of the planes */
static void
yuvtable(float *f, Memyuvtap *luma, Memyuvtap *chroma, int n, int ln, int cn)
{
	Memyuvtap *t;

	for(; n > 0; n--){
		t = luma++;
		*f++ = (t->i + 0.5 + (t->j != t->i ? t->f*(1.0/(1<<Yuvwbits)) : 0))/ln;
		t = chroma++;
		*f++ = (t->i + 0.5 + (t->j != t->i ? t->f*(1.0/(1<<Yuvwbits)) : 0))/cn;
	}
}

/*
 * The part r of a video picture, as two triangles shaded by
 * mkyuvkernel. The table it reads follows the vertices.
 */
static int
igfxyuv(Memyuvparam *par, Rectangle r)
{
	static Call c;
	Memimage *dst, *im[3];
	Memyuvmatrix *m;
	Memyuvtap *t;
	Hw *hd, *h[3];
	float *g, *tab;
	ulong ga;
	int i, k, nx, ny, w;
	enum { Tab = 0x1000 };	/* from Vbuf */

	if(dq.n != 0)
		dqflush();
	dst = par->dst;
	nx = Dx(r);
	ny = Dy(r);
	if(dst->chan != XRGB32 && dst->chan != ARGB32 || nx*ny < Mindraw
	|| !memapart(dst->data))
		return gpuleft("dst");
	memset(&c, 0, sizeof c);
	c.yuv = 1;
	c.opaque = 1;
	c.op = S;
	c.m.o = dst->r.min;
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	if(c.rtw > Maxrt || c.rth > Maxrt)
		return gpuleft("size");
	c.dr = rectsubpt(r, c.m.o);
	todraw(dst);
	if((hd = gethw(dst->data)) == nil)
		return 0;
	c.rtfmt = B8G8R8A8;
	c.rtpitch = dst->width*sizeof(ulong);
	c.rtga = gaddr(&hd->rt, byteaddr(dst, dst->r.min), (ulong)(c.rth-1)*c.rtpitch + c.rtw*4);
	if(c.rtga == ~0)
		return 0;
	c.gm[0] = hd->rt;

	im[0] = par->y;
	im[1] = par->u;
	im[2] = par->v;
	for(i = 0; i < 3; i++){
		w = Dx(im[i]->r);
		k = Dy(im[i]->r);
		if(w > Maxside || k > Maxside || (h[i] = gethw(im[i]->data)) == nil)
			return 0;
		ga = gaddr(&h[i]->tex, byteaddr(im[i], im[i]->r.min),
			(ulong)(k-1)*im[i]->width*sizeof(ulong) + w);
		if(ga == ~0 || (ga & 3) != 0)
			return 0;
		c.gm[1+i] = h[i]->tex;
		c.s[i].ga = ga;
		c.s[i].fmt = L8;
		c.s[i].w = w;
		c.s[i].h = k;
		c.s[i].pitch = im[i]->width*sizeof(ulong);
		c.s[i].how = Gclampu|Gclampv | (par->flags & Ysmooth ? Gsmooth : 0);
	}
	c.m.tex = 1;

	m = _memyuvmatrix(par->flags);
	for(i = 0; i < 3; i++)
		c.mat[i][0] = m->y*(1.0/(1<<Yuvcbits));
	c.mat[0][2] = m->rv*(1.0/(1<<Yuvcbits));
	c.mat[1][1] = m->gu*(1.0/(1<<Yuvcbits));
	c.mat[1][2] = m->gv*(1.0/(1<<Yuvcbits));
	c.mat[2][1] = m->bu*(1.0/(1<<Yuvcbits));
	for(i = 0; i < 3; i++)
		c.mat[i][3] = -(c.mat[i][0]*m->y0 + (c.mat[i][1] + c.mat[i][2])*128)/255;

	w = nx > ny ? nx : ny;		/* the table's */
	t = malloc(2*w*sizeof *t);
	if(t == nil)
		return 0;
	if(slotfree() < 0 || ig.init <= 0){
		free(t);
		return 0;
	}
	c.ns = 4;
	c.s[3].ga = Vbuf + Tab;
	c.s[3].fmt = R32G32F;
	c.s[3].w = w;
	c.s[3].h = 2;
	c.s[3].pitch = w*2*sizeof(float);
	c.s[3].how = Gclampu|Gclampv;
	ig.gen->setstate(&c);
	tab = gpage(Vbuf + Tab);
	_memyuvtaps(par, 0, r.min.x, nx, t, t+nx);
	yuvtable(tab, t, t+nx, nx, c.s[0].w, c.s[1].w);
	_memyuvtaps(par, 1, r.min.y, ny, t, t+ny);
	yuvtable(tab + 2*w, t, t+ny, ny, c.s[0].h, c.s[1].h);
	free(t);

	g = gpage(Vbuf);
	for(i = 0; i < 6; i++){
		k = "\0\1\2\2\1\3"[i];
		*g++ = c.dr.min.x + (k & 1)*nx;
		*g++ = c.dr.min.y + (k>>1)*ny;
		*g++ = 0;
		*g++ = 1;
		*g++ = 1;		/* c: white, for its alpha */
		*g++ = 1;
		*g++ = 1;
		*g++ = 1;
		*g++ = (double)((k & 1)*nx)/w;
		*g++ = (double)((k>>1)*ny)/w;
		*g++ = 0.25;
		*g++ = 0.75;
	}
	drawbatch(&c, 6);
	for(i = 0; i < nelem(c.gm); i++)
		gstamp(c.gm[i]);
	hd->seq = hd->drawn = ig.seq;
	hd->disc = 0;
	for(i = 0; i < 3; i++)
		h[i]->seq = ig.seq;
	return 1;
}

/*
 * igfxdraw: depth copy z filled with v, a pixel as memdraw has it, by a
 * rectangle that passes the tests always and writes depth, and stencil.
 * Its depth is exact: constant over the rectangle, at the middle of
 * v's unit of the biased mapping. For Z24 only 0 and 2²⁴ − 1, as a
 * float carries no more exactly. 0 leaves it to the CPU.
 */
static int
igfxzclear(Zcopy *z, u32int v)
{
	Call c;
	float *g;
	double col[4], x, y, zz, zero[2];
	int i, k;
	Stencil st;

	if(z->bpp == 4 && v>>8 != 0 && v>>8 != 0xFFFFFF)
		return 0;
	memset(&c, 0, sizeof c);
	c.zonly = 1;
	c.op = D;
	c.mode = Zalways|Zwrite;
	c.m.flat = 1;
	c.m.srgba = ~0;
	c.opaque = 1;
	c.z = z;
	if(z->stencil){
		memset(&st, 0, sizeof st);
		st.ref = v;
		st.wmask = 0xFF;
		st.front.func = Zalways;
		st.front.pass = Streplace;
		st.back = st.front;
		c.stencil = &st;
	}
	c.rtw = Dx(z->r);
	c.rth = Dy(z->r);
	if(c.rtw > Maxrt || c.rth > Maxrt || c.rtw <= 0 || c.rth <= 0)
		return 0;
	c.dr = Rect(0, 0, c.rtw, c.rth);
	c.zga = gaddr(&z->m, z->t, z->size);
	if(c.zga == ~0)
		return 0;
	if(z->bpp == 2){
		c.m.zbits = 16;
		c.m.zs = 1.0/65536/65535;
		c.m.zb = -0.5/65535;
		zz = (double)(v & 0xFFFF)*65536 + 32768;
	}else{
		c.m.zbits = 24;
		c.m.zs = 1.0/256/16777215;
		c.m.zb = -0.5/16777215;
		zz = (double)(v & ~0xFF) + 128;
	}
	for(i = 0; i < 4; i++)
		col[i] = 255;
	zero[0] = zero[1] = 0;
	if(ig.ngv < 6*Vfloats){
		g = malloc(6*Vfloats*sizeof(float));
		if(g == nil)
			return 0;
		free(ig.gv);
		ig.gv = g;
		ig.ngv = 6*Vfloats;
	}
	for(i = 0; i < 6; i++){
		/* the corners 0 1 2, 2 1 3 */
		k = "\0\1\2\2\1\3"[i];
		x = (k & 1 ? c.rtw : 0) << 4;
		y = (k & 2 ? c.rth : 0) << 4;
		emit(&c.m, ig.gv + i*Vfloats, x, y, zz, col, 1, zero, zero);
	}
	if(slotfree() < 0 || ig.init <= 0)
		return 0;
	ig.gen->setstate(&c);
	memmove(gpage(Vbuf), ig.gv, 6*Vfloats*sizeof(float));
	drawbatch(&c, 6);
	gstamp(z->m);
	z->state = Zgpu;
	return 1;
}

static int (*othertri)(Memtriparam*, Rectangle, Point);
static int (*otheryuv)(Memyuvparam*, Rectangle);
static int	igfxfirst(Memdrawparam*);

/* the engine started, if it was not */
static int
igfxon(void)
{
	if(ig.init == 0){
		ig.init = -1;	/* its prints may draw */
		ig.init = igfxinit();
		if(ig.init > 0){
			memsynchook = igfxsync;
			memfreehook = igfxfreed;
			gpudraw = igfxdraw;
			gpubusy = igfxbusy;
			gpuflush = dqscreen;
		}else{			/* not this GPU */
			if(gpudraw == igfxfirst)
				gpudraw = nil;
		}
	}
	return ig.init > 0;
}

/*
 * For the video engine, a ring of its own on the same chip: the
 * registers, awake, and Vidsz bytes of graphics addresses. 0 if they
 * can't be had. drawlock is held, here and in igfxmap.
 */
ulong
igfxvideo(u32int **mmio, int *swizzle, int *gen)
{
	if(!hwaccel || !igfxon())
		return 0;
	*mmio = ig.mmio;
	*swizzle = ig.swizzle;
	*gen = ig.gen->gen;
	return ig.vid;
}

/* map kernel memory at ga, which no batch in flight uses */
void
igfxmap(ulong ga, void *p, ulong n)
{
	gttwrite(ga, (uintptr)p, (uintptr)p + n);
}

/* gpudraw until the first 'd' worth starting the engine for */
static int
igfxfirst(Memdrawparam *par)
{
	if(!may2d())
		return 0;
	if(par->op != SoverD || par->dst->depth != 32
	|| (par->state & Fullmask) == Fullmask
		&& ((par->state & Simplesrc) != 0 || (par->src->flags & Falpha) == 0)
	|| (par->state & Fullmask) != Fullmask
		&& (par->mask == nil || par->mask->chan != GREY8))
		return 0;
	return igfxon() && igfxdraw(par);
}

static int
igfxgo(Memtriparam *p, Rectangle r, Point zoff)
{
	Rectangle b;
	int n;

	if(!hwaccel)	/* echo hwaccel off >/dev/vgactl */
		return 0;
	if(ig.init == 0){
		igfxon();
		memtrimips(p);		/* memmiprows may have changed */
	}
	if(ig.init < 0)
		return othertri != nil && p->verts == nil ? othertri(p, r, zoff) : 0;
	gpuleft("memory");	/* unless it says otherwise */
	/*
	 * No batch is to take so long that it looks hung (waitseq), or
	 * the screen waits for it: a long program draws a part of the
	 * rows at a time, in whole blocks of pixels. The first tells
	 * whether the GPU draws them all.
	 */
	if(p->code == nil || p->code->npix < Longprog || !rectclip(&r, p->r))
		return igfxtri(p, r, zoff);
	n = Maxwork/p->code->npix/Dx(r) & ~7;
	if(n < 8)
		n = 8;
	for(b = r; b.min.y < r.max.y; b.min.y = b.max.y){
		b.max.y = (b.min.y & ~7) + n;
		if(b.max.y > r.max.y)
			b.max.y = r.max.y;
		if(!igfxtri(p, b, zoff))
			return b.min.y > r.min.y;
	}
	return 1;
}

static int
igfxyuvgo(Memyuvparam *par, Rectangle r)
{
	if(!may2d())
		return 0;
	if(igfxon()){
		gpuleft("memory");
		return igfxyuv(par, r);
	}
	return otheryuv != nil ? otheryuv(par, r) : 0;
}

/* after virglcheck in the configuration: another GPU's, if not this one */
void
igfxtrilink(void)
{
	othertri = gputri;
	gputri = igfxgo;
	gpuverts = igfxgo;
	if(gpudraw == nil)
		gpudraw = igfxfirst;
	otheryuv = gpuyuv;
	gpuyuv = igfxyuvgo;
}
