/*
 * igfxtri.c's Gen9, Skylake (HD 520): its registers, its batches, and
 * how its shader instructions are encoded.
 *
 * The engines still take a plain ring in the GTT, as Gen6's, instead
 * of the context lists other systems use. With no context, sleep
 * (RC6) may lose the engine's state, so every batch sets all of it.
 *
 * Register and state layouts: the Skylake PRM, Mesa's
 * genxml/gen9.xml and brw_inst.h.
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

enum {
	Ggc	= 0x50,		/* PCI: bits 7:6, the GTT's size, 1<<n MB */
	Hwspga	= 0x2080/4,	/* the status page's graphics address */
	Mimode	= 0x209c/4,	/* masked bits; 8 stops the ring, 9 says it is idle */
	Resetctl	= 0x20d0/4,	/* masked: 0 asks for a reset, 1 ready for it, 2 a fatal error */
	Gfxmode	= 0x229c/4,	/* masked: 15 context lists, 3 the 48-bit page tables */
	Gttpat	= 0x40e0/4,	/* how the memory of a GTT entry is cached */
	Rtcr	= 0x4260/4,	/* 1 drops the render engine's translations */
	Fwake	= 0xa278/4,	/* masked: the render engine's forcewake, and its ack */
	Fwack	= 0xd84/4,
	Fwakegt	= 0xa188/4,	/* the same for what the engines share */
	Fwackgt	= 0x130044/4,
	Mocs	= 0xc800/4,	/* a command's memory object control, by index */
	L3mocs	= 0xb020/4,	/* and in the L3, two a register */

	/* memory object control, the index above bit 0 */
	Muncached	= 0<<1,		/* the screen's */
	Mcached	= 1<<1,		/* in the last-level cache, the CPU's too */

	/* state, offsets from State, the base of all state */
	Ssurf	= 0,		/* RENDER_SURFACE_STATE: the target */
	Sbind	= 0x40,		/* binding table */
	Sccvp	= 0xA0,		/* CC_VIEWPORT */
	Sblend	= 0x100,	/* BLEND_STATE, 64-aligned */
	Scc	= 0x140,	/* COLOR_CALC_STATE, 64-aligned */
	Ssamp	= 0x200,	/* SAMPLER_STATE, one a source */
	Sborder	= 0x300,	/* border colour: zero, transparent black */
	Ssrc	= 0x400,	/* RENDER_SURFACE_STATE: the sources, Srcsz each */
	Srcsz	= 0x40,

	D24X8	= 3,
	D16	= 5,

	Mrf	= 112,		/* the register m0 stands for: a last send's are here up */

	Bggtt	= 1<<24,	/* PIPE_CONTROL: the address is in the GTT */
};

/*
 * Bits to clear and to set in registers of the whole GPU, which i915
 * sets on every Skylake for errata, some of them hangs of the machine:
 * intel_workarounds.c, gen9_gt_workarounds_init, skl_gt_workarounds_init
 * and rcs_engine_wa_init. A reset of the engine loses some. Those of a
 * context are in regs, below.
 */
static u32int gtregs[][3] = {
	{ 0x0fdc, 3<<26|3<<24, 0 },	/* the slice reads of the rest are of */
	{ 0x4090, 0, 1<<25|1<<8 },	/* GAM_ECOCHK: no HDC invalidation, no kill logic */
	{ 0x4ddc, 0, 1<<31|1<<27 },	/* MMCD_MISC_CTRL */
	{ 0x940c, 0, 1<<14 },		/* UCGCTL4: the clock of GAFS stays on */
	{ 0xb004, 0, 1<<7 },		/* GARBCNTL: GAPS TSV credit fix */
	{ 0xb008, 1<<0, 0 },		/* no atomics in the L3: they hang it */
	{ 0xb118, 1<<22, 1<<21 },	/* L3SQCREG4: nor these; flush coherent lines */
	{ 0xb11c, 1<<8, 1<<2 },		/* SCRATCH1: LBS SLA retry timer */
};

static int
fwake(int req, int ack)
{
	int i;

	ig.mmio[req] = 1<<16 | 1;
	for(i = 0; i < 1000 && (ig.mmio[ack] & 1) == 0; i++)
		microdelay(10);
	return (ig.mmio[ack] & 1) != 0 ? 0 : -1;
}

static int
wake(void)
{
	int i, n;

	switch(ig.pci->did){
	default:
		return -1;
	case 0x1916:	/* GT2 */
		ig.maxthreads = 64;	/* of each of its three pixel dispatchers */
		ig.maxverts = 336;
		break;
	}
	n = pcicfgr16(ig.pci, Ggc)>>6 & 3;
	if(n == 0)
		return -1;
	ig.gtt = ig.mmio + (8<<20)/4;
	ig.ngtt = (1<<20<<n)/8;
	if(fwake(Fwakegt, Fwackgt) < 0 || fwake(Fwake, Fwack) < 0){
		print("igfx: no forcewake\n");
		return -1;
	}
	ig.mmio[Gfxmode] = (1<<15 | 1<<3)<<16;
	ig.mmio[Mimode] = 1<<8<<16;
	for(i = 0; i < nelem(gtregs); i++)
		ig.mmio[gtregs[i][0]/4] = ig.mmio[gtregs[i][0]/4] & ~gtregs[i][1] | gtregs[i][2];
	ig.mmio[0x20d4/4] = 1<<2<<16 | 1<<2;	/* CSFE_CHICKEN1: TLB invalidation at a switch */
	/*
	 * Entry 0 of the table, every GTT entry's: uncached, for the
	 * display does not look in the caches; what is not the screen's
	 * asks for them by Mcached.
	 */
	ig.mmio[Gttpat] &= ~0xFF;
	/* cacheability 1 none, 3 write-back; where, 2 the LLC; age 3 */
	ig.mmio[Mocs+0] = 2<<2 | 1;
	ig.mmio[Mocs+1] = 3<<4 | 2<<2 | 3;
	ig.mmio[L3mocs] = 1<<4<<16 | 1<<4;	/* the L3 is not the CPU's: neither */
	memmiprows = 4;
	return 0;
}

static void
tlbinval(void)
{
	int i;

	ig.mmio[Rtcr] = 1;
	for(i = 0; i < 1000 && (ig.mmio[Rtcr] & 1) != 0; i++)
		microdelay(1);
	if(ig.mmio[Rtcr] & 1)
		print("igfx: the TLB invalidation did not finish\n");
}

static void
setgtt(ulong i, uvlong pa)
{
	((uvlong*)ig.gtt)[i] = pa | 1;
}

static void
sethws(void)
{
	ig.mmio[Hwspga] = Hws;
	USED(ig.mmio[Hwspga]);
}

/*
 * As i915: the ring is stopped first, and the engine says when it is
 * ready. Resetting one in the middle of a batch can hang the machine,
 * so one that neither stops nor gets ready is left as it is.
 */
static int
reset(void)
{
	int i, j, r;
	u32int ask;

	ig.mmio[Mimode] = 1<<8<<16 | 1<<8;
	for(i = 0; i < 1000 && (ig.mmio[Mimode] & 1<<9) == 0; i++)
		microdelay(100);
	ask = ig.mmio[Resetctl] & 1<<2;
	if(ask != 0){	/* after a fatal error it is never ready, and clears the bit instead */
		ig.mmio[Resetctl] = ask<<16 | ask;
		for(i = 0; i < 700 && (ig.mmio[Resetctl] & ask) != 0; i++)
			microdelay(10);
		r = (ig.mmio[Resetctl] & ask) != 0;
	}else{
		ig.mmio[Resetctl] = 1<<0<<16 | 1<<0;
		for(i = 0; i < 700 && (ig.mmio[Resetctl] & 1<<1) == 0; i++)
			microdelay(10);
		r = (ig.mmio[Resetctl] & 1<<1) == 0;
	}
	if(r && (ig.mmio[Mimode] & 1<<9) == 0){
		print("igfx: the engine is not ready for a reset: mode %#ux resetctl %#ux\n",
			ig.mmio[Mimode], ig.mmio[Resetctl]);
		ig.mmio[Resetctl] = 1<<0<<16;
		return -1;
	}
	r = 0;
	for(j = 0; j < 2 && r == 0; j++){	/* the second waits for the first's end */
		ig.mmio[Gdrst] = 1<<1;
		for(i = 0; i < 500 && (ig.mmio[Gdrst] & 1<<1) != 0; i++)
			microdelay(1000);
		if(ig.mmio[Gdrst] & 1<<1)
			r = -1;
	}
	microdelay(50);
	ig.mmio[Resetctl] = 1<<0<<16;
	return r;
}

static void
submit(u32int *r)
{
	*r++ = 0x31<<23 | 1;		/* MI_BATCH_BUFFER_START, in the GTT */
	*r++ = Batch;
	*r++ = 0;
	/* flush the target and depth, then store the batch's number (igfx6.c) */
	*r++ = 0x7a000004;		/* PIPE_CONTROL */
	*r++ = Bggtt | 1<<20 | 1<<14 | 1<<12 | 1<<7 | 1<<5 | 1<<0;
	*r++ = Hws + Seqno*4;
	*r++ = 0;
	*r++ = ig.seq;
	*r++ = 0;
	*r = 0;				/* the tail is on 8 bytes */
}

/*
 * An instruction (Mesa's brw_inst.h, Gfx9 column) is Gen6's (igfx6.c)
 * but for the files and types, which made room for more types:
 *
 *	dw1	4:3 dst file, 8:5 dst type (1 D, 2 UW, 7 F), 10:9 src0
 *		file, 14:11 src0 type
 *	dw2	26:25 src1 file, 30:27 src1 type; the rest src0, as Gen6
 *
 * There are no message registers: Mrf on stand for them.
 */
static int
file(Op o)
{
	return o.file == Fmrf ? Fgrf : o.file;
}

static int
reg(Op o)
{
	return o.file == Fmrf ? Mrf+o.nr : o.nr;
}

static u32int*
inst(u32int *k, int op, int esize, int qtr, Op d, Op s0, Op s1)
{
	k[0] = op | qtr<<12 | esize<<21;
	k[1] = file(d)<<3 | d.type<<5 | file(s0)<<9 | s0.type<<11
		| d.sub<<16 | reg(d)<<21 | 1<<29;
	k[2] = s0.neg<<14 | s0.sub | reg(s0)<<5 | s0.region<<16 | file(s1)<<25 | s1.type<<27;
	k[3] = s1.neg<<14 | s1.sub | reg(s1)<<5 | s1.region<<16;
	return k+4;
}

/* send d m(m), or sendc, the descriptor desc; as Gen6's, the function's own bits below 19 */
static u32int*
send(u32int *k, int op, int esize, int sfid, int dreg, int dfile, int m, u32int desc)
{
	k[0] = op | esize<<21 | sfid<<24;
	k[1] = dfile<<3 | Tuw<<5 | Fgrf<<9 | Td<<11 | dreg<<21 | 1<<29;
	k[2] = (Mrf+m)<<5 | Rvec8<<16 | Fimm<<25 | Td<<27;
	k[3] = desc;
	return k+4;
}

/*
 * sample (message type 0, bits 16:12) with sampler s (11:8) from
 * binding table entry t (7:0), no header; SIMD16 (18:17 2, esize 4),
 * mlen 4, rlen 8: u and v in m2-m5, R G B A into g(d)-g(d+7); SIMD8
 * (1, 3) has half of the registers. With lod it is sample_l (2), and
 * the level comes before u and v.
 */
static u32int*
sample(u32int *k, int esize, int lod, int s, int t, int d)
{
	return send(k, Ofsend, esize, Sfsampler, d, Fgrf, 2, ((lod ? 3 : 2)<<25 | 4<<20)<<esize-3
		| esize-2<<17 | (lod ? 2 : 0)<<12 | s<<8 | t);
}

/*
 * Render target write (message type 12, bits 17:14) to entry 0, the
 * last (bit 12), of one source, SIMD16 (10:8 0) or SIMD8 (4), no reply,
 * end of thread; kil: of the pixels not in the flag f0.1.
 * The sendc keeps overlapping triangles in order.
 */
static u32int*
rtwrite(u32int *k, int esize, int mlen, int kil)
{
	k = send(k, Ofsendc, esize, Sfrender, 0, Farf, 2, 1<<31 | mlen<<25 | 0<<20 | 12<<14 | 1<<12
		| (esize == 3 ? 4 : 0)<<8);
	if(kil){
		k[-4] |= Pflag|Pinv;
		k[-3] |= 1<<0;
	}
	return k;
}

/* a word of the header m: v, or the thread's own with v's bits set */
static u32int*
headword(u32int *k, int m, int word, u32int or, u32int v)
{
	Op d, a, i;

	d = igop(Fmrf, m, 4*word, 0);
	a = grf(0, 4*word, Rscalar);
	i = imm;
	d.type = a.type = i.type = Tud;
	if(or)
		k = iginst(k, Ofor, 0, 0, d, a, i);
	else
		k = iginst(k, Ofmov, 0, 0, d, i, none);
	k[-1] = v;
	nomask(k);
	return k;
}

/*
 * The sampler's ld (message type 7) for two vertices (SIMD4x2, which
 * bit 22 of the header's third word asks for), from entry 0 of the
 * vertex shader's table: m1 the header, m2 which, as integers. Past
 * the surface it reads 0.
 */
static u32int*
pull(u32int *k, int d, int a)
{
	k = headword(threadhead(k, 1), 1, 2, 0, 1<<22);
	k = argno(k, 2, a);
	return send(k, Ofsend, 3, Sfsampler, d, Fgrf, 1, 2<<25 | 1<<20 | 1<<19 | 7<<12);
}

/*
 * URB write (opcode 0), the two vertices' interleaved (bit 15): m0 the
 * header, with all eight channels on in its sixth word, up to m(n).
 */
static u32int*
vwrite(u32int *k, int n)
{
	k = headword(threadhead(k, 0), 0, 5, 1, 0xFF00);
	return send(k, Ofsend, 3, Sfurb, 0, Farf, 0, 1<<31 | n<<25 | 1<<19 | 1<<15);
}

/* RENDER_SURFACE_STATE: a linear surface, lod levels past the first */
static void
surface(u32int *s, int fmt, ulong ga, int w, int h, int pitch, int lod)
{
	s[0] = 1<<29 | fmt<<18		/* SURFTYPE_2D */
		| 1<<16 | 1<<14;	/* a level on multiples of 4 rows and columns */
	s[1] = (ga < Gbase ? Muncached : Mcached)<<24;
	s[2] = (h-1)<<16 | (w-1);
	s[3] = pitch-1;
	s[5] = 15<<8 | lod;		/* no mip tail */
	s[7] = 4<<25 | 5<<22 | 6<<19 | 7<<16;	/* R G B A as they are */
	s[8] = ga;
}

/* SAMPLER_STATE, lod levels past the first: wrap, or §5.3's 0 outside, or the edge */
static void
sampler(u32int *s, int how, int wrapu, int wrapv, int lod)
{
	int smooth;

	smooth = (how & Gsmooth) != 0;
	s[0] = 2<<27			/* the LOD clamped first */
		| (lod != 0)<<20	/* mip filter: 1 the nearest level, 0 none */
		| smooth<<17		/* mag filter: 1 linear, 0 nearest */
		| smooth<<14;		/* min filter */
	s[1] = lod<<16;			/* max LOD, U4.8 */
	s[2] = Sborder;			/* border colour pointer */
	/* TCX, TCY: 0 wrap, 2 clamp to the edge, 4 to the border */
	s[3] = (how & Gclampu ? 2 : wrapu ? 0 : 4)<<6
		| (how & Gclampv ? 2 : wrapv ? 0 : 4)<<3;
	if(smooth)
		s[3] |= 0x3F<<13;	/* address rounding, as Mesa for linear */
}

/* the state of a call, and its kernel */
static void
setstate(Call *c)
{
	Csrc *t;
	u32int *s;
	int i, sf, df;

	memset(gpage(State), 0, Skern);
	s = gpage(State + Ssurf);
	if(c->zonly)
		s[0] = 7<<29 | B8G8R8A8<<18 | 1<<16 | 1<<14;	/* SURFTYPE_NULL */
	else{
		surface(s, c->rtfmt, c->rtga, c->rtw, c->rth, c->rtpitch, 0);
		if(c->rttiled)
			s[0] |= 3<<12;		/* Y major */
	}
	s = gpage(State + Sbind);
	s[0] = Ssurf;			/* entry 0: the target */
	for(i = 0; i < c->ns; i++){	/* the others: the sources */
		t = &c->s[i];
		s[1+i] = Ssrc + i*Srcsz;
		surface(gpage(State + Ssrc + i*Srcsz), t->fmt, t->ga, t->w, t->h, t->pitch, t->lod);
		if(t->tiled)
			*(u32int*)gpage(State + Ssrc + i*Srcsz) |= 3<<12;	/* Y major */
		sampler(gpage(State + Ssamp + i*0x10), t->how, t->wrapu, t->wrapv, t->lod);
	}
	s = gpage(State + Sccvp);
	s[0] = fu(-1e35);		/* min depth */
	s[1] = fu(1e35);		/* max depth */
	s = gpage(State + Sblend);	/* BLEND_STATE: the common word, then target 0 */
	if(blendfactors(c, &sf, &df)){
		s[1] = 1<<31			/* colour blend enable */
			| sf<<26 | df<<21	/* colour, premultiplied */
			| sf<<13 | df<<8;	/* alpha */
		if(c->rtfmt == B8G8R8A8)
			s[2] = 1<<1 | 1<<0;	/* clamp to unorm before and after: saturate */
	}
	if(c->op == D)
		s[1] |= 0xF;			/* write disable: alpha, red, green, blue */
	if(c->vert != nil){
		vertstate(c);
		s = gpage(State + Svp);		/* SF_CLIP_VIEWPORT: the guard band, and the screen */
		s[8] = s[10] = fu(-1);
		s[9] = s[11] = fu(1);
		s[13] = fu(c->rtw-1);
		s[15] = fu(c->rth-1);
		if(c->vert->rel){
			i = c->narg/4 - 1;
			s = gpage(Vbuf + Vsurf);	/* SURFTYPE_BUFFER, R32G32B32A32_FLOAT */
			memset(s, 0, Srcsz);
			s[0] = 4<<29 | 1<<16 | 1<<14;
			s[1] = Mcached<<24;
			s[2] = (i>>7 & 0x3FFF)<<16 | i & 0x7F;
			s[3] = (i>>21)<<21 | 15;
			s[7] = 4<<25 | 5<<22 | 6<<19 | 7<<16;
			s[8] = Vbuf + Vargs;
			*(u32int*)gpage(State + Svbind) = Vbuf + Vsurf - State;
		}
	}
	if(c->kern != nil)
		memmove(gpage(State + Spush), c->push, sizeof c->push);
	else if(c->yuv)
		mkyuvkernel(gpage(State + Skern), c->mat);
	else
		mkkernel(gpage(State + Skern), c);
}

/* n dwords of zeros, a packet whose stage is off */
static int
off(u32int *b, u32int cmd, int n)
{
	int i;

	b[0] = cmd | n-2;
	for(i = 1; i < n; i++)
		b[i] = 0;
	return n;
}

static int
pipecontrol(u32int *b, u32int flags, ulong ga)
{
	b[0] = 0x7a000004;
	b[1] = flags;
	b[2] = ga;
	b[3] = b[4] = b[5] = 0;
	return 6;
}

/*
 * Registers, masked bits but for the first: how the L3's 96 ways are
 * shared, 48 for the URB (384K), 48 for the rest; and what i915 sets
 * for every context, as the hardware's errata want it.
 */
static u32int regs[][2] = {
	{ 0x7034, 48<<25 | 48<<1 },
	{ 0x7014, 1<<13<<16 | 1<<13 },
	{ 0x7004, (1<<6|1<<1)<<16 | 1<<6|1<<1 },
	{ 0x7300, (1<<15|1<<5|1<<4)<<16 | 1<<15|1<<5|1<<4 },
	{ 0xe180, 1<<13<<16 | 1<<13 },
	{ 0xe184, 1<<1<<16 | 1<<1 },
	{ 0xe188, 1<<3<<16 },
	{ 0xe194, (1<<8|1<<4)<<16 | 1<<8|1<<4 },
	{ 0xe4f0, (1<<15|1<<8)<<16 | 1<<15|1<<8 },
};

/* one side's test and what comes of it, each at its bit */
static u32int
side(Stencilside *t, int fail, int zfail, int pass, int func)
{
	return t->fail<<fail | t->zfail<<zfail | t->pass<<pass
		| "\1\2\3\4\5\6\7\0"[t->func]<<func;
}

/* the batch drawing the n vertices at Vbuf; returns its length */
static int
mkbatch(Call *c, int n)
{
	static u32int cmds[] = { 0x7815, 0x7816, 0x7817, 0x7819, 0x781a };	/* 3DSTATE_CONSTANT_VS, GS, PS, HS, DS */
	Kern *kn;
	Vkern *v;
	u32int *b, w;
	int i, j, attrs, setup, blend, sf, df;
	Stencil *st;

	sf = df = 0;
	blend = blendfactors(c, &sf, &df);
	v = c->vert;
	kn = c->kern;
	if(kn != nil){
		attrs = (c->m.nf-4)/4;
		setup = kn->setup;
	}else{
		attrs = c->m.tex ? 2 : 1;	/* c, and u v */
		setup = (c->m.tex && c->gouraud ? 10 : 6) + 2*c->zdiscard;	/* past source depth */
	}
	b = gpage(Batch);
	i = 0;
	i += pipecontrol(b+i, 1<<20 | 1<<12 | 1<<5 | 1<<1 | 1<<0, 0);
	/* post-sync: write the timestamp, the batch's start */
	i += pipecontrol(b+i, Bggtt | 1<<20 | 3<<14, Hws + Tstamp + 16*ig.slot);
	/*
	 * The CPU wrote the images: drop what the GPU holds of them, and
	 * its translations. An empty one goes before, an erratum's.
	 */
	i += pipecontrol(b+i, 0, 0);
	i += pipecontrol(b+i, Bggtt | 1<<20 | 1<<18 | 1<<14 | 1<<11 | 1<<10
		| 1<<4 | 1<<3 | 1<<2, Hws + Scratch*4);
	b[i++] = 0x22<<23 | 2*nelem(regs)-1;	/* MI_LOAD_REGISTER_IMM */
	for(j = 0; j < nelem(regs); j++){
		b[i++] = regs[j][0];
		b[i++] = regs[j][1];
	}
	b[i++] = 0x69040000 | 3<<8;	/* PIPELINE_SELECT 3D */
	b[i++] = 0x61010011;		/* STATE_BASE_ADDRESS, all at State */
	b[i++] = State | Mcached<<4 | 1;	/* general */
	b[i++] = 0;
	b[i++] = Mcached<<16;		/* stateless access */
	for(j = 0; j < 4; j++){		/* surface, dynamic, indirect, instruction */
		b[i++] = State | Mcached<<4 | 1;
		b[i++] = 0;
	}
	for(j = 0; j < 4; j++)		/* the sizes of all but surface */
		b[i++] = 0xfffff001;
	b[i++] = State | Mcached<<4 | 1;	/* bindless */
	b[i++] = 0;
	b[i++] = 0;
	i += off(b+i, 0x61020000, 3);	/* STATE_SIP */
	b[i++] = 0x680b0000;		/* 3DSTATE_VF_STATISTICS */

	/* fixed state no call changes */
	i += off(b+i, 0x790a0000, 3);	/* 3DSTATE_AA_LINE_PARAMETERS */
	i += off(b+i, 0x784c0000, 2);	/* 3DSTATE_WM_CHROMAKEY */
	i += off(b+i, 0x780d0000, 2);	/* 3DSTATE_MULTISAMPLE: one sample, centre */
	b[i++] = 0x78180000;		/* 3DSTATE_SAMPLE_MASK */
	b[i++] = 1;
	j = i;
	i += off(b+i, 0x791c0000, 9);	/* 3DSTATE_SAMPLE_PATTERN */
	b[j+8] = 8<<20 | 8<<16;		/* the one sample, in the middle */
	/* push constants: none, but the pixel shader has their 32K, or half and the vertex shader half */
	for(j = 0; j < 4; j++)
		i += off(b+i, 0x79120000 + (j<<16), 2);	/* 3DSTATE_PUSH_CONSTANT_ALLOC_VS HS DS GS */
	b[i++] = 0x79160000;
	b[i++] = 32;
	if(v != nil){
		b[i-9] = 16;
		b[i-1] = 16<<16 | 16;
	}
	b[i++] = 0x78300000;		/* 3DSTATE_URB_VS: from 32K, 1024 entries, in 64 bytes */
	b[i++] = 4<<25 | (2+attrs-1)/4<<16 | 1024;
	if(v != nil && v->nfield > 2+attrs)
		b[i-1] = 4<<25 | (v->nfield-1)/4<<16 | 1024;
	for(j = 1; j < 4; j++){		/* HS, DS, GS: none, after it */
		b[i++] = 0x78300000 + (j<<16);
		b[i++] = 12<<25;
	}
	/*
	 * An erratum before stepping J0: constants may hang the engine
	 * unless those of a stage without any are put into effect twice,
	 * as its binding table does.
	 */
	for(j = 0; j < 5; j++)
		i += off(b+i, cmds[j]<<16, 11);
	for(j = 0; j < 5; j++)
		i += off(b+i, 0x78260000 + (j<<16), 2);
	i += off(b+i, 0x78150000, 11);	/* 3DSTATE_CONSTANT_VS, GS, PS, HS, DS */
	if(v != nil){
		b[i-11] |= Mcached<<8;	/* as the PS's below */
		b[i-9] = (v->nuni+1)/2<<16;
		b[i-2] = Vbuf + Vpush;
	}
	i += off(b+i, 0x78160000, 11);
	i += off(b+i, 0x78170000, 11);
	if(kn != nil && kn->s->nuni > 0){
		/* buffer 3: the PRM wants the last in use if any is; its length in registers */
		b[i-11] |= Mcached<<8;
		b[i-9] = (kn->s->nuni+7)/8<<16;
		b[i-2] = State + Spush;
	}
	i += off(b+i, 0x78190000, 11);
	i += off(b+i, 0x781a0000, 11);
	i += off(b+i, 0x78100000, 9);	/* 3DSTATE_VS: off, as the rest to the clipper */
	if(v != nil){
		b[i-8] = Vbuf - State;
		b[i-6] = v->rel<<18;	/* binding table entries */
		b[i-3] = 1<<20		/* constants and fields from g1 */
			| (v->nfield+1)/2<<11;	/* two fields in each */
		b[i-2] = (ig.maxverts-1)<<23 | 1<<10 | 1<<0;	/* two vertices a thread */
		b[i-1] = 1<<21 | (attrs+1)/2<<16;	/* what the clipper reads */
	}
	i += off(b+i, 0x781b0000, 9);	/* HS */
	i += off(b+i, 0x781c0000, 4);	/* TE */
	i += off(b+i, 0x781d0000, 11);	/* DS */
	i += off(b+i, 0x78110000, 10);	/* GS */
	i += off(b+i, 0x781e0000, 5);	/* STREAMOUT */
	b[i++] = 0x78120002;		/* 3DSTATE_CLIP */
	b[i++] = 0;
	b[i++] = 0<<31			/* clipping off, as blorp: tri() clips */
		| 4<<13			/* CLIPMODE_ACCEPT_ALL */
		| 1<<9			/* perspective divide off: w is q */
		| 1<<8;			/* non-perspective barycentrics, for c */
	if(v != nil)
		b[i-1] = 1<<31 | 1<<30	/* clipping, z from 0 */
			| 1<<28 | 1<<26	/* at x, y and the guard band, the same */
			| 1<<8;
	b[i++] = 0;

	/* depth: a stall and flush around a change of buffer */
	i += pipecontrol(b+i, 1<<13, 0);
	i += pipecontrol(b+i, 1<<0, 0);
	i += pipecontrol(b+i, 1<<13, 0);
	b[i++] = 0x78050006;		/* 3DSTATE_DEPTH_BUFFER */
	if(c->z != nil){
		b[i++] = 1<<29			/* SURFTYPE_2D, Y-tiled: there is no other */
			| ((c->mode & Zwrite) != 0)<<28
			| (c->stencil != nil)<<27
			| (c->z->bpp == 2 ? D16 : D24X8)<<18
			| (c->z->pitch-1);
		b[i++] = c->zga;
		b[i++] = 0;
		b[i++] = (c->rth-1)<<18 | (c->rtw-1)<<4;
		b[i++] = Mcached;
		b[i++] = 0; b[i++] = 0;
	}else{
		b[i++] = 7<<29 | 1<<18;		/* SURFTYPE_NULL */
		b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}
	i += off(b+i, 0x78070000, 5);	/* 3DSTATE_HIER_DEPTH_BUFFER */
	i += off(b+i, 0x78060000, 5);	/* 3DSTATE_STENCIL_BUFFER */
	st = c->stencil;
	if(st != nil){
		b[i-4] = 1<<31 | Mcached<<22 | (c->z->spitch-1);
		b[i-3] = c->zga + (c->z->s - c->z->t);
	}
	i += off(b+i, 0x78040000, 3);	/* 3DSTATE_CLEAR_PARAMS */
	b[i++] = 0x784e0002;		/* 3DSTATE_WM_DEPTH_STENCIL */
	w = 0;
	if(c->z != nil)
		/* Zless 1, Zequal 2, Zgreater 4 to the compare functions */
		w = "\1\2\3\4\5\6\7\0"[c->mode & Zfuncmask]<<5
			| 1<<1 | ((c->mode & Zwrite) != 0);
	b[i++] = w;
	b[i++] = 0; b[i++] = 0;
	if(st != nil){
		b[i-3] |= side(&st->front, 29, 26, 23, 8)
			| side(&st->back, 17, 14, 11, 20)
			| 1<<4 | 1<<3 | 1<<2;	/* the back has its own; test, and write */
		b[i-2] = (st->rmask<<8 | st->wmask)*0x10001;
		b[i-1] = st->ref<<8 | st->ref;
	}

	b[i++] = 0x79000002;		/* 3DSTATE_DRAWING_RECTANGLE, inclusive */
	b[i++] = c->dr.min.y<<16 | c->dr.min.x;
	b[i++] = (c->dr.max.y-1)<<16 | (c->dr.max.x-1);
	b[i++] = 0;
	b[i++] = 0x78210000;		/* 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP */
	b[i++] = Svp;
	b[i++] = 0x78230000;		/* 3DSTATE_VIEWPORT_STATE_POINTERS_CC */
	b[i++] = Sccvp;
	b[i++] = 0x78240000;		/* 3DSTATE_BLEND_STATE_POINTERS */
	b[i++] = Sblend | 1;
	b[i++] = 0x780e0000;		/* 3DSTATE_CC_STATE_POINTERS */
	b[i++] = Scc | 1;
	b[i++] = 0x78130002;		/* 3DSTATE_SF: no viewport transform, but of a program's */
	b[i++] = (v != nil)<<1;
	b[i++] = 0;
	b[i++] = 1<<12;			/* 4 subpixel bits; provoking vertex 0 */
	b[i++] = 0x78500003;		/* 3DSTATE_RASTER */
	b[i++] = ((c->mode & Gcw) == 0)<<21;	/* the front counterclockwise */
	if(v != nil)
		b[i-1] |= cullmode(c)<<16
			| 1<<26 | 1<<0;		/* clipped at the far and the near plane */
	else
		b[i-1] |= 1<<16;	/* cull none: culled before (Noback, Nofront) */
	b[i++] = 0; b[i++] = 0; b[i++] = 0;	/* depth offset */
	i += off(b+i, 0x78520000, 5);	/* 3DSTATE_WM_HZ_OP, after the two it depends on */
	b[i++] = 0x781f0004;		/* 3DSTATE_SBE */
	b[i++] = 1<<29 | 1<<28		/* what is read of an entry is said here: */
		| attrs<<22
		| (attrs+1)/2<<11	/* length, two attributes in each */
		| 1<<5;			/* offset 1: past the header and position */
	b[i++] = 0;			/* point sprite */
	b[i++] = kn != nil || c->gouraud ? 0 : 1;	/* constant interpolation of c when flat */
	b[i++] = ~0; b[i++] = ~0;	/* all four channels of each */
	b[i++] = 0x78140000;		/* 3DSTATE_WM */
	b[i++] = (kn != nil || c->m.tex || !c->gouraud)<<11	/* perspective pixel barycentrics */
		| c->gouraud<<14;		/* non-perspective, for c */
	b[i++] = 0x7820000a;		/* 3DSTATE_PS */
	b[i++] = kn != nil ? c->kga - State : Skern;
	b[i++] = 0;
	b[i++] = 1<<30			/* pixels beside the triangle run too, for LOD */
		| (c->ns+3)/4<<27	/* samplers, in fours */
		| (1 + c->ns)<<18;	/* binding table entries */
	b[i++] = 0; b[i++] = 0;		/* no scratch */
	b[i++] = (ig.maxthreads-1)<<23
		| (kn != nil && kn->s->nuni > 0)<<11	/* takes constants */
		| (kn != nil && !kn->wide ? 1<<0 : 1<<1);	/* SIMD8, SIMD16 */
	b[i++] = setup<<16;		/* constants and setup data from */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x784f0000;		/* 3DSTATE_PS_EXTRA */
	b[i++] = !c->zonly<<31		/* the shader is there; depth alone needs none */
		| (kn != nil && kn->kil)<<28
		| c->zdiscard<<26	/* it computes depth */
		| c->zdiscard<<24	/* from the source depth */
		| 1<<8;			/* and has attributes */
	b[i++] = 0x784d0000;		/* 3DSTATE_PS_BLEND: BLEND_STATE's once more */
	b[i++] = (c->op != D)<<30
		| (blend ? 1<<29 | sf<<24 | df<<19 | sf<<14 | df<<9 : 0);
	b[i++] = 0x782f0000;		/* 3DSTATE_SAMPLER_STATE_POINTERS_PS */
	b[i++] = c->ns > 0 ? Ssamp : 0;
	/* 3DSTATE_BINDING_TABLE_POINTERS, after the constants, which they put into effect */
	for(j = 0; j < 4; j++)
		i += off(b+i, 0x78260000 + (j<<16), 2);	/* VS, HS, DS, GS */
	if(v != nil && v->rel)
		b[i-7] = Svbind;
	b[i++] = 0x782a0000;		/* PS */
	b[i++] = Sbind;

	i += off(b+i, 0x780c0000, 2);	/* 3DSTATE_VF */
	i += off(b+i, 0x784a0000, 2);	/* 3DSTATE_VF_SGVS */
	b[i++] = 0x784b0000;		/* 3DSTATE_VF_TOPOLOGY */
	b[i++] = 4;			/* TRILIST */
	if(kn == nil)
		attrs = 2;		/* a vertex has both */
	for(j = 0; j < (v != nil ? v->nfield : 2+attrs); j++){
		b[i++] = 0x78490001;	/* 3DSTATE_VF_INSTANCING: none */
		b[i++] = j;
		b[i++] = 0;
	}
	if(v != nil){
		b[i++] = 0x78090000 | 2*v->nfield-1;
		memmove(b+i, v->elem, 2*v->nfield*sizeof(u32int));
		i += 2*v->nfield;
	}else{
		b[i++] = 0x78090000 | 2*(2+attrs)-1;	/* 3DSTATE_VERTEX_ELEMENTS */
		b[i++] = 1<<25 | 0x000<<16 | 0;	/* VUE header: zeros */
		b[i++] = 2<<28 | 2<<24 | 2<<20 | 2<<16;
		for(j = 0; j < 1+attrs; j++){	/* x y z w, the attributes: R32G32B32A32_FLOAT */
			b[i++] = 1<<25 | 0x000<<16 | 16*j;
			b[i++] = 1<<28 | 1<<24 | 1<<20 | 1<<16;
		}
	}
	b[i++] = 0x78080003;		/* 3DSTATE_VERTEX_BUFFERS */
	b[i++] = 0<<26 | Mcached<<16 | 1<<14 | (v != nil ? c->vsize : c->m.nf*4);
	b[i++] = v != nil ? c->vga : Vbuf;
	b[i++] = 0;
	b[i++] = v != nil ? c->nv*c->vsize : n*c->m.nf*4;
	if(v != nil && c->iga != 0){
		b[i++] = 0x780a0003;	/* 3DSTATE_INDEX_BUFFER: of 16 bits */
		b[i++] = 1<<8 | Mcached;
		b[i++] = c->iga;
		b[i++] = 0;
		b[i++] = c->ibytes;
	}
	b[i++] = 0x7b000005;		/* 3DPRIMITIVE: sequential */
	b[i++] = 4;
	b[i++] = n;
	b[i++] = 0;
	b[i++] = 1;
	b[i++] = 0;
	b[i++] = 0;
	if(v != nil){
		b[i-4] = c->first;
		if(c->iga != 0){
			b[i-6] |= 1<<8;		/* by the indices */
			b[i-1] = c->base;
		}else
			b[i-4] += c->base;
	}
	i += pipecontrol(b+i, 1<<20 | 1<<1, 0);
	/* post-sync, before the flush: the end */
	i += pipecontrol(b+i, Bggtt | 1<<20 | 3<<14, Hws + Tstamp + 16*ig.slot + 8);
	b[i++] = 0x05000000;		/* MI_BATCH_BUFFER_END; submit's flush follows */
	b[i++] = 0;
	return i;
}

Igen igfx9 = {
	.gen	= 9,
	.mhz10	= 120,
	.nring	= 10,
	.wake	= wake,
	.setgtt	= setgtt,
	.sethws	= sethws,
	.tlbinval	= tlbinval,
	.reset	= reset,
	.submit	= submit,
	.inst	= inst,
	.sample	= sample,
	.rtwrite	= rtwrite,
	.pull	= pull,
	.vwrite	= vwrite,
	.setstate	= setstate,
	.mkbatch	= mkbatch,
};
