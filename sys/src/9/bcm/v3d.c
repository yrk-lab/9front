/*
 * Triangles ('T') on the VideoCore IV 3D engine (V3D 2.1) of the
 * Raspberry Pi 2 and 3: vertices in screen space through an NV
 * shader record (no vertex shader), fragment shaders written here
 * as QPU code.
 *
 * The GPU reads and writes memdraw's own pixels: a call's frame is
 * the rows of the destination, loaded into the tile buffer and
 * stored back raster, with no copy. Depth is the exception: V3D
 * keeps depth in memory only tiled, so the GPU keeps an LT copy of
 * a depth buffer, and memsync brings memdraw's copy up to date when
 * memdraw touches it. A call is started and not waited for;
 * memsyncall has memdraw wait before it touches any image.
 *
 * Coverage is V3D's (the protocol's 1/16 pixel grid; ties not
 * top-left), c is within 1, and z is computed in the fragment
 * shader from the triangle's plane: V3D's own interpolation of z is
 * too coarse (draw3d arith/pi3 §10).
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/error.h"
#include <pool.h>

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include "v3d.h"
#include "../../libmemdraw/prog.h"
#include "../port/video.h"

extern int (*gputri)(Memtriparam*, Rectangle, Point);
extern int gpuleft(char*);
extern int (*gpudraw)(Memdrawparam*);	/* screen.c */
extern void (*gpuflush)(void);		/* devdraw.c */
extern int (*gpuyuv)(Memyuvparam*, Rectangle);
extern ulong gpuyuvs;
extern char* (*gpustat)(char*, char*);	/* devbootcons.c */
extern int (*gpuctl)(char*, char*);

enum {
	V3dregoff	= 0xC00000,	/* V3D registers, from soc.virtio */

	/*
	 * Calls go in slots, Nslot in turn, so that the CPU fills one
	 * while the GPU draws from the other. A slot's parts, by offset:
	 */
	Nslot		= 2,
	Sbcl		= 0,		/* the binning list */
	Bclsize		= 64*KiB,
	Srcl		= 64*KiB,	/* the rendering list */
	Rclsize		= 128*KiB,
	Sshader		= 192*KiB,	/* the fragment shader */
	Sunif		= 208*KiB,	/* its uniforms */
	Snv		= 212*KiB,	/* the NV shader record */
	Stsda		= 256*KiB,	/* tile state data, 48 bytes a tile */
	Salloc		= 512*KiB,	/* tile lists */
	Allocsize	= 2560*KiB,
	Sover		= 3*MiB,	/* the binner's overflow pool */
	Oversize	= 1*MiB,
	Sverts		= 4*MiB,	/* vertices */
	Vertsize	= 4*MiB,
	Slotsize	= 8*MiB,

	/*
	 * Vertices are 12.4 fixed point, ±2048 pixels. Frames are kept
	 * to Maxframe a side, and triangles reaching more than Margin
	 * past the drawing rectangle are clipped to it.
	 */
	Maxframe	= 1984,
	Margin		= 32,
	Maxsnap		= 500,	/* most a clipped vertex moves on its edge */
	Maxclip		= 9,	/* a triangle clipped by four lines */

	Maxtex		= 2,	/* textures of a call */
	Texvary		= 4,	/* varyings of each: u, v, q if perspective, the level if mipmapped */
	Maxsrc		= 16,	/* of a program */
	Maxhwvary	= 32,	/* varyings the engine takes */
	Ncol		= Maxhwvary,	/* of a vertex: r g b a, then each texture's u v q s; or a program's */
	Maxvary		= Ncol + 5,	/* and the depth plane */
	Maxvbytes	= 12 + 4*Maxvary,
	Maxshader	= 2048,	/* instructions: Sshader's 16K */
	Maxunif		= 1024,	/* Sunif's 4K */
	Texoff		= 16,	/* added to u, v that do not wrap, so they stay positive */

	Far		= 1<<24,	/* where a program's u, v end */

	Mindraw		= 64*64,	/* pixels: smaller 'd's stay on the CPU */

	Hung		= -2,	/* v3d.init: to be reset before the next call */
	Maxreset	= 3,	/* resets close together, then off */
	Resetgap	= 60,	/* seconds after which a reset is forgotten */
};

/* the GPU's copy of a depth buffer, Memdata.hw */
typedef struct Zcopy Zcopy;
struct Zcopy
{
	u32int	*t;	/* LT, z in the top 24 bits */
	ulong	size;
	int	fw, fh;	/* the frame it is laid out for */
	int	stride;	/* micro-tiles in a row of them */
	Point	o;	/* the frame's origin, in the buffer's coordinates */
	int	bits;	/* 16 or 24 */
	u32int	x;	/* what is nothing below them, 0xFF; or 0: a stencil */
	Rectangle	r;	/* the Memimage's */
	int	zero, width;
	int	state;
};

enum {
	Zcpu,	/* memdraw's copy is newer */
	Zgpu,	/* the GPU's copy is newer */
	Zsame,
};

static struct {
	int	init;		/* 1 ready, -1 off, or Hung */
	int	resets;		/* each within Resetgap of the last */
	uvlong	lastreset;	/* when the last was, µs */
	u32int	*reg;
	uchar	*mem;		/* Nslot slots */
	int	slot;		/* the slot the next call goes in */
	int	busy;		/* a call is in flight */
	ulong	seq;		/* its number, or the last one's */
	uvlong	t0;		/* when it started, µs */
	Lock	busylock;
	uvlong	t0ns;		/* when it started, for gpubusy */
	int	counted;	/* its time is in busyns */
	uvlong	busyns;		/* the engine's time drawing, vgactl's gpubusy */
	uchar	*rows;		/* the rows it draws on, for the caches */
	ulong	nrows;
	int	hwaccel;
	int	hwdraw;		/* 'd' and 'V' too, vgactl's hwdraw */
	ulong	ndrawn, nrefused;	/* calls */
	ulong	ndraws;		/* of them, 'd's */
	int	longest;	/* shader, in instructions */
	/* the call in flight, for gpuidle's message */
	struct {
		int	w, h;		/* its frame */
		Rectangle	dr;
		int	nv, nvary, nshader, ntex, z;
	} last;
	char	*nogo;	/* the last refusal */
} v3d = {
	.hwaccel = 1,
	.hwdraw = 1,
};

#define	R(o)	(v3d.reg[(o)/4])

/*
 * 'd's through a mask, queued (dqadd) and sent to the GPU as one
 * call (dqflush) before anything reads or draws on their images:
 * glyphs are too small for a call each. Every entry has the same
 * dst, colour and mask; op is SoverD. The images are copies: the
 * caller may change an image's clipr or free it (not its data,
 * v3dfreed) while the draws wait. The r's are clipped already, so
 * the copies' clipr is all of r.
 */
enum {
	Maxq	= 2048,		/* draws a call */
};

typedef struct Dqent Dqent;
struct Dqent
{
	Rectangle	r;	/* in dst */
	Point	sp;
	Point	mp;	/* r.min's point in mask */
};

static struct {
	Memimage	dst, src, mask;
	u32int	w;		/* the colour, a pixel word */
	Rectangle	bbox;	/* of the r's */
	int	n;
	int	replay;	/* memdraw draws them: v3ddraw stays out */
	Dqent	e[Maxq];
} dq;

static void	dqflush(void);
static int	dqadd(Memdrawparam*);

static u32int
bus(void *p)
{
	return soc.busdram | PADDR(p);
}

/* in kernel RAM, where the GPU reaches it */
static int
inram(void *p, ulong n)
{
	uintptr a;

	a = (uintptr)p;
	return a >= KZERO && a - KZERO + n <= soc.dramsize;
}

static uchar*
put8(uchar *p, int x)
{
	*p++ = x;
	return p;
}

static uchar*
put16(uchar *p, int x)
{
	*p++ = x;
	*p++ = x>>8;
	return p;
}

static uchar*
put32(uchar *p, u32int x)
{
	*p++ = x;
	*p++ = x>>8;
	*p++ = x>>16;
	*p++ = x>>24;
	return p;
}

/* p is word aligned */
static uchar*
putf(uchar *p, float f)
{
	*(float*)p = f;
	return p+4;
}

/*
 * The call in flight has ended: its time goes into gpubusy, once,
 * seen by gpuidle or by the clock, at most a tick late. V3D's
 * render-done interrupt would see it at once, but with it on the
 * firmware's mailbox hangs after a while, and the board resets.
 */
static void
counted(void)
{
	ilock(&v3d.busylock);
	if(!v3d.counted){
		v3d.counted = 1;
		v3d.busyns += fastticks2ns(fastticks(nil)) - v3d.t0ns;
	}
	iunlock(&v3d.busylock);
}

static void
v3dtick(void)
{
	if(v3d.busy && !v3d.counted && (R(RFC) & 0xFF) != 0)
		counted();
}

/*
 * Wait for the call in flight: 0, or -1 if the GPU hung: then
 * memdraw draws until v3don has reset it.
 */
static int
gpuidle(void)
{
	u32int ct0, ct1, ca0, ca1, bfc, rfc, err, dbg[5];
	int i;

	if(!v3d.busy)
		return 0;
	/*
	 * The clock is read directly, not m->ticks: this may run with
	 * interrupts off (the cursor, a print) and on any processor.
	 */
	for(i = 0; (R(RFC) & 0xFF) == 0; i++){
		if((i & 1023) != 1023)
			continue;
		if(fastticks2us(fastticks(nil)) - v3d.t0 > 2000000)
			break;
		if(up != nil && islo())
			sched();
	}
	v3d.busy = 0;
	counted();
	memsyncall = dq.n != 0;	/* queued draws are memdraw's business too */
	/* the GPU wrote the rows behind the caches' back */
	cachedwbinvse(v3d.rows, v3d.nrows);
	if((R(RFC) & 0xFF) != 0)
		return 0;
	/* off before the print, which may draw on the screen */
	ct0 = R(CT0CS);
	ct1 = R(CT1CS);
	ca0 = R(CT0CA);
	ca1 = R(CT1CA);
	bfc = R(BFC);
	rfc = R(RFC);
	err = R(ERRSTAT);
	for(i = 0; i < nelem(dbg); i++)
		dbg[i] = R(DBGE + 4*i);
	R(CT0CS) = CTRSTA;
	R(CT1CS) = CTRSTA;
	v3d.init = Hung;
	print("v3d: the 3D engine hung: CT0CS %#ux CT1CS %#ux"
		" CT0CA %#ux CT1CA %#ux BFC %ud RFC %ud ERRSTAT %#ux"
		" debug %#ux %#ux %#ux %#ux %#ux\n",
		ct0, ct1, ca0, ca1, bfc, rfc, err,
		dbg[0], dbg[1], dbg[2], dbg[3], dbg[4]);
	print("v3d: in call %lud: frame %dx%d, drawn %d,%d %d,%d, %d vertices"
		" of %d varyings, %d textures, z %d, shader %d\n", v3d.seq,
		v3d.last.w, v3d.last.h, v3d.last.dr.min.x, v3d.last.dr.min.y,
		v3d.last.dr.max.x, v3d.last.dr.max.y, v3d.last.nv,
		v3d.last.nvary, v3d.last.ntex, v3d.last.z, v3d.last.nshader);
	return -1;
}

/*
 * QPU code. The fragment shader reads its colour from the uniform
 * stream (flat) or from four varyings (Gouraud), and its depth from
 * the triangle's plane, five varyings equal at the three vertices.
 */
typedef struct Qinst Qinst;
struct Qinst {
	u32int	lo;
	u32int	hi;
};

static Qinst
qnop(int sig)
{
	Qinst q;

	q.hi = sig<<28 | Wnop<<6 | Wnop;
	q.lo = Rnop<<18 | Rnop<<12;
	return q;
}

/*
 * One ALU operation, add or mul, d = a op b. Operands: r0-r5 as
 * 0-5, Fa+n file A's n, Fb+n file B's, Imm+k small immediate k;
 * an instruction reads one of each file at most. d: Fa+n, Fb+n, or
 * a write address as such (r0-r3 32-35, specials). A register file
 * write is read two instructions later at the earliest.
 */
enum {
	Fa	= 0x100,
	Fb	= 0x200,
	Imm	= 0x300,
	Unif	= Fa+Runif,
	Vary	= Fa+Rvary,
};

static int
qsrc(int x, int *ra, int *rb, int *sig)
{
	int n;

	if(x < 6)
		return x;
	n = x & 0xFF;
	if((x & 0x300) == Fa){
		if(*ra != Rnop && *ra != n)
			panic("v3d: two reads of file A");
		*ra = n;
		return Muxa;
	}
	if((x & 0x300) == Imm)
		*sig = Sigsmallimm;
	if(*rb != Rnop && *rb != n)
		panic("v3d: two reads of file B");
	*rb = n;
	return Muxb;
}

static Qinst
qop(int mul, int op, int d, int a, int b)
{
	Qinst q;
	int ra, rb, sig, ma, mb, w, ws;

	ra = rb = Rnop;
	sig = Signone;
	ma = qsrc(a, &ra, &rb, &sig);
	mb = qsrc(b, &ra, &rb, &sig);
	ws = 0;
	w = d & 0xFF;
	if((d & 0x300) == Fa)
		ws = mul;
	else if((d & 0x300) == Fb)
		ws = !mul;
	if(mul){
		q.hi = sig<<28 | (ws ? Ws : 0) | Condalways<<14 | Wnop<<6 | w;
		q.lo = op<<29 | ra<<18 | rb<<12 | ma<<3 | mb;
	}else{
		q.hi = sig<<28 | (ws ? Ws : 0) | Condalways<<17 | w<<6 | Wnop;
		q.lo = op<<24 | ra<<18 | rb<<12 | ma<<9 | mb<<6;
	}
	return q;
}

#define	ADD(op, d, a, b)	(*q++ = qop(0, op, d, a, b))
#define	MUL(op, d, a, b)	(*q++ = qop(1, op, d, a, b))
#define	MOV(d, a)	ADD(Opor, d, a, a)

/* a varying into accumulator w: vary is its (x, y) part, r5 its C */
static Qinst*
qvary(Qinst *q, int w, int mux)
{
	MOV(w, Vary);
	ADD(Opfadd, w, mux, 5);
	return q;
}


/* r0 = channel sh of texel s (file A), in 0-255 */
static Qinst*
qchan(Qinst *q, int s, int sh)
{
	if(sh){
		ADD(Opshr, Wr0, s, Imm+sh);
		ADD(Opand, Wr0, 0, Fb+13);
	}else
		ADD(Opand, Wr0, s, Fb+13);
	return q;
}

static int
pow2(int n)
{
	return n > 0 && (n & (n-1)) == 0;
}

/* what u or v past the texture reads (§5.3) */
enum {
	Awrap,		/* the texture again: its size is a power of 2 */
	Azero,		/* 0 */
	Aclamp,		/* its edge */
};

/* a texture of a call */
typedef struct Mtex Mtex;
struct Mtex
{
	Memimage	*i;
	uchar	*b;	/* its first texel */
	int	smooth;
	int	pastu, pastv;	/* Awrap, Azero, Aclamp */
	Point	ts;	/* sp less the first texel: texel (0, 0)'s offset */
	int	tw, th;	/* its size */
	int	lod;	/* the last mipmap level the call reads, 0 for none */
	Memmips	*mip;	/* where they are */
};

/*
 * The level for a pixel, of a texture with levels (protocol.md §10.3).
 * r0, r1 are u, v in level 0's texels, and become the level's own;
 * rb8, rb9 and rb11 are set to its width and height less 1 and its
 * first texel, rb10 to the bytes a row, which all levels share. The
 * varying is s = 1/√ρ·2^-24, ρ being the change of u, v to the next
 * pixel: that is nearly straight across the screen, as ρ goes by 1/q
 * to 1/q². The level is the least k with ρ² ≤ 2·4^k, so with s⁴·2^96 ≥
 * 2^-(2k+1), which the exponent of s⁴ tells.
 *
 * The levels lie as mip.c puts them: at h rows down for level 1, then
 * beside it from h + h/2 - 2h/2^k on. The width and height are powers of 2
 * and the last level read is no smaller than 1 either way.
 *
 * For an axis that doesn't wrap u, v came 2 widths too large, and
 * ra14, ra15 are set to what that is in the level.
 */
static Qinst*
qlevel(Qinst *q, Mtex *t)
{
	q = qvary(q, Wr2, Mux2);
	MUL(Opfmul, Wr2, 2, 2);
	MUL(Opfmul, Wr2, 2, 2);
	ADD(Opshr, Wr2, 2, Imm+Im24);
	ADD(Opsub, Wr2, Imm+15, 2);
	ADD(Opmax, Wr2, 2, Imm+0);
	ADD(Opmin, Wr2, 2, Unif);	/* k */
	/* 2^-k */
	ADD(Opshl, Wr3, 2, Imm+23);
	ADD(Opsub, Wr3, Imm+Imf1, 3);
	MUL(Opfmul, Wr0, 0, 3);
	MUL(Opfmul, Wr1, 1, 3);
	ADD(Opshr, Wr3, Unif, 2);
	MOV(Fb+8, 3);
	if(t->pastu != Awrap){
		ADD(Opadd, Wr3, 3, Imm+Im1);
		ADD(Opshl, Fa+14, 3, Imm+Im1);
	}
	ADD(Opshr, Wr3, Unif, 2);
	MOV(Fb+9, 3);
	if(t->pastv != Awrap){
		ADD(Opadd, Wr3, 3, Imm+Im1);
		ADD(Opshl, Fa+15, 3, Imm+Im1);
	}
	MOV(Fb+10, Unif);
	/* from level 2 on; below that, k times level 0's bytes */
	ADD(Opshr, Wr3, Unif, 2);
	ADD(Opsub, Wr3, Unif, 3);
	MUL(Opmul24, Fb+14, 2, Unif);
	ADD(Opsub, Wnop, 2, Imm+Im2);
	q[-1].hi |= Sf;
	ADD(Opadd, Wr3, Fb+14, Unif);
	q[-1].hi = (q[-1].hi & ~(7<<17)) | Condns<<17;
	MOV(Fb+11, 3);
	return q;
}

/* d = 0 where the flags are N: the texel was outside */
static Qinst*
qzerons(Qinst *q, int d)
{
	MOV(d, Imm+0);
	q[-1].hi = (q[-1].hi & ~(7<<17)) | Condns<<17;
	return q;
}

/* a texel's word at bus address a+b, alpha forced as the src has it */
static Qinst*
qfetch(Qinst *q, Mtex *t, int a, int b, int d)
{
	ADD(Opadd, Wtmu0s, a, b);
	*q++ = qnop(Sigloadtmu0);
	if(t->i->chan == RGBA32)
		ADD(Opror, d, 4, Imm+Im8);
	else
		ADD(Opor, d, 4, Fb+12);
	return q;
}

/*
 * ra1 = ra1 times ra3, a byte at a time, as memdraw's calc11 rounds:
 * x = (t + (t>>8)) >> 8, t = a·b + 128.
 */
static Qinst*
qcalc11(Qinst *q)
{
	int i, sh;

	*q++ = qnop(Signone);		/* ra1's and ra3's gap */
	MOV(Wr3, Imm+Im1);
	ADD(Opshl, Wr3, 3, Imm+Im7);	/* 128 */
	for(i = 0; i < 4; i++){
		sh = 8*i;
		if(sh < 24){
			ADD(Opshl, Wr0, Fa+1, Imm+(24-sh));
			ADD(Opshr, Wr0, 0, Imm+Im24);
			ADD(Opshl, Wr1, Fa+3, Imm+(24-sh));
			ADD(Opshr, Wr1, 1, Imm+Im24);
		}else{
			ADD(Opshr, Wr0, Fa+1, Imm+Im24);
			ADD(Opshr, Wr1, Fa+3, Imm+Im24);
		}
		MUL(Opmul24, Wr0, 0, 1);
		ADD(Opadd, Wr0, 0, 3);
		ADD(Opshr, Wr1, 0, Imm+Im8);
		ADD(Opadd, Wr0, 0, 1);
		ADD(Opshr, Wr0, 0, Imm+Im8);
		if(sh)
			ADD(Opshl, Wr0, 0, Imm+sh);
		if(i == 0)
			MOV(Wr2, 0);
		else
			ADD(Opor, Wr2, 2, 0);
	}
	MOV(Fa+1, 2);
	*q++ = qnop(Signone);		/* ra1's gap */
	return q;
}

/* the texel of t's axis at accumulator x, whose size less 1 is rb size, kept inside */
static Qinst*
qinside(Qinst *q, int past, int x, int size)
{
	if(past == Awrap)
		ADD(Opand, 32+x, x, Fb+size);
	else{
		ADD(Opmax, 32+x, x, Imm+0);
		ADD(Opmin, 32+x, x, Fb+size);
	}
	return q;
}

/*
 * d negative where the texel at accumulator x of an axis is outside,
 * by way of accumulator t; only Azero minds.
 */
static Qinst*
qoutside(Qinst *q, int past, int x, int size, int t, int d)
{
	if(past == Azero){
		ADD(Opsub, 32+t, Fb+size, x);
		ADD(Opor, d, t, x);
	}else
		MOV(d, Imm+0);
	return q;
}

/*
 * The sample of t at the pixel, into ra1, times ra1's colour if mulc.
 * Its varyings: u, v in texels, or u·q, v·q and q if persp, and
 * qlevel's. Its
 * uniforms, in order (texunif): the texture's width and height less
 * 1, its bytes a row, the bus address of its first texel, the bits
 * to or into each texel (alpha, for XRGB32); and if smooth 255,
 * 4096.0, 4096 and 2^19. u, v are kept 1 or more, so that ftoi is
 * ⌊⌋: by the CPU where they wrap, else here, Texoff added.
 */
static Qinst*
qtex(Qinst *q, Mtex *t, int persp, int mulc)
{
	int i, sh, zero, uoff, voff, us, vs, op;

	zero = t->pastu == Azero || t->pastv == Azero;
	uoff = t->pastu != Awrap;
	voff = t->pastv != Awrap;
	q = qvary(q, Wr0, Mux0);
	q = qvary(q, Wr1, Mux1);
	if(persp){
		q = qvary(q, Wr2, Mux2);
		MOV(Wsfurecip, 2);
		*q++ = qnop(Signone);
		*q++ = qnop(Signone);
		/* the SFU's 1/q is rough: a Newton step, r·(2 - q·r) */
		MUL(Opfmul, Wr3, 2, 4);
		ADD(Opfsub, Wr3, Imm+Imf2, 3);
		MUL(Opfmul, Wr3, 3, 4);
		MUL(Opfmul, Wr0, 0, 3);
		MUL(Opfmul, Wr1, 1, 3);
	}
	/* how to take off what keeps them positive: add -16, or as qlevel has it */
	op = Opadd;
	us = vs = Imm+Im16;
	if(t->lod){
		q = qlevel(q, t);
		op = Opsub;
		us = Fa+14;
		vs = Fa+15;
	}
	if(uoff)
		ADD(Opfmax, Wr0, 0, Imm+Imf1);
	if(voff)
		ADD(Opfmax, Wr1, 1, Imm+Imf1);
	for(i = t->lod ? 12 : 8; i <= 12; i++)
		MOV(Fb+i, Unif);
	if(t->smooth){
		MOV(Fb+13, Unif);
		MOV(Fb+15, Unif);
		MOV(Fb+16, Unif);
		MOV(Fb+17, Unif);
	}
	if(!t->smooth){
		ADD(Opftoi, Wr0, 0, 0);
		ADD(Opftoi, Wr1, 1, 1);
		if(uoff)
			ADD(op, Wr0, 0, us);
		if(voff)
			ADD(op, Wr1, 1, vs);
		if(zero){
			q = qoutside(q, t->pastu, 0, 8, 2, Wr2);
			q = qoutside(q, t->pastv, 1, 9, 3, Wr3);
			ADD(Opor, Wnop, 2, 3);
			q[-1].hi |= Sf;
		}
		q = qinside(q, t->pastu, 0, 8);
		q = qinside(q, t->pastv, 1, 9);
		MUL(Opmul24, Wr1, 1, Fb+10);
		ADD(Opshl, Wr0, 0, Imm+Im2);
		ADD(Opadd, Wr0, 0, 1);
		q = qfetch(q, t, 0, Fb+11, Wr3);
		if(zero)
			q = qzerons(q, Wr3);
	}else{
		/* (u - ½, v - ½): i, j, and fractions of 12 bits */
		ADD(Opfsub, Wr0, 0, Imm+Imhalf);
		ADD(Opfsub, Wr1, 1, Imm+Imhalf);
		ADD(Opftoi, Wr2, 0, 0);
		if(uoff)
			ADD(op, Fa+8, 2, us);
		else
			MOV(Fa+8, 2);
		ADD(Opitof, Wr2, 2, 2);
		ADD(Opfsub, Wr2, 0, 2);
		MUL(Opfmul, Wr2, 2, Fb+15);
		ADD(Opftoi, Wr2, 2, 2);
		MOV(Fb+5, 2);			/* fx */
		ADD(Opsub, Fb+4, Fb+16, 2);	/* gx */
		ADD(Opftoi, Wr2, 1, 1);
		if(voff)
			ADD(op, Fa+9, 2, vs);
		else
			MOV(Fa+9, 2);
		ADD(Opitof, Wr2, 2, 2);
		ADD(Opfsub, Wr2, 1, 2);
		MUL(Opfmul, Wr2, 2, Fb+15);
		ADD(Opftoi, Wr2, 2, 2);
		MOV(Fb+7, 2);			/* fy */
		ADD(Opsub, Fb+6, Fb+16, 2);	/* gy */
		if(zero){
			/*
			 * whether columns i and i+1 are outside, in ra10
			 * and ra11, and rows j and j+1, in rb18 and rb19
			 */
			MOV(Wr0, Fa+8);
			q = qoutside(q, t->pastu, 0, 8, 1, Fa+10);
			ADD(Opadd, Wr0, 0, Imm+Im1);
			q = qoutside(q, t->pastu, 0, 8, 1, Fa+11);
			MOV(Wr0, Fa+9);
			q = qoutside(q, t->pastv, 0, 9, 1, Fb+18);
			ADD(Opadd, Wr0, 0, Imm+Im1);
			q = qoutside(q, t->pastv, 0, 9, 1, Fb+19);
		}
		/* the columns' bytes, the rows' addresses */
		MOV(Wr0, Fa+8);
		ADD(Opadd, Wr1, 0, Imm+Im1);
		MOV(Wr2, Fa+9);
		ADD(Opadd, Wr3, 2, Imm+Im1);
		q = qinside(q, t->pastu, 0, 8);
		ADD(Opshl, Wr0, 0, Imm+Im2);
		q = qinside(q, t->pastu, 1, 8);
		ADD(Opshl, Wr1, 1, Imm+Im2);
		q = qinside(q, t->pastv, 2, 9);
		MUL(Opmul24, Wr2, 2, Fb+10);
		ADD(Opadd, Wr2, 2, Fb+11);
		q = qinside(q, t->pastv, 3, 9);
		MUL(Opmul24, Wr3, 3, Fb+10);
		ADD(Opadd, Wr3, 3, Fb+11);
		for(i = 0; i < 4; i++){
			q = qfetch(q, t, i&1, 2 + (i>>1), Fa+4+i);
			if(zero){
				ADD(Opor, Wnop, Fa+10+(i&1), Fb+18+(i>>1));
				q[-1].hi |= Sf;
				q = qzerons(q, Fa+4+i);
			}
		}
		if(zero)
			*q++ = qnop(Signone);	/* ra7's gap */
		/*
		 * each channel: (gy·(gx·s0 + fx·s1 >> 4) + fy·(gx·s2 +
		 * fx·s3 >> 4) + 2^19) >> 20, into r3
		 */
		for(i = 0; i < 4; i++){
			sh = 8*i;
			q = qchan(q, Fa+4, sh);
			MUL(Opmul24, Wr1, 0, Fb+4);
			q = qchan(q, Fa+5, sh);
			MUL(Opmul24, Wr0, 0, Fb+5);
			ADD(Opadd, Wr1, 1, 0);
			ADD(Opshr, Wr1, 1, Imm+Im4);
			q = qchan(q, Fa+6, sh);
			MUL(Opmul24, Wr2, 0, Fb+4);
			q = qchan(q, Fa+7, sh);
			MUL(Opmul24, Wr0, 0, Fb+5);
			ADD(Opadd, Wr2, 2, 0);
			ADD(Opshr, Wr2, 2, Imm+Im4);
			MUL(Opmul24, Wr1, 1, Fb+6);
			MUL(Opmul24, Wr2, 2, Fb+7);
			ADD(Opadd, Wr1, 1, 2);
			ADD(Opadd, Wr1, 1, Fb+17);
			ADD(Opshr, Wr1, 1, Imm+Im20);
			if(sh)
				ADD(Opshl, Wr1, 1, Imm+sh);
			if(i == 0)
				MOV(Wr3, 1);
			else
				ADD(Opor, Wr3, 3, 1);
		}
	}
	if(mulc){
		MOV(Fa+3, 3);
		q = qcalc11(q);
	}else{
		MOV(Fa+1, 3);
		*q++ = qnop(Signone);	/* ra1's gap */
	}
	return q;
}

/*
 * The end of a shader, its colour in ra1: the depth, zbits 0, 16 or
 * 24; blend, SoverD (else S); drop, neither where the Z flag is set.
 */
static Qinst*
mkend(Qinst *q, int zbits, int blend, int drop)
{
	int i, sh;

	if(zbits){
		/*
		 * z = z0 + dzdx·(px - x0) + dzdy·(py - y0), in 24-bit
		 * units; px, py the pixel, x0, y0 the plane's point less ½
		 */
		q = qvary(q, Wr0, Mux0);	/* z0 */
		q = qvary(q, Wr1, Mux1);	/* dzdx */
		q = qvary(q, Wr2, Mux2);	/* dzdy */
		q = qvary(q, Wr3, Mux3);	/* x0 */
		ADD(Opitof, Fa+2, Fa+Rxy, Fa+Rxy);
		*q++ = qnop(Signone);		/* ra2's gap */
		ADD(Opfsub, Wr3, Fa+2, 3);
		MUL(Opfmul, Wr3, 3, 1);
		ADD(Opfadd, Wr0, 0, 3);
		q = qvary(q, Wr3, Mux3);	/* y0 */
		ADD(Opitof, Fa+2, Fb+Rxy, Fb+Rxy);
		*q++ = qnop(Signone);
		ADD(Opfsub, Wr3, Fa+2, 3);
		MUL(Opfmul, Wr3, 3, 2);
		ADD(Opfadd, Wr0, 0, 3);
		/*
		 * toward zero, kept in [0, 2^bits): float rounds z near
		 * the far plane up to 2^24, which would wrap to the near
		 */
		if(zbits == 16)
			MUL(Opfmul, Wr0, 0, Imm+Im1by256);
		ADD(Opftoi, Wr1, 0, 0);
		ADD(Opmax, Wr1, 1, Imm+0);
		ADD(Opnot, Wr2, Imm+0, Imm+0);
		ADD(Opshr, Wr2, 2, Imm+(zbits == 16 ? Im16 : Im8));
		ADD(Opmin, Wr1, 1, 2);
		if(zbits == 16)
			ADD(Opshl, Wr1, 1, Imm+Im8);	/* back to 24 */
		*q++ = qnop(Sigsbwait);
		MOV(Wtlbz, 1);
		if(drop)
			q[-1].hi = (q[-1].hi & ~(7<<17)) | Condzc<<17;
	}else
		*q++ = qnop(Sigsbwait);		/* also ra1's gap */
	if(blend){
		/*
		 * memdraw's over, a channel at a time: x = (t + (t>>8)) >> 8,
		 * t = 255·s + (255 - sa)·d + 128, at most 255. s in ra1, d
		 * the tile buffer's (r4), 255 and 128 from the uniforms.
		 */
		MOV(Fb+20, Unif);
		MOV(Fb+21, Unif);
		*q++ = qnop(Sigloadc);
		ADD(Opshr, Wr3, Fa+1, Imm+Im24);
		ADD(Opsub, Wr3, Fb+20, 3);
		for(i = 0; i < 4; i++){
			sh = 8*i;
			if(sh){
				ADD(Opshr, Wr0, Fa+1, Imm+sh);
				ADD(Opand, Wr0, 0, Fb+20);
				ADD(Opshr, Wr1, 4, Imm+sh);
				ADD(Opand, Wr1, 1, Fb+20);
			}else{
				ADD(Opand, Wr0, Fa+1, Fb+20);
				ADD(Opand, Wr1, 4, Fb+20);
			}
			MUL(Opmul24, Wr0, 0, Fb+20);
			MUL(Opmul24, Wr1, 1, 3);
			ADD(Opadd, Wr0, 0, 1);
			ADD(Opadd, Wr0, 0, Fb+21);
			ADD(Opshr, Wr1, 0, Imm+Im8);
			ADD(Opadd, Wr0, 0, 1);
			ADD(Opshr, Wr0, 0, Imm+Im8);
			ADD(Opmin, Wr0, 0, Fb+20);
			if(sh)
				ADD(Opshl, Wr0, 0, Imm+sh);
			if(i == 0)
				MOV(Wr2, 0);
			else
				ADD(Opor, Wr2, 2, 0);
		}
		MOV(Wtlbcolour, 2);
	}else
		MOV(Wtlbcolour, Fa+1);
	if(drop)
		q[-1].hi = (q[-1].hi & ~(7<<17)) | Condzc<<17;
	*q++ = qnop(Sigsbdone);
	*q++ = qnop(Sigend);
	*q++ = qnop(Signone);
	*q++ = qnop(Signone);
	return q;
}

/*
 * The shader for a call: gouraud, colour from varyings (times the
 * colour in the first uniform if mulsrc), else from a uniform;
 * the ntex textures t, multiplied, times c if mulc (persp as qtex);
 * zbits 0, 16 or 24; blend, SoverD (else S). Returns its length in
 * instructions.
 */
static int
mkshader(Qinst *q0, int gouraud, int mulsrc, Mtex *t, int ntex, int persp, int mulc,
	int zbits, int blend)
{
	Qinst *q;
	int i;

	q = q0;
	if(gouraud && mulsrc)
		MOV(Fa+3, Unif);
	if(gouraud){
		/* each byte: the varying plus ½, toward zero, into ra1 */
		for(i = 0; i < 4; i++){
			q = qvary(q, Wr0, Mux0);
			ADD(Opfadd, Wr0, 0, Imm+Imhalf);
			ADD(Opftoi, Fa+1, 0, 0);
			q[-1].hi |= (Pack8a+i)<<20;
		}
		if(mulsrc)
			q = qcalc11(q);
	}else
		MOV(Fa+1, Unif);
	if(ntex == 1)
		q = qtex(q, t, persp, mulc);
	else if(ntex == 2){
		/* the textures' product first, then c, as memdraw rounds */
		if(mulc){
			*q++ = qnop(Signone);	/* ra1's gap */
			MOV(Fa+12, Fa+1);
		}
		q = qtex(q, t, persp, 0);
		q = qtex(q, t+1, persp, 1);
		if(mulc){
			MOV(Fa+3, Fa+12);
			q = qcalc11(q);
		}
	}
	if(blend){
		/* flags: Z where ra1, the fragment, is 0 (discarded) */
		*q++ = qnop(Signone);		/* ra1's gap */
		ADD(Opor, Wnop, Fa+1, Fa+1);
		q[-1].hi |= Sf;
	}
	return mkend(q, zbits, blend, blend) - q0;
}

/*
 * The shader for queued 'd's: a 1×1 colour through a mask under
 * SoverD, exactly as memdraw's alphacalc11 does it, a channel at a
 * time: fd = 255 - calc11(sa, m), x = (t + (t>>8)) >> 8,
 * t = m·s + fd·d + 128. Varyings: the mask's x, y. Uniforms: the
 * colour (a pixel word), the mask's bytes a row, the bus address of
 * its byte for (0, 0), 255, 128. grey1: a GREY1 mask (bit 7 the
 * leftmost pixel, a set bit 255), else GREY8.
 */
static int
mkmaskshader(Qinst *q0, int grey1)
{
	Qinst *q;
	int i, sh;

	q = q0;
	MOV(Fa+1, Unif);		/* the colour */
	MOV(Fb+8, Unif);		/* the mask's bytes a row */
	MOV(Fb+9, Unif);		/* its byte for (0, 0) */
	MOV(Fb+20, Unif);		/* 255 */
	MOV(Fb+21, Unif);		/* 128 */
	q = qvary(q, Wr0, Mux0);	/* x + ½ */
	q = qvary(q, Wr1, Mux1);	/* y + ½ */
	ADD(Opftoi, Wr0, 0, 0);
	ADD(Opftoi, Wr1, 1, 1);
	MUL(Opmul24, Wr1, 1, Fb+8);
	if(grey1){
		ADD(Opshr, Wr2, 0, Imm+3);
		ADD(Opadd, Wr1, 1, 2);
		ADD(Opand, Wr0, 0, Imm+7);	/* the bit's column */
	}else
		ADD(Opadd, Wr1, 1, 0);
	ADD(Opadd, Wr1, 1, Fb+9);		/* the byte's address */
	ADD(Opand, Wr2, 1, Imm+3);
	ADD(Opshl, Wr2, 2, Imm+3);		/* its shift in the word */
	ADD(Opand, Wtmu0s, 1, Imm+28);		/* the word: & -4 */
	*q++ = qnop(Sigloadtmu0);
	ADD(Opshr, Wr3, 4, 2);
	ADD(Opand, Wr3, 3, Fb+20);		/* the byte */
	if(grey1){
		ADD(Opsub, Wr0, Imm+7, 0);
		ADD(Opshr, Wr3, 3, 0);
		ADD(Opand, Wr3, 3, Imm+1);
		ADD(Opsub, Wr3, Imm+0, 3);	/* 0 or -1 */
		ADD(Opand, Wr3, 3, Fb+20);
	}
	MOV(Fa+3, 3);				/* m */
	/* fd = 255 - calc11(sa, m), into r3 */
	ADD(Opshr, Wr0, Fa+1, Imm+Im24);
	MUL(Opmul24, Wr0, 0, 3);
	ADD(Opadd, Wr0, 0, Fb+21);
	ADD(Opshr, Wr1, 0, Imm+Im8);
	ADD(Opadd, Wr0, 0, 1);
	ADD(Opshr, Wr0, 0, Imm+Im8);
	ADD(Opsub, Wr3, Fb+20, 0);
	*q++ = qnop(Sigsbwait);
	*q++ = qnop(Sigloadc);			/* d into r4 */
	for(i = 0; i < 4; i++){
		sh = 8*i;
		if(sh){
			ADD(Opshr, Wr0, Fa+1, Imm+sh);
			ADD(Opand, Wr0, 0, Fb+20);
			ADD(Opshr, Wr1, 4, Imm+sh);
			ADD(Opand, Wr1, 1, Fb+20);
		}else{
			ADD(Opand, Wr0, Fa+1, Fb+20);
			ADD(Opand, Wr1, 4, Fb+20);
		}
		MUL(Opmul24, Wr0, 0, Fa+3);
		MUL(Opmul24, Wr1, 1, 3);
		ADD(Opadd, Wr0, 0, 1);
		ADD(Opadd, Wr0, 0, Fb+21);
		ADD(Opshr, Wr1, 0, Imm+Im8);
		ADD(Opadd, Wr0, 0, 1);
		ADD(Opshr, Wr0, 0, Imm+Im8);
		ADD(Opmin, Wr0, 0, Fb+20);
		if(sh)
			ADD(Opshl, Wr0, 0, Imm+sh);
		if(i == 0)
			MOV(Wr2, 0);
		else
			ADD(Opor, Wr2, 2, 0);
	}
	MOV(Wtlbcolour, 2);
	*q++ = qnop(Sigsbdone);
	*q++ = qnop(Sigend);
	*q++ = qnop(Signone);
	*q++ = qnop(Signone);
	return q - q0;
}

/*
 * The shader for 'V', which takes memyuv's steps in memyuv's fixed
 * point, so that the pixels are the same. The CPU works out where the
 * samples are (_memyuvtaps) and leaves two tables, for columns and for
 * rows: two words for each, luma's and chroma's, the texel in the low
 * 16 bits and the weight of the next one in the high. No varyings.
 *
 * Uniforms, in the order they are read: the tables' bus addresses for
 * column 0 and row 0; 0xFFFF, 255, 4096; bytes a row and first byte of
 * the Y, U and V planes; and the matrix, as v3dyuv has it. File A: 4-7
 * the pixel's words from the tables. File B: 10-12 the constants, 20-27
 * weights, 16-18 the samples Y, U, V, with 7 bits of fraction.
 */

/* ask TMU tmu for the texels of a plane; their bits' offsets into ra a, a+1 */
static Qinst*
qyuvask(Qinst *q, int tmu, int xw, int yw, int a, int smooth)
{
	int d;

	d = tmu ? Wtmu1s : Wtmu0s;
	MOV(Fb+13, Unif);			/* bytes a row */
	ADD(Opand, Wr1, yw, Fb+10);
	ADD(Opand, Wr2, xw, Fb+10);
	MUL(Opmul24, Wr1, 1, Fb+13);
	ADD(Opadd, Wr2, 2, Unif);
	ADD(Opadd, Wr1, 1, 2);
	ADD(Opshl, Fa+a, 1, Imm+3);	/* a shift uses the low 5 bits */
	ADD(Opand, d, 1, Imm+28);	/* the word: & -4 */
	if(smooth){
		ADD(Opadd, Wr2, 1, Imm+1);
		ADD(Opshl, Fa+a+1, 2, Imm+3);
		ADD(Opand, d, 2, Imm+28);
		ADD(Opadd, Wr1, 1, Fb+13);
		ADD(Opadd, Wr2, 2, Fb+13);
		ADD(Opand, d, 1, Imm+28);
		ADD(Opand, d, 2, Imm+28);
	}
	return q;
}

/* the sample of what qyuvask asked for, into rb d; weights fx, gx, fy, gy from rb w */
static Qinst*
qyuvget(Qinst *q, int tmu, int a, int w, int d, int smooth)
{
	int sig;

	sig = tmu ? Sigloadtmu1 : Sigloadtmu0;
	*q++ = qnop(sig);
	ADD(Opshr, Wr0, 4, Fa+a);
	ADD(Opand, Wr0, 0, Fb+11);
	if(!smooth){
		ADD(Opshl, Fb+d, 0, Imm+Im7);
		return q;
	}
	MUL(Opmul24, Wr1, 0, Fb+w+1);
	*q++ = qnop(sig);
	ADD(Opshr, Wr0, 4, Fa+a+1);
	ADD(Opand, Wr0, 0, Fb+11);
	MUL(Opmul24, Wr0, 0, Fb+w);
	ADD(Opadd, Wr1, 1, 0);
	ADD(Opadd, Wr1, 1, Imm+Im8);
	ADD(Opshr, Wr1, 1, Imm+Im4);		/* the upper row, 8.8 */
	*q++ = qnop(sig);
	ADD(Opshr, Wr0, 4, Fa+a);
	ADD(Opand, Wr0, 0, Fb+11);
	MUL(Opmul24, Wr2, 0, Fb+w+1);
	*q++ = qnop(sig);
	ADD(Opshr, Wr0, 4, Fa+a+1);
	ADD(Opand, Wr0, 0, Fb+11);
	MUL(Opmul24, Wr0, 0, Fb+w);
	ADD(Opadd, Wr2, 2, 0);
	ADD(Opadd, Wr2, 2, Imm+Im8);
	ADD(Opshr, Wr2, 2, Imm+Im4);		/* the lower */
	MUL(Opmul24, Wr1, 1, Fb+w+3);
	MUL(Opmul24, Wr2, 2, Fb+w+2);
	ADD(Opadd, Wr1, 1, 2);
	ADD(Opadd, Wr1, 1, Fb+12);
	ADD(Opshr, Fb+d, 1, Imm+13);
	return q;
}

/* a channel in r0, 20 bits of fraction, clamped and put at bit sh of r2 */
static Qinst*
qyuvput(Qinst *q, int sh)
{
	ADD(Opmax, Wr0, 0, Imm+0);
	ADD(Opshr, Wr0, 0, Imm+Im20);
	ADD(Opmin, Wr0, 0, Fb+11);
	if(sh)
		ADD(Opshl, Wr0, 0, Imm+sh);
	ADD(Opor, Wr2, 2, 0);
	return q;
}

static int
mkyuvshader(Qinst *q0, int smooth)
{
	Qinst *q;
	int i;

	q = q0;
	ADD(Opshl, Wr0, Fa+Rxy, Imm+3);
	MOV(Wr1, Fb+Rxy);
	ADD(Opshl, Wr1, 1, Imm+3);
	ADD(Opadd, Wr0, 0, Unif);
	ADD(Opadd, Wr1, 1, Unif);
	MOV(Wtmu0s, 0);
	ADD(Opadd, Wtmu0s, 0, Imm+4);
	MOV(Wtmu0s, 1);
	ADD(Opadd, Wtmu0s, 1, Imm+4);
	MOV(Fb+10, Unif);
	MOV(Fb+11, Unif);
	MOV(Fb+12, Unif);
	for(i = 0; i < 4; i++){		/* x of luma, chroma; y of them */
		*q++ = qnop(Sigloadtmu0);
		MOV(Fa+4+i, 4);
		if(smooth){
			/* weights: luma's fx gx fy gy from rb20, chroma's from 24 */
			ADD(Opshr, Wr0, 4, Imm+Im16);
			MOV(Fb+20+4*(i&1)+(i&2), 0);
			ADD(Opsub, Fb+21+4*(i&1)+(i&2), Fb+12, 0);
		}
	}
	*q++ = qnop(Signone);		/* ra7's gap */
	/* no more than 4 reads wait in a TMU */
	q = qyuvask(q, 0, Fa+4, Fa+6, 8, smooth);
	q = qyuvask(q, 1, Fa+5, Fa+7, 10, smooth);
	q = qyuvget(q, 0, 8, 20, 16, smooth);
	q = qyuvask(q, 0, Fa+5, Fa+7, 12, smooth);
	q = qyuvget(q, 1, 10, 24, 17, smooth);
	q = qyuvget(q, 0, 12, 24, 18, smooth);

	MUL(Opmul24, Wr3, Fb+16, Unif);
	MOV(Wr2, Unif);				/* alpha */
	MUL(Opmul24, Wr0, Fb+18, Unif);
	ADD(Opadd, Wr0, 0, 3);
	ADD(Opsub, Wr0, 0, Unif);
	q = qyuvput(q, 16);
	MUL(Opmul24, Wr0, Fb+17, Unif);
	MUL(Opmul24, Wr1, Fb+18, Unif);
	ADD(Opsub, Wr0, 3, 0);
	ADD(Opsub, Wr0, 0, 1);
	ADD(Opadd, Wr0, 0, Unif);
	q = qyuvput(q, 8);
	MUL(Opmul24, Wr0, Fb+17, Unif);
	ADD(Opadd, Wr0, 0, 3);
	ADD(Opsub, Wr0, 0, Unif);
	q = qyuvput(q, 0);
	*q++ = qnop(Sigsbwait);
	MOV(Wtlbcolour, 2);
	*q++ = qnop(Sigsbdone);
	*q++ = qnop(Sigend);
	*q++ = qnop(Signone);
	*q++ = qnop(Signone);
	return q - q0;
}

/*
 * The depth copy: the frame's pixels in LT order, 4×4 micro-tiles
 * of 64 bytes in raster order, a row of them across the frame.
 */
static u32int*
ltz(Zcopy *z, int x, int y)
{
	return z->t + ((y>>2)*z->stride + (x>>2))*16 + (y&3)*4 + (x&3);
}

/* the depth image's pixels the frame covers */
static Rectangle
zarea(Memimage *i, Zcopy *z)
{
	Rectangle r;

	r = Rpt(z->o, addpt(z->o, Pt(z->fw, z->fh)));
	if(!rectclip(&r, i->r))
		return Rect(0, 0, 0, 0);	/* none of it */
	return r;
}

/* memdraw's depth (Z16; Z24X8, ZAUTO: the top 24 bits) to the GPU's, back */
static void
zupload(Memimage *i, Zcopy *z)
{
	Rectangle r;
	int x, y;
	uchar *p;
	u32int v, *t;

	r = zarea(i, z);
	for(y = r.min.y; y < r.max.y; y++){
		p = byteaddr(i, Pt(r.min.x, y));
		t = ltz(z, 0, y - z->o.y);
		for(x = r.min.x - z->o.x; x < r.max.x - z->o.x; x++){
			if(z->bits == 16){
				v = *(u16int*)p << 16;
				p += 2;
			}else{
				v = *(u32int*)p & ~z->x;
				p += 4;
			}
			t[(x>>2)*16 + (x&3)] = v;
		}
	}
	cachedwbse(z->t, z->size);
}

static void
zdownload(Memimage *i, Zcopy *z)
{
	Rectangle r;
	int x, y;
	uchar *p;
	u32int v, *t;

	cachedwbinvse(z->t, z->size);
	r = zarea(i, z);
	for(y = r.min.y; y < r.max.y; y++){
		p = byteaddr(i, Pt(r.min.x, y));
		t = ltz(z, 0, y - z->o.y);
		for(x = r.min.x - z->o.x; x < r.max.x - z->o.x; x++){
			v = t[(x>>2)*16 + (x&3)];
			if(z->bits == 16){
				p[0] = v>>16;
				p[1] = v>>24;
				p += 2;
			}else{
				p[0] = v & ~z->x;	/* ZAUTO: memdraw compares all 32 bits */
				p[1] = v>>8;
				p[2] = v>>16;
				p[3] = v>>24;
				p += 4;
			}
		}
	}
}

/*
 * A clear of the whole of i (membufcopy's, from a 1×1 replicated
 * buffer) goes to the GPU's copy alone: 0 if it can't.
 */
static int
zclear(Memimage *i, Rectangle r, u32int v)
{
	Zcopy *z;
	u32int *t, *e;

	z = i->data->hw;
	if(z == nil || !eqrect(r, i->r) || !eqrect(z->r, i->r)
	|| !eqrect(zarea(i, z), i->r))
		return 0;
	if(z->bits == 16)
		v <<= 16;
	else
		v &= ~z->x;
	gpuidle();
	e = z->t + z->size/sizeof *t;
	for(t = z->t; t < e; t++)
		*t = v;
	cachedwbse(z->t, z->size);
	z->state = Zgpu;
	return 1;
}

static void
zfree(Zcopy *z)
{
	free(z->t);
	free(z);
}

/*
 * The GPU's copy of zb for a frame fw×fh at o (in zb's coordinates),
 * made or remade as needed; nil if it can't be.
 */
static Zcopy*
getz(Memimage *zb, Point o, int fw, int fh)
{
	Zcopy *z;
	int bits;

	switch(zb->chan){
	case Z16:
		bits = 16;
		break;
	case Z24X8:
	case Z24S8:
	case ZAUTO:	/* the device's best: V3D's 24 bits, as Z24X8 */
		bits = 24;
		break;
	default:
		return nil;
	}
	z = zb->data->hw;
	if(z != nil){
		if(!eqrect(z->r, zb->r) || z->zero != zb->zero
		|| z->width != zb->width)
			return nil;	/* another image of the same data */
		if(eqpt(z->o, o) && z->fw == fw && z->fh == fh)
			return z;
		/* laid out for another frame: memdraw's copy first */
		gpuidle();
		if(z->state == Zgpu)
			zdownload(zb, z);
		zfree(z);
		zb->data->hw = nil;
	}
	z = malloc(sizeof *z);
	if(z == nil)
		return nil;
	z->bits = bits;
	z->x = zb->chan == Z24S8 ? 0 : 0xFF;
	z->r = zb->r;
	z->zero = zb->zero;
	z->width = zb->width;
	z->o = o;
	z->fw = fw;
	z->fh = fh;
	/*
	 * the tile buffer loads and stores LT rows of the frame's width
	 * in micro-tiles, not of whole tiles (at 672 wide, 168 against
	 * 176, depths came from the wrong places); the rows below it,
	 * to whole tiles, are spare
	 */
	z->stride = (fw + 3)/4;
	z->size = z->stride*64 * ((fh + Tile-1)/Tile * Tile/4);
	if((z->t = mallocalign(z->size, BY2PG, 0, 0)) == nil){
		free(z);
		return nil;
	}
	z->state = Zcpu;
	zb->data->hw = z;
	return z;
}

/* call s is done, and what it drew out of the caches */
static int
calldone(ulong s)
{
	if(v3d.busy && v3d.seq == s){
		if((R(RFC) & 0xFF) == 0)
			return 0;
		gpuidle();
	}
	return 1;
}

/* the GPU is done with md, and md is about to go */
static void
drophw(Memdata *md)
{
	Zcopy *z;

	z = md->hw;
	md->hw = nil;
	if(z != nil)
		zfree(z);
}

/* i's pixels are among the rows the call in flight writes */
static int
gpudraws(Memimage *i)
{
	uchar *a;

	if(!v3d.busy)
		return 0;
	a = byteaddr(i, i->r.min);
	return a < v3d.rows + v3d.nrows
		&& a + (ulong)Dy(i->r)*i->width*sizeof(ulong) > v3d.rows;
}

/* memsynchook: memdraw is about to touch r of i */
static void
v3dsync(Memimage *i, Rectangle r, int mode)
{
	Zcopy *z;

	/*
	 * Queued draws on i, or on any image if the pool may move. They
	 * only read src and mask, so reads of those can go first:
	 * memimagedraw reads the colour before every glyph.
	 */
	if(dq.n != 0 && (i == nil || i->data == dq.dst.data
	|| mode != Mread && (i->data == dq.mask.data
	|| i->data == dq.src.data)))
		dqflush();
	/* what the call in flight only reads, memdraw may read too */
	if(i != nil && mode == Mread && i->data->hw == nil && !gpudraws(i))
		return;
	gpuidle();		/* the call in flight may touch i */
	if(i == nil){		/* allocmemimage: the pool may move blocks */
		memreap(calldone, drophw);
		return;
	}
	if(mode == Mwait)
		return;
	z = i->data->hw;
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
		if(z->state == Zgpu && !rectinrect(zarea(i, z), r))
			zdownload(i, z);	/* the rest of it */
		z->state = Zcpu;
		break;
	}
}

/* memfreehook: the call in flight may touch md; 1 if it is freed later */
static int
v3dfreed(Memdata *md)
{
	if(dq.n != 0 && (md == dq.dst.data || md == dq.src.data || md == dq.mask.data))
		dqflush();
	memreap(calldone, drophw);
	if(md->allocd && !calldone(v3d.seq)){
		memkeep(md, v3d.seq);
		return 1;
	}
	gpuidle();
	drophw(md);
	return 0;
}

/* a call, as the GPU gets it */
typedef struct Call Call;
struct Call
{
	Point	o;		/* the frame's origin, in dst */
	int	fw, fh;
	ulong	srgba;		/* the source colour */
	int	gouraud;
	int	mulsrc;		/* the shader multiplies c by srgba */
	int	ntex;
	Mtex	t[Maxsrc];
	int	prog;		/* the shader is a program's: its varyings are q if persp and */
	int	npass;
	int	nin;		/* so many of the numbers its vertices pass on, */
	uchar	in[Maxhwvary];	/* these, times q */
	int	persp;
	int	zbits;		/* 16, 24, or 0 */
	int	nvary;
	Rectangle	clip;	/* the drawing rectangle and Margin, from o */
	uchar	*v;		/* where the next vertex goes */
	int	nv;
};

typedef struct Pt2 Pt2;
struct Pt2
{
	double	x, y;
	int	on;	/* edges it is on: bit i, v[i] to v[i+1] */
};

static int
calc11(int a, int b)
{
	int t;

	t = a*b + 128;
	return (t + (t>>8)) >> 8;
}

/* where the protocol's colour byte j (R G B A) goes in a pixel word */
static int obyte[4] = {2, 1, 0, 3};

/*
 * A vertex for the GPU: x, y in 28.4 from the frame's origin; col
 * the colour, already multiplied by the source's; zp the plane.
 */
static void
emit(Call *c, vlong x, vlong y, double col[Ncol], double *zp)
{
	uchar *p;
	float f[4];
	int i;

	p = c->v;
	p = put16(p, x);
	p = put16(p, y);
	p = putf(p, 0.5);
	p = putf(p, 1.0);
	for(i = 0; c->prog && i < c->persp + c->nin; i++)
		p = putf(p, col[i]);
	if(c->gouraud){
		for(i = 0; i < 4; i++)
			f[obyte[i]] = col[i];
		for(i = 0; i < 4; i++)
			p = putf(p, f[i]);
	}
	for(i = 0; !c->prog && i < c->ntex; i++){
		p = putf(p, col[4+i*Texvary]);
		p = putf(p, col[4+i*Texvary+1]);
		if(c->persp)
			p = putf(p, col[4+i*Texvary+2]);
		if(c->t[i].lod)
			p = putf(p, col[4+i*Texvary+3]);
	}
	if(c->zbits)
		for(i = 0; i < 5; i++)
			p = putf(p, zp[i]);
	c->v = p;
	c->nv++;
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

/* strictly inside r, in 1/16 pixels */
static int
inclip(vlong x, vlong y, Rectangle r)
{
	return x > 16*r.min.x && x < 16*r.max.x
		&& y > 16*r.min.y && y < 16*r.max.y;
}

/*
 * A clipped vertex to the 28.4 grid. One on an edge of the triangle
 * goes to a grid point on that edge, so that the edge, and the pixel
 * centres it passes through (ties), stay exactly as they were; the
 * grid points on it are (dx, dy)/gcd(dx, dy) apart. Of the two each
 * side of it, the one away from the clipping rectangle: towards the
 * clipped-off vertex, so that the polygon loses nothing that shows
 * (the hardware's clip window takes the rest off). Where the grid
 * points are too far apart, or the outer one is past what 12.4
 * holds, or off the edges, the nearest grid point.
 */
static void
snap(Pt2 *p, vlong *x, vlong *y, Rectangle clip)
{
	vlong dx, dy, k, d, px, py;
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
			if((double)dx*dx + (double)dy*dy
			<= 16.0*Maxsnap*16*Maxsnap){
				t = ((p->x - x[e])*dx + (p->y - y[e])*dy)
					/ ((double)dx*dx + (double)dy*dy);
				k = t < 0 ? -(vlong)(-t) - 1 : (vlong)t;
				if(inclip(x[e] + k*dx, y[e] + k*dy, clip))
					k++;
				if(k < 0)
					k = 0;
				if(k > d)
					k = d;
				px = x[e] + k*dx;
				py = y[e] + k*dy;
				if(px >= -16*2048 && px < 16*2048
				&& py >= -16*2048 && py < 16*2048){
					p->x = px;
					p->y = py;
					return;
				}
			}
		}
	}
	p->x = grid(p->x);
	p->y = grid(p->y);
}

/*
 * With its vertices moved out, a clipped polygon may turn the wrong
 * way (o's sign) at a corner of the rectangle, which is not on the
 * triangle's edges. Without that corner it still holds what it did,
 * and stays in the triangle; the vertices on the edges always turn
 * the right way. Returns the new count.
 */
static int
uncorner(Pt2 *a, int n, vlong o)
{
	double t;
	int i, again;
	Pt2 *p, *q, *r;

	do{
		again = 0;
		for(i = 0; i < n && n > 3; i++){
			p = &a[(i+n-1)%n];
			q = &a[i];
			r = &a[(i+1)%n];
			if(q->on != 0)
				continue;
			t = (q->x - p->x)*(r->y - q->y)
				- (q->y - p->y)*(r->x - q->x);
			if(o > 0 ? t < 0 : t > 0){
				memmove(q, q+1, (n-i-1)*sizeof *q);
				n--;
				again = 1;
			}
		}
	}while(again);
	return n;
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
 * The u, v of a triangle's vertices in texels, from t's first texel.
 * Where they wrap they are moved by whole widths and heights (which
 * change no texel) so that the least is in [1, 1+w): ftoi is then
 * ⌊⌋, and float keeps fractions. With levels, in [1+w, 1+2w), which
 * leaves 1 or more in each. With u·q, v·q and q if perspective.
 * Into col from k on. One point for the whole triangle is read at its
 * texel's centre: on an edge, as a client picks a colour from a
 * palette, the varyings' rounding could take the next.
 */
static void
texvals(Mtex *t, Point *uv, u32int *q, int persp, double col[3][Ncol], int k)
{
	vlong u[3], m;
	double qn;
	int i, a, lsize, one;

	one = !t->smooth && eqpt(uv[0], uv[1]) && eqpt(uv[0], uv[2]);
	for(a = 0; a < 2; a++){
		for(i = 0; i < 3; i++)
			u[i] = a == 0 ? uv[i].x + ((vlong)t->ts.x<<16)
				: uv[i].y + ((vlong)t->ts.y<<16);
		if(one)
			u[0] = u[1] = u[2] = (u[0] & ~0xFFFFLL) | 0x8000;
		if((a == 0 ? t->pastu : t->pastv) != Awrap)
			m = -((vlong)(t->lod ? 2*(a == 0 ? t->tw : t->th) : Texoff)<<16);	/* off in the shader */
		else{
			/* a power of 2: a shift, not a division */
			lsize = 16;
			while((1<<(lsize-16)) < (a == 0 ? t->tw : t->th))
				lsize++;
			m = u[0];
			for(i = 1; i < 3; i++)
				if(u[i] < m)
					m = u[i];
			m = ((m - 65536) >> lsize) << lsize;
			if(t->lod)
				m -= 1LL<<lsize;
		}
		for(i = 0; i < 3; i++)
			col[i][k+a] = (u[i] - m)/65536.0;
	}
	if(persp)
		for(i = 0; i < 3; i++){
			qn = q[i]/4294967296.0;
			col[i][k] *= qn;
			col[i][k+1] *= qn;
			col[i][k+2] = qn;
		}
}

/* x to the -1/4, x > 0: the kernel has no sqrt */
static double
rroot4(double x)
{
	double r, k;
	int i;

	for(k = 1; x >= 16; k /= 2)
		x /= 16;
	for(; x < 1; k *= 2)
		x *= 16;
	r = 0.6;	/* of 0.5 to 1; each step squares the error */
	for(i = 0; i < 7; i++)
		r *= (5 - x*r*r*r*r)/4;
	return r*k;
}

/*
 * How much uv changes at each vertex of a triangle from a pixel to the
 * next, in texels, squared: the larger of x and y (protocol.md §10.3).
 */
static void
changes(Vertex *v, Point *uv, int persp, double r2[3])
{
	double x[3], y[3], q[3], e, a, dx, dy, du[2], dv[2], dq[2], u, w, m[2];
	int i, k;

	for(k = 0; k < 2; k++)
		du[k] = dv[k] = dq[k] = 0;
	for(i = 0; i < 3; i++){
		x[i] = v[i].xy.x/16.0;
		y[i] = v[i].xy.y/16.0;
		q[i] = persp ? v[i].q/4294967296.0 : 1;
	}
	a = (x[1]-x[0])*(y[2]-y[0]) - (x[2]-x[0])*(y[1]-y[0]);
	for(i = 0; i < 3; i++){
		/* how vertex i's share changes */
		dx = (y[(i+1)%3] - y[(i+2)%3])/a;
		dy = (x[(i+2)%3] - x[(i+1)%3])/a;
		for(k = 0; k < 2; k++){
			e = (k == 0 ? dx : dy)*q[i];
			dq[k] += e;
			du[k] += e*(uv[i].x/65536.0);
			dv[k] += e*(uv[i].y/65536.0);
		}
	}
	if(!persp)
		dq[0] = dq[1] = 0;
	for(i = 0; i < 3; i++){
		for(k = 0; k < 2; k++){
			u = (du[k] - uv[i].x/65536.0*dq[k])/q[i];
			w = (dv[k] - uv[i].y/65536.0*dq[k])/q[i];
			m[k] = u*u + w*w;
		}
		r2[i] = m[0] > m[1] ? m[0] : m[1];
	}
}

/*
 * The levels past 0 that p's triangles read of a texture w by h, their
 * second if second, or -1 if some are not for qlevel.
 */
static int
levels(Memtriparam *p, int second, int persp, int w, int h)
{
	double r2[3], lim;
	Vertex *v;
	Point uv[3];
	int i, j, k;

	k = 0;
	lim = 2;
	for(i = 0; i+3 <= p->n; i += 3){
		v = p->v+i;
		if(((vlong)v[1].xy.x - v[0].xy.x)*((vlong)v[2].xy.y - v[0].xy.y)
		== ((vlong)v[1].xy.y - v[0].xy.y)*((vlong)v[2].xy.x - v[0].xy.x))
			continue;
		if(second)
			changes(v, p->uv2+i, persp, r2);
		else{
			for(j = 0; j < 3; j++)
				uv[j] = v[j].uv;
			changes(v, uv, persp, r2);
		}
		for(j = 0; j < 3; j++)
			while(r2[j] > lim){
				lim *= 4;
				k++;
			}
	}
	if(k == 0)
		return 0;
	if(!pow2(w) || !pow2(h))
		return -1;
	/* a square one ends at 1 by 1; another goes on, 1 wide or high */
	for(j = 0; 2<<j <= w && 2<<j <= h; j++)
		;
	if(k > j){
		if(w != h)
			return -1;
		k = j;
	}
	return k;
}

/*
 * One triangle's vertices: none, 3, or a fan's; uv2 the second
 * texture's u, v, if any, pass a program's passed-on numbers.
 */
static void
tri(Call *c, Vertex *v, Point *uv2, u32int *pass, ulong mode)
{
	vlong x[3], y[3], o;
	double col[3][Ncol], lam[3], A, lc[Ncol], zp[5], zx, zy;
	double dx1, dy1, dx2, dy2, dz1, dz2, q0;
	Pt2 a[Maxclip+2], b[Maxclip+2], *q;
	Point uv[3];
	u32int qs[3];
	int i, j, k, n, nt, p, r, front, cull, inside;

	o = ((vlong)v[1].xy.x - v[0].xy.x)*((vlong)v[2].xy.y - v[0].xy.y)
		- ((vlong)v[1].xy.y - v[0].xy.y)*((vlong)v[2].xy.x - v[0].xy.x);
	if(o == 0)
		return;
	front = (mode&Gcw) ? o > 0 : o < 0;
	cull = mode&Cullmask;
	if((cull == Noback && !front) || (cull == Nofront && front))
		return;

	inside = 1;
	for(i = 0; i < 3; i++){
		x[i] = v[i].xy.x - 16*(vlong)c->o.x;
		y[i] = v[i].xy.y - 16*(vlong)c->o.y;
		if(x[i] < 16*c->clip.min.x || x[i] > 16*c->clip.max.x
		|| y[i] < 16*c->clip.min.y || y[i] > 16*c->clip.max.y)
			inside = 0;
		for(j = 0; j < 4; j++)
			if(c->mulsrc)
				col[i][j] = v[i].c >> (24-8*j) & 0xFF;
			else
				col[i][j] = calc11(v[i].c >> (24-8*j) & 0xFF,
					c->srgba >> (24-8*j) & 0xFF);
	}
	for(i = 0; i < 3; i++){
		uv[i] = v[i].uv;
		qs[i] = v[i].q;
	}
	nt = c->ntex;
	if(c->prog){
		nt = 0;
		A = qs[0] > qs[1] ? qs[0] : qs[1];
		if(qs[2] > A)
			A = qs[2];
		for(i = 0; i < 3; i++){
			q0 = c->persp ? qs[i]/A : 1;
			col[i][0] = q0;
			for(k = 0; k < c->nin; k++)
				col[i][c->persp+k] = q0*((float*)pass)[i*4*c->npass + c->in[k]];
		}
	}
	if(nt > 0)
		texvals(&c->t[0], uv, qs, c->persp, col, 4);
	if(nt > 1)
		texvals(&c->t[1], uv2, qs, c->persp, col, 4+Texvary);
	for(k = 0; k < nt; k++)
		if(c->t[k].lod){
			/* qlevel's: ρ^-½·2^-24, up to a ρ of 2^-20 */
			changes(v, k == 0 ? uv : uv2, c->persp, lam);
			for(i = 0; i < 3; i++){
				if(lam[i] < 1.0/(1LL<<40))
					lam[i] = 1.0/(1LL<<40);
				col[i][4+k*Texvary+3] = rroot4(lam[i])/(1<<24);
			}
		}

	/* z's plane, in 24-bit units over pixels */
	A = o;
	zx = zy = 0;
	if(c->zbits){
		dx1 = (x[1] - x[0])/16.0;
		dy1 = (y[1] - y[0])/16.0;
		dx2 = (x[2] - x[0])/16.0;
		dy2 = (y[2] - y[0])/16.0;
		dz1 = ((double)v[1].z - v[0].z)/256;
		dz2 = ((double)v[2].z - v[0].z)/256;
		zx = (dz1*dy2 - dz2*dy1) / (A/256);
		zy = (dx1*dz2 - dx2*dz1) / (A/256);
	}

	if(inside){
		zp[0] = v[0].z/256.0;
		zp[1] = zx;
		zp[2] = zy;
		zp[3] = x[0]/16.0 - 0.5;
		zp[4] = y[0]/16.0 - 0.5;
		for(i = 0; i < 3; i++)
			emit(c, x[i], y[i], col[i], zp);
		return;
	}

	/* clip; the vertices the clipping makes to the grid */
	for(i = 0; i < 3; i++){
		a[i].x = x[i];
		a[i].y = y[i];
		a[i].on = 1<<i | 1<<(i+2)%3;
	}
	n = cliphalf(a, 3, b, 0, 16*c->clip.min.x, 0);
	n = cliphalf(b, n, a, 0, 16*c->clip.max.x, 1);
	n = cliphalf(a, n, b, 1, 16*c->clip.min.y, 0);
	n = cliphalf(b, n, a, 1, 16*c->clip.max.y, 1);
	if(n < 3)
		return;
	for(j = 0; j < n; j++)		/* the new ones */
		if(a[j].on != 3 && a[j].on != 6 && a[j].on != 5)
			snap(&a[j], x, y, c->clip);
	n = uncorner(a, n, o);
	if(n < 3)
		return;
	/* the plane from the polygon's first vertex, near the frame */
	zp[0] = v[0].z/256.0 + zx*(a[0].x - x[0])/16 + zy*(a[0].y - y[0])/16;
	zp[1] = zx;
	zp[2] = zy;
	zp[3] = a[0].x/16 - 0.5;
	zp[4] = a[0].y/16 - 0.5;
	/* a fan */
	for(j = 1; j+1 < n; j++)
		for(k = 0; k < 3; k++){
			q = &a[k == 0 ? 0 : j+k-1];
			/* its colour from its barycentrics */
			for(i = 0; i < 3; i++){
				p = (i+1)%3;
				r = (i+2)%3;
				lam[i] = ((double)(x[r] - x[p])*(q->y - y[p])
					- (double)(y[r] - y[p])*(q->x - x[p]))
					/ A;
			}
			for(r = 0; r < Ncol; r++)
				lc[r] = 0;
			for(i = 0; i < 3; i++)
				for(r = 0; r < Ncol; r++)
					lc[r] += lam[i]*col[i][r];
			emit(c, (vlong)q->x, (vlong)q->y, lc, zp);
		}
}

/*
 * The lists of the call in the slot, for a frame at bus address
 * fb, drawing the tiles that meet dr; and start them: binning, and
 * rendering, which waits for binning's semaphore.
 */
static void
run(Call *c, Rectangle dr, ulong fb, Zcopy *z, ulong mode, int nshader)
{
	uchar *s, *p, *bcl, *bend, *rcl;
	int x, y, tw, th, x0, y0, x1, y1, last, n, first;

	s = v3d.mem + v3d.slot*Slotsize;
	tw = (c->fw + Tile-1)/Tile;
	th = (c->fh + Tile-1)/Tile;

	p = s + Snv;
	p = put8(p, Nvsingle);
	p = put8(p, 12 + 4*c->nvary);
	p = put8(p, 1);
	p = put8(p, c->nvary);
	p = put32(p, bus(s + Sshader));
	p = put32(p, bus(s + Sunif));
	put32(p, bus(s + Sverts));

	/* binning */
	p = bcl = s + Sbcl;
	p = put8(p, Binmode);
	p = put32(p, bus(s + Salloc));
	p = put32(p, Allocsize);
	p = put32(p, bus(s + Stsda));
	p = put8(p, tw);
	p = put8(p, th);
	p = put8(p, Binautotsda);
	p = put8(p, Starttilebin);
	p = put8(p, Listformat);
	p = put8(p, Fmt16index | Fmttriangles);
	p = put8(p, Clipwindow);
	p = put16(p, dr.min.x);
	p = put16(p, dr.min.y);
	p = put16(p, Dx(dr));
	p = put16(p, Dy(dr));
	p = put8(p, Configbits);
	p = put8(p, Cfgfront | Cfgback);
	if(z != nil)
		p = put8(p, (mode&Zalways)<<Cfgzshift
			| (mode&Zwrite ? Cfgzupdate : 0));
	else
		p = put8(p, Zalways<<Cfgzshift);
	p = put8(p, 0);
	p = put8(p, Viewportoff);
	p = put16(p, 0);
	p = put16(p, 0);
	p = put8(p, Nvshader);
	p = put32(p, bus(s + Snv));
	/* the vertex index is 16 bits wide */
	for(first = 0; first < c->nv; first += n){
		n = c->nv - first;
		if(n > 65535/3*3)
			n = 65535/3*3;
		p = put8(p, Vertexarray);
		p = put8(p, Modetriangles);
		p = put32(p, n);
		p = put32(p, first);
	}
	p = put8(p, Incsemaphore);
	p = put8(p, Flush);
	bend = p;

	/*
	 * rendering, as the probes do it (ref/vc4 in draw3d) and Linux's
	 * vc4_rcl.c: a store of nothing first, so that the tile buffer
	 * takes the clear; then for each tile, its loads, which the next
	 * tile coordinates carry out, a branch to its list, and its
	 * stores. The first branch waits for binning's semaphore.
	 */
	p = rcl = s + Srcl;
	p = put8(p, Clearcolours);
	p = put32(p, 0);
	p = put32(p, 0);
	p = put32(p, 0xFFFFFF);
	p = put8(p, 0);
	p = put8(p, Rendermode);
	p = put32(p, fb);
	p = put16(p, c->fw);
	p = put16(p, c->fh);
	p = put16(p, Cfgrgba8888);
	p = put8(p, Tilecoords);
	p = put8(p, 0);
	p = put8(p, 0);
	p = put8(p, Storegeneral);
	p = put16(p, Bufnone);
	p = put32(p, 0);
	x0 = dr.min.x/Tile;
	y0 = dr.min.y/Tile;
	x1 = (dr.max.x + Tile-1)/Tile;
	y1 = (dr.max.y + Tile-1)/Tile;
	first = 1;
	for(y = y0; y < y1; y++)
	for(x = x0; x < x1; x++){
		last = x == x1-1 && y == y1-1;
		p = put8(p, Loadgeneral);
		p = put16(p, Bufcolour | Raster | Rgba8888);
		p = put32(p, fb);
		if(z != nil){
			/*
			 * a second load needs the first carried out, by
			 * a store of nothing that clears nothing
			 */
			p = put8(p, Tilecoords);
			p = put8(p, x);
			p = put8(p, y);
			p = put8(p, Storegeneral);
			p = put16(p, Bufnone | Nocolourclear | Nozsclear
				| Novgclear);
			p = put32(p, 0);
			p = put8(p, Loadgeneral);
			p = put16(p, Bufzs | Lt);
			p = put32(p, bus(z->t));
		}
		p = put8(p, Tilecoords);
		p = put8(p, x);
		p = put8(p, y);
		if(first){
			p = put8(p, Waitsemaphore);
			first = 0;
		}
		p = put8(p, Branchsub);
		p = put32(p, bus(s + Salloc) + (y*tw + x)*32);
		/* colour first, keeping z for its store */
		p = put8(p, Storegeneral);
		p = put16(p, Bufcolour | Raster | Rgba8888
			| (z != nil ? Nozsclear : 0));
		p = put32(p, fb | (last && z == nil ? Eof : 0));
		if(z != nil){
			p = put8(p, Tilecoords);
			p = put8(p, x);
			p = put8(p, y);
			p = put8(p, Storegeneral);
			p = put16(p, Bufzs | Lt);
			p = put32(p, bus(z->t) | (last ? Eof : 0));
		}
	}
	if(p - rcl > Rclsize || bend - bcl > Bclsize)
		panic("v3d: lists too long");

	cachedwbse(bcl, bend - bcl);
	cachedwbse(rcl, p - rcl);
	cachedwbse(s + Sshader, nshader*sizeof(Qinst));
	cachedwbse(s + Sunif, Maxunif*4);
	cachedwbse(s + Snv, 16);
	cachedwbse(s + Sverts, c->v - (s + Sverts));
	R(L2CACTL) = 1<<2;
	R(SLCACTL) = 0x0F0F0F0F;
	R(BFC) = 1;
	R(RFC) = 1;
	v3d.counted = 0;
	v3d.t0ns = fastticks2ns(fastticks(nil));
	R(BPOA) = bus(s + Sover);
	R(BPOS) = Oversize;
	coherence();
	R(CT0CA) = bus(bcl);
	R(CT0EA) = bus(bend);
	R(CT1CA) = bus(rcl);
	R(CT1EA) = bus(p);
	v3d.last.w = c->fw;
	v3d.last.h = c->fh;
	v3d.last.dr = dr;
	v3d.last.nv = c->nv;
	v3d.last.nvary = c->nvary;
	v3d.last.ntex = c->ntex;
	v3d.last.nshader = nshader;
	v3d.last.z = z != nil ? z->bits : 0;
	v3d.busy = 1;
	v3d.t0 = fastticks2us(fastticks(nil));
	v3d.slot = (v3d.slot + 1) % Nslot;
	v3d.seq++;
	memsyncall = 1;
}

/* the rows of c's frame at fb that a call on dr loads and stores */
static void
v3drows(Call *c, uchar *fb, Rectangle dr)
{
	v3d.rows = fb + (ulong)(dr.min.y/Tile*Tile)*c->fw*4;
	v3d.nrows = (ulong)((dr.max.y + Tile-1)/Tile*Tile
		- dr.min.y/Tile*Tile)*c->fw*4;
	if(v3d.rows + v3d.nrows > fb + (ulong)c->fw*c->fh*4)
		v3d.nrows = fb + (ulong)c->fw*c->fh*4 - v3d.rows;
}

/* the discard rule (§4): what memdraw would drop under SoverD */
static int
discards(Vertex *v, int n, ulong srgba)
{
	int i;

	if((srgba & 0xFF) == 0)
		return 1;
	for(i = 0; i < n; i++)
		if((v[i].c & 0xFF) == 0)
			return 1;
	return 0;
}

/*
 * One axis of a texture: the source's r is [r0, r1) there and its
 * clipr [c0, c1); the triangles reach [u0, u1). Moves r0, r1 to what
 * the shader reads and returns what is past them, or -1 if it cannot.
 */
static int
axis(int repl, int clamped, int *r0, int *r1, int c0, int c1, vlong u0, vlong u1)
{
	if(clamped)
		return *r0 >= c0 && *r1 <= c1 ? Aclamp : -1;
	if(repl)
		return pow2(*r1 - *r0) && u0 >= c0 && u1 <= c1 ? Awrap : -1;
	if(*r0 < c0)
		*r0 = c0;
	if(*r1 > c1)
		*r1 = c1;
	return *r0 < *r1 ? Azero : -1;
}

/*
 * The texels of a source read at sp by the triangles' u, v (their
 * second if second): columns [b[0], b[1]), rows [b[2], b[3]), with
 * one more each way for bilinear
 */
static void
reach(vlong *b, Point sp, Memtriparam *p, int second)
{
	Point uv;
	vlong u, v;
	int i;

	b[0] = b[2] = 1LL<<40;
	b[1] = b[3] = -(1LL<<40);
	for(i = 0; i < p->n; i++){
		uv = second ? p->uv2[i] : p->v[i].uv;
		u = (vlong)sp.x + (uv.x>>16);
		v = (vlong)sp.y + (uv.y>>16);
		if(u-2 < b[0]) b[0] = u-2;
		if(u+2 > b[1]) b[1] = u+2;
		if(v-2 < b[2]) b[2] = v-2;
		if(v+2 > b[3]) b[3] = v+2;
	}
}

/*
 * s, read at sp as how says by the triangles' u, v (their second if
 * second), as t: 32 bits a texel, and where it repeats a power of 2
 * wide or high, every texel reached inside clipr. 0 if it is not
 * such a texture.
 */
static int
texture(Mtex *t, Memimage *s, Point sp, ulong how, Memtriparam *p, int second)
{
	Rectangle k;
	vlong b[4];
	int repl;

	if(s->chan != ARGB32 && s->chan != XRGB32 && s->chan != RGBA32)
		return 0;
	if(p->code != nil){
		b[0] = b[2] = -Far;
		b[1] = b[3] = Far;
	}else
		reach(b, sp, p, second);
	k = s->r;
	repl = (s->flags&Frepl) != 0;
	t->pastu = axis(repl, (how&Gclampu) != 0, &k.min.x, &k.max.x,
		s->clipr.min.x, s->clipr.max.x, b[0], b[1]);
	t->pastv = axis(repl, (how&Gclampv) != 0, &k.min.y, &k.max.y,
		s->clipr.min.y, s->clipr.max.y, b[2], b[3]);
	if(t->pastu < 0 || t->pastv < 0)
		return 0;
	t->i = s;
	t->b = byteaddr(s, k.min);
	if(!inram(t->b, Dy(k)*s->width*4))
		return 0;
	t->smooth = (how&Gsmooth) != 0;
	t->ts = subpt(sp, k.min);
	t->tw = Dx(k);
	t->th = Dy(k);
	return 1;
}

/* t is to be read from its levels; 0 if they are too large */
static int
mipplace(Mtex *t, Memmips *mm)
{
	t->mip = mm;
	t->i = mm->i;
	t->b = byteaddr(t->i, ZP);
	return (ulong)t->th*t->i->width*4 < 1<<24
		&& inram(t->b, Dy(t->i->r)*t->i->width*4);
}

/* t's uniforms, as qtex reads them; returns where the next go */
static u32int*
texunif(u32int *u, Mtex *t)
{
	u32int row, x;

	row = t->i->width*4;
	if(t->lod){
		*u++ = t->lod;
		*u++ = t->tw - 1;
		*u++ = t->th - 1;
		*u++ = row;
		x = t->lod > 1 ? t->mip->level[2].min.x*4 : 0;
		*u++ = 2*t->th*row;
		*u++ = bus(t->b) + (t->th + t->th/2)*row + x;
		*u++ = t->th*row;
		*u++ = bus(t->b);
	}else{
		*u++ = t->tw - 1;
		*u++ = t->th - 1;
		*u++ = row;
		*u++ = bus(t->b);
	}
	*u++ = t->i->chan == XRGB32 ? 0xFF000000 : 0;
	if(t->smooth){
		*u++ = 255;
		*u++ = 0x45800000;	/* 4096.0 */
		*u++ = 4096;
		*u++ = 1<<19;
	}
	return u;
}

/* v3dtri's refusal, kept for vgactl */
static int
nogo(char *why)
{
	v3d.nogo = why;
	v3d.nrefused++;
	return gpuleft(why);
}

/*
 * The shader of a program's pixel part (drawprog(6)), from
 * libmemdraw's list of operations on one number a pixel
 * (progscalar.c). Its values are in ra4 on, then rb22 on, then rb10
 * on; ra0-ra3 and rb0-rb9 are a sample's, rb19 has 1/q, and rb21 is
 * 0 once kil dropped the pixel. An operation takes its operands
 * into r0-r2 first. The uniforms are in the order they are read.
 */
typedef struct Pc Pc;
struct Pc
{
	Qinst	*q;
	int	last;	/* the register file write of the instruction before */
	Memtriparam	*p;
	Progscalar	*s;
	Call	*c;
	u32int	*u;	/* where the next uniform goes */
	float	src[Maxsrc][4];
};

static Qinst	progq[Maxshader];
static u32int	progunif[Maxunif];

/* an ALU operation, after the gap a register file write needs */
static void
pop(Pc *c, int mul, int op, int d, int a, int b)
{
	if(c->last != 0 && (a == c->last || b == c->last))
		*c->q++ = qnop(Signone);
	*c->q++ = qop(mul, op, d, a, b);
	c->last = d & 0x300 ? d : 0;
}

#define	PADD(op, d, a, b)	pop(c, 0, op, d, a, b)
#define	PMUL(op, d, a, b)	pop(c, 1, op, d, a, b)
#define	PMOV(d, a)	pop(c, 0, Opor, d, a, a)

/* the last operation sets the flags; or is done only where they are negative */
static void
pflags(Pc *c)
{
	c->q[-1].hi |= Sf;
}

static void
pneg(Pc *c)
{
	c->q[-1].hi = (c->q[-1].hi & ~(7<<17)) | Condns<<17;
}

static int
preg(int n)
{
	if(n < 28)
		return Fa+4+n;
	if(n < 38)
		return Fb+22+n-28;
	return Fb+10+n-38;
}

/* accumulator r = a uniform */
static void
punif(Pc *c, int r, u32int v)
{
	PMOV(32+r, Unif);
	*c->u++ = v;
}

static void
punif1(Pc *c, int r, float f)
{
	u32int w;

	memmove(&w, &f, sizeof w);
	punif(c, r, w);
}

/* accumulator r = operand a */
static void
parg(Pc *c, int r, Sarg a)
{
	if(a.file == Suni){
		punif(c, r, _progunival(c->p->code, c->s, a.n, c->src, c->p->arg) ^ (u32int)a.neg<<31);
		return;
	}
	PMOV(32+r, preg(a.n));
	if(a.neg)
		PADD(Opfsub, 32+r, Imm+0, r);
}

/*
 * r2 = how much accumulator a (r0 or r1) changes to the next pixel
 * of the block, across for n 1 and down for n 2; r3 goes
 */
static void
pchange(Pc *c, int a, int n)
{
	PMUL(Opv8min, Wr2, a, a);	/* from the one after */
	c->q[-1].hi = c->q[-1].hi & ~(0xFU<<28) | (u32int)Sigsmallimm<<28;
	c->q[-1].lo = c->q[-1].lo & ~(0x3F<<12) | (Imrot+16-n)<<12;
	PMUL(Opv8min, Wr3, a, a);	/* from the one before */
	c->q[-1].hi = c->q[-1].hi & ~(0xFU<<28) | (u32int)Sigsmallimm<<28;
	c->q[-1].lo = c->q[-1].lo & ~(0x3F<<12) | (Imrot+n)<<12;
	PADD(Opfsub, Wr2, 2, a);
	PADD(Opfsub, Wr3, a, 3);
	PADD(Opand, Wnop, Fa+Relem, Imm+n);
	pflags(c);
	PMOV(Wr2, 3);
	c->q[-1].hi = (c->q[-1].hi & ~(7<<17)) | Condzc<<17;
}

/* r4 = special function w of r0 */
static void
psfu(Pc *c, int w)
{
	PMOV(w, 0);
	*c->q++ = qnop(Signone);
	*c->q++ = qnop(Signone);
}

/* r0 = byte sh/8 of the texel in ra k */
static void
pchan(Pc *c, int k, int sh)
{
	PMOV(Wr0, Fa+k);
	if(sh)
		PADD(Opshr, Wr0, 0, sh == 24 ? Imm+Im24 : Imm+sh);
	PADD(Opand, Wr0, 0, Fb+7);
	PADD(Opitof, Wr0, 0, 0);
}

/* r2 = the level that how u, v in r0, r1 change in the block asks for */
static void
psteps(Pc *c, Mtex *t)
{
	int i;

	for(i = 0; i < 2; i++){
		pchange(c, 0, 1+i);
		PMUL(Opfmul, Wr2, 2, 2);
		PMOV(Fb+8, 2);
		pchange(c, 1, 1+i);
		PMUL(Opfmul, Wr2, 2, 2);
		PADD(Opfadd, Fb+i, 2, Fb+8);
	}
	PMOV(Wr3, Fb+1);
	PADD(Opfmax, Wr2, 3, Fb+0);
	/* 2·4^k's bits less 1 are 63+k in the top byte */
	PADD(Opadd, Wr2, 2, Imm+Imneg1);
	PADD(Opmax, Wr2, 2, Imm+0);
	PADD(Opshr, Wr2, 2, Imm+Im24);
	punif(c, 3, 63);
	PADD(Opsub, Wr2, 2, 3);
	PADD(Opmax, Wr2, 2, Imm+0);
	punif(c, 3, t->lod);
	PADD(Opmin, Wr2, 2, 3);	/* k */
}

/*
 * psample's place in the level for the pixel (protocol.md §10.3), as
 * qlevel, but from how u, v in r0, r1 change in the block: the least
 * k with ρ² ≤ 2·4^k. They become the level's own, and rb2, rb3 and
 * rb5 its width and height less 1 and its first texel. With lod
 * z in r2 gives it (§10.4): the least k with z - ½ ≤ k.
 */
static void
plevel(Pc *c, Mtex *t, int lod)
{
	u32int row;

	row = t->i->width*4;
	if(lod){
		PADD(Opfsub, Wr2, Imm+Imhalf, 2);
		PADD(Opfmin, Wr2, 2, Imm+0);	/* 0 for a NaN, which is the largest here */
		PADD(Opfsub, Wr2, Imm+0, 2);
		punif1(c, 3, t->lod);
		PADD(Opfmin, Wr2, 2, 3);
		PMOV(Fb+8, 2);
		PADD(Opftoi, Wr3, 2, 2);
		PADD(Opitof, Wr2, 3, 3);
		PADD(Opfsub, Wnop, 2, Fb+8);
		pflags(c);
		PADD(Opadd, Wr3, 3, Imm+Im1);
		pneg(c);
		PMOV(Wr2, 3);
	}else
		psteps(c, t);
	PADD(Opshl, Wr3, 2, Imm+23);
	PADD(Opsub, Wr3, Imm+Imf1, 3);	/* 2^-k */
	PMUL(Opfmul, Wr0, 0, 3);
	PMUL(Opfmul, Wr1, 1, 3);
	punif(c, 3, t->tw - 1);
	PADD(Opshr, Fb+2, 3, 2);
	punif(c, 3, t->th - 1);
	PADD(Opshr, Fb+3, 3, 2);
	/* from level 2 on; below that, k times level 0's bytes */
	punif(c, 3, 2*t->th*row);
	PADD(Opshr, Wr3, 3, 2);
	PMOV(Fb+8, 3);
	punif(c, 3, bus(t->b) + (t->th + t->th/2)*row + (t->lod > 1 ? t->mip->level[2].min.x*4 : 0));
	PADD(Opsub, Fb+5, 3, Fb+8);
	punif(c, 3, t->th*row);
	PMUL(Opmul24, Fb+8, 2, 3);
	punif(c, 3, bus(t->b));
	PADD(Opsub, Wnop, 2, Imm+Im2);
	pflags(c);
	PADD(Opadd, Fb+5, 3, Fb+8);
	pneg(c);
}

/*
 * the sample of t at u, v in r0, r1, from its corner in texels, and
 * with lod from the level of r2; into value d and the three after
 */
static void
psample(Pc *c, Mtex *t, int d, int lod)
{
	static int shift[4] = {16, 8, 0, 24};	/* of r g b a */
	int i, k, zero, sh;

	zero = t->pastu == Azero || t->pastv == Azero;
	if(t->mip != nil)
		plevel(c, t, lod);
	else{
		punif(c, 2, t->tw - 1);
		PMOV(Fb+2, 2);
		punif(c, 2, t->th - 1);
		PMOV(Fb+3, 2);
		punif(c, 2, bus(t->b));
		PMOV(Fb+5, 2);
	}
	punif(c, 2, t->i->width*4);
	PMOV(Fb+4, 2);
	punif(c, 2, t->i->chan == XRGB32 ? 0xFF000000 : 0);
	PMOV(Fb+6, 2);

	/* the texel's column and row, rb8 and rb9, and how far in it is, rb0 and rb1 */
	for(i = 0; i < 2; i++){
		if(t->smooth)
			PADD(Opfsub, 32+i, i, Imm+Imhalf);
		PADD(Opftoi, Wr2, i, i);
		PADD(Opitof, Wr3, 2, 2);
		PADD(Opfsub, Wr3, i, 3);
		pflags(c);
		PADD(Opadd, Wr2, 2, Imm+Imneg1);
		pneg(c);
		PADD(Opfadd, Wr3, 3, Imm+Imf1);
		pneg(c);
		PMOV(Fb+8+i, 2);
		PMOV(Fb+i, 3);
	}
	for(k = 0; k < (t->smooth ? 4 : 1); k++){
		PMOV(Wr0, Fb+8);
		if(k & 1)
			PADD(Opadd, Wr0, 0, Imm+Im1);
		PMOV(Wr1, Fb+9);
		if(k & 2)
			PADD(Opadd, Wr1, 1, Imm+Im1);
		if(zero){
			/* rb7 negative: it is outside */
			c->q = qoutside(c->q, t->pastu, 0, 2, 2, Wr2);
			c->q = qoutside(c->q, t->pastv, 1, 3, 3, Wr3);
			PADD(Opor, Fb+7, 2, 3);
		}
		c->q = qinside(c->q, t->pastu, 0, 2);
		c->q = qinside(c->q, t->pastv, 1, 3);
		PMUL(Opmul24, Wr1, 1, Fb+4);
		PADD(Opshl, Wr0, 0, Imm+Im2);
		PADD(Opadd, Wr0, 0, 1);
		PADD(Opadd, Wtmu0s, 0, Fb+5);
		*c->q++ = qnop(Sigloadtmu0);
		if(t->i->chan == RGBA32)
			PADD(Opror, Wr2, 4, Imm+Im8);
		else
			PADD(Opor, Wr2, 4, Fb+6);
		if(zero){
			PMOV(Wnop, Fb+7);
			pflags(c);
			PMOV(Wr2, Imm+0);
			pneg(c);
		}
		PMOV(Fa+k, 2);
	}
	punif(c, 2, 255);
	PMOV(Fb+7, 2);
	for(i = 0; i < 4; i++){
		sh = shift[i];
		pchan(c, 0, sh);
		if(t->smooth){
			PMOV(Wr1, 0);
			pchan(c, 1, sh);
			PADD(Opfsub, Wr0, 0, 1);
			PMUL(Opfmul, Wr0, 0, Fb+0);
			PADD(Opfadd, Wr1, 1, 0);
			pchan(c, 2, sh);
			PMOV(Wr2, 0);
			pchan(c, 3, sh);
			PADD(Opfsub, Wr0, 0, 2);
			PMUL(Opfmul, Wr0, 0, Fb+0);
			PADD(Opfadd, Wr0, 0, 2);
			PADD(Opfsub, Wr0, 0, 1);
			PMUL(Opfmul, Wr0, 0, Fb+1);
			PADD(Opfadd, Wr0, 0, 1);
		}
		punif1(c, 1, 1.0/255);
		PMUL(Opfmul, preg(d+i), 0, 1);
	}
}

/* 0 for what the engine has no room for */
static int
poperation(Pc *c, Sop *o)
{
	int d;

	d = preg(o->d);
	switch(o->op){
	case Oin:
		if(c->c->nin == Maxhwvary)
			return 0;
		PMOV(Wr0, Vary);
		PADD(Opfadd, Wr0, 0, 5);
		if(c->c->persp)
			PMUL(Opfmul, d, 0, Fb+19);
		else
			PMOV(d, 0);
		c->c->in[c->c->nin++] = o->n;
		return 1;
	}
	parg(c, 0, o->s[0]);
	if(o->s[1].file != Snone)
		parg(c, 1, o->s[1]);
	switch(o->op){
	case Oddx:
	case Oddy:
		pchange(c, 0, o->op == Oddx ? 1 : 2);
		PMOV(d, 2);
		break;
	case Oadd:
		PADD(Opfadd, d, 0, 1);
		break;
	case Omul:
		PMUL(Opfmul, d, 0, 1);
		break;
	case Omad:
		PMUL(Opfmul, Wr0, 0, 1);
		parg(c, 1, o->s[2]);
		PADD(Opfadd, d, 0, 1);
		break;
	case Omin:
		PADD(Opfmin, d, 0, 1);
		break;
	case Omax:
		PADD(Opfmax, d, 0, 1);
		break;
	case Ocmp:
		parg(c, 2, o->s[2]);
		PADD(Opfadd, Wnop, 0, Imm+0);	/* -0 is not below 0 */
		pflags(c);
		PMOV(Wr2, 1);
		pneg(c);
		PMOV(d, 2);
		break;
	case Oflr:
	case Ofrc:
		PADD(Opftoi, Wr1, 0, 0);
		PADD(Opitof, Wr1, 1, 1);
		PADD(Opfsub, Wr0, 0, 1);
		pflags(c);
		if(o->op == Oflr){
			PADD(Opfsub, Wr1, 1, Imm+Imf1);
			pneg(c);
			PMOV(d, 1);
		}else{
			PADD(Opfadd, Wr0, 0, Imm+Imf1);
			pneg(c);
			PMOV(d, 0);
		}
		break;
	case Orcp:
		/* the engine's is rough: a Newton step, r·(2 - a·r) */
		psfu(c, Wsfurecip);
		PMUL(Opfmul, Wr1, 0, 4);
		PADD(Opfsub, Wr1, Imm+Imf2, 1);
		PMUL(Opfmul, d, 1, 4);
		break;
	case Orsq:
		/* r·(1.5 - a·r²/2) */
		psfu(c, Wsfursqrt);
		PMUL(Opfmul, Wr1, 4, 4);
		PMUL(Opfmul, Wr1, 1, 0);
		PMUL(Opfmul, Wr1, 1, Imm+Imhalf);
		punif1(c, 2, 1.5);
		PADD(Opfsub, Wr1, 2, 1);
		PMUL(Opfmul, d, 1, 4);
		break;
	case Olg2:
		psfu(c, Wsfulog);
		PMOV(d, 4);
		break;
	case Oex2:
		psfu(c, Wsfuexp);
		PMOV(d, 4);
		break;
	case Okil:
		PADD(Opfadd, Wnop, 0, Imm+0);
		pflags(c);
		PMOV(Fb+21, Imm+0);
		pneg(c);
		break;
	case Otex:
		psample(c, &c->c->t[o->n], o->d, 0);
		break;
	case Otxl:
		parg(c, 2, o->s[2]);
		psample(c, &c->c->t[o->n], o->d, 1);
		break;
	}
	return 1;
}

/*
 * p->code's shader in progq and its uniforms in progunif; its length,
 * or 0. c->in tells what it takes from a vertex.
 */
static int
mkprogshader(Call *c0, Memtriparam *p, int zbits, int blend, int *nunif)
{
	static Pc pc;
	static int channel[4] = {2, 1, 0, 3};	/* of a pixel word's bytes */
	Pc *c;
	Mtex *t;
	int i, n, kil;

	c = &pc;
	c->q = progq;
	c->u = progunif;
	c->last = 0;
	c->p = p;
	c->c = c0;
	c0->nin = 0;
	for(i = 0; i < c0->ntex; i++){
		t = &c0->t[i];
		c->src[i][0] = t->ts.x;
		c->src[i][1] = t->ts.y;
		c->src[i][2] = c->src[i][3] = 1;	/* psample takes texels */
	}
	if((c->s = _progscalar(p->code, 0, Maxunif, Maxunif)) == nil)
		return 0;
	n = 0;
	if(c->s->nreg > 28+10+9)
		goto out;
	kil = 0;
	for(i = 0; i < c->s->n; i++)
		if(c->s->o[i].op == Okil)
			kil = 1;
	if(kil)
		PMOV(Fb+21, Imm+Im1);
	if(c0->persp){
		PMOV(Wr0, Vary);
		PADD(Opfadd, Wr0, 0, 5);
		psfu(c, Wsfurecip);
		PMUL(Opfmul, Wr1, 0, 4);
		PADD(Opfsub, Wr1, Imm+Imf2, 1);
		PMUL(Opfmul, Fb+19, 1, 4);
	}
	for(i = 0; i < c->s->n; i++){
		/* room for the longest, a smooth sample, and for the end */
		if(c->q > progq + Maxshader - 400 || c->u > progunif + Maxunif - 32)
			goto out;
		if(!poperation(c, &c->s->o[i]))
			goto out;
	}
	if(c0->nin + c0->persp + (zbits != 0 ? 5 : 0) > Maxhwvary)
		goto out;
	for(i = 0; i < 4; i++){
		parg(c, 0, c->s->out[channel[i]]);
		PADD(Opfmax, Wr0, 0, Imm+0);
		PADD(Opfmin, Wr0, 0, Imm+Imf1);
		punif1(c, 1, 255);
		PMUL(Opfmul, Wr0, 0, 1);
		PADD(Opfadd, Wr0, 0, Imm+Imhalf);
		PADD(Opftoi, Fa+1, 0, 0);
		c->q[-1].hi |= (Pack8a+i)<<20;
	}
	if(kil){
		PMOV(Wnop, Fb+21);	/* Z where it is dropped */
		pflags(c);
	}
	if(blend){
		*c->u++ = 255;
		*c->u++ = 128;
	}
	n = mkend(c->q, zbits, blend, kil) - progq;
	*nunif = c->u - progunif;
out:
	free(c->s);
	return n;
}

static int
v3dtri(Memtriparam *p, Rectangle r, Point zoff)
{
	Memimage *dst, *zb, *src, *im;
	Memmips *mm;
	Zcopy *z;
	uchar *s, *fb, *vend;
	Rectangle dr;
	static Call c;		/* off the kernel stack */
	static Qinst fixq[Maxshader];
	Qinst *q;
	u32int w, fixunif[32], *unif, *u;
	ulong fbb;
	vlong b[4];
	int i, j, n, blend, opaque, mulc, started;

	dst = p->dst;
	zb = p->zbuf;
	src = p->src;
	if(dq.n != 0)
		dqflush();	/* queued draws come first */
	if(p->code != nil && p->code->nsrc > Maxsrc
	|| p->code == nil && p->prog != 0 && p->prog != Pmul)
		return nogo("program");
	if(p->op != S && p->op != SoverD)
		return nogo("drawop");
	if(p->mode & Gstencil)
		return nogo("stencil");
	if(dst->flags&Fbuf || zb != nil && !(zb->flags&Fbuf))
		return nogo("dst");
	if(dst->chan != XRGB32 && dst->chan != ARGB32)
		return nogo("dst");
	n = p->code != nil ? p->code->nsrc : 1+p->nmore;
	for(i = 0; i < n; i++){
		im = i == 0 ? src : p->more[i-1].i;
		if(im->data == dst->data || im->flags&Fbuf)
			return nogo("src");
	}
	if(!memapart(dst->data))
		return nogo("dst");
	if(!rectclip(&r, p->r))
		return 1;
	memset(&c, 0, sizeof c);
	c.srgba = 0xFFFFFFFF;
	if(p->code != nil){
		for(i = 0; i < n; i++){
			mm = i == 0 ? p->mip : p->more[i-1].mip;
			im = i == 0 ? src : p->more[i-1].i;
			if(!texture(&c.t[i], im, ZP, i == 0 ? p->mode : p->more[i-1].how, p, 0))
				return nogo("src");
			if(mm != nil){
				/* one that isn't square goes on, 1 wide or high */
				if(!pow2(c.t[i].tw) || c.t[i].tw != c.t[i].th)
					return nogo("src");
				for(j = 0; 2<<j <= c.t[i].tw; j++)
					;
				c.t[i].lod = j;
				if(!mipplace(&c.t[i], mm))
					return nogo("size");
			}
			if(c.t[i].i->data->hw != nil)
				memsync(c.t[i].i, c.t[i].i->r, Mread);
		}
		c.ntex = n;
		c.prog = 1;
		c.npass = p->code->npass;
		for(i = 1; i < p->n; i++)
			if(p->v[i].q != p->v[0].q)
				c.persp = 1;
	}else if(p->prog == Pmul || !(src->flags&Frepl) || Dx(src->r) != 1 || Dy(src->r) != 1){
		if(!texture(&c.t[0], src, p->sp, p->mode, p, 0))
			return nogo("src");
		c.ntex = 1;
		if(p->prog == Pmul){
			if(!texture(&c.t[1], p->more[0].i, p->more[0].sp, p->more[0].how, p, 1))
				return nogo("src");
			c.ntex = 2;
		}
		for(i = 1; i < p->n; i++)
			if(p->v[i].q != p->v[0].q)
				c.persp = 1;
		for(i = 0; i < c.ntex; i++){
			mm = i == 0 ? p->mip : p->more[i-1].mip;
			if(mm == nil)
				continue;
			c.t[i].lod = levels(p, i, c.persp, c.t[i].tw, c.t[i].th);
			if(c.t[i].lod < 0)
				return nogo("src");
			if(c.t[i].lod > 0 && !mipplace(&c.t[i], mm))
				return nogo("size");
		}
		for(i = 0; i < c.ntex; i++)
			if(c.t[i].i->data->hw != nil)
				memsync(c.t[i].i, c.t[i].i->r, Mread);
	}else{
		/* one colour, unless clipr cuts it off somewhere */
		reach(b, p->sp, p, 0);
		if(b[0] < src->clipr.min.x || b[1] > src->clipr.max.x
		|| b[2] < src->clipr.min.y || b[3] > src->clipr.max.y)
			return nogo("src");
		/* the GPU does not draw on it: no need to wait */
		if(src->data->hw != nil)
			memsync(src, src->r, Mread);
		c.srgba = _imgtorgba(src, _pixelbits(src, src->r.min));
		if(c.srgba == 0 && p->op == SoverD)
			return 1;	/* every fragment 0, discarded */
	}

	/* the frame: dst's rows, from its first pixel */
	c.o = dst->r.min;
	c.fw = dst->width;	/* 32-bit pixels, a word each */
	c.fh = Dy(dst->r);
	if(c.fw > Maxframe || c.fh > Maxframe)
		return nogo("size");
	/*
	 * raster rows are the frame's width rounded to a micro-tile, 4
	 * pixels: other widths come out sheared, and run past the image
	 */
	if(c.fw % 4 != 0)
		return nogo("size");
	fb = byteaddr(dst, c.o);
	/* in RAM, or the screen */
	fbb = inram(fb, (ulong)c.fw*c.fh*4) ? bus(fb)
		: fbbus(fb, (ulong)c.fw*c.fh*4);
	if(fbb == 0 || ((uintptr)fb & 15) != 0)
		return nogo("memory");
	/* the GPU writes the whole frame: inside dst's own block */
	if(dst->data->allocd && dst->data->base != nil
	&& fb + (ulong)c.fw*c.fh*4 > (uchar*)dst->data->base
		+ poolmsize(imagmem, dst->data->base))
		return nogo("memory");
	dr = rectsubpt(r, c.o);
	if(!rectclip(&dr, Rect(0, 0, c.fw, c.fh)))
		return 1;
	c.clip = insetrect(dr, -Margin);

	z = nil;
	if(zb != nil){
		if((z = getz(zb, addpt(c.o, zoff), c.fw, c.fh)) == nil)
			return nogo("depth");
		if(z->state == Zcpu){
			gpuidle();
			zupload(zb, z);
			z->state = Zsame;
		}
		c.zbits = z->bits;
	}

	c.gouraud = 0;
	if(c.prog){
		q = progq;
		unif = progunif;
		if((n = mkprogshader(&c, p, c.zbits, p->op == SoverD, &i)) == 0)
			return nogo("program");
		u = unif + i;
		c.nvary = c.persp + c.nin + (c.zbits ? 5 : 0);
		for(i = 0; i < c.ntex; i++)
			cachedwbse(byteaddr(c.t[i].i, c.t[i].i->r.min), Dy(c.t[i].i->r)*c.t[i].i->width*4);
		goto draw;
	}
	for(i = 1; i < p->n; i++)
		if(p->v[i].c != p->v[0].c){
			c.gouraud = 1;
			break;
		}
	c.nvary = (c.gouraud ? 4 : 0) + c.ntex*(2 + c.persp)
		+ (c.zbits ? 5 : 0);
	for(i = 0; i < c.ntex; i++)
		c.nvary += c.t[i].lod != 0;
	opaque = (c.srgba & 0xFF) == 0xFF;
	for(i = 0; i < c.ntex; i++)
		if(c.t[i].i->chan != XRGB32 || c.t[i].pastu == Azero || c.t[i].pastv == Azero)
			opaque = 0;
	for(i = 0; opaque && i < p->n; i++)
		if((p->v[i].c & 0xFF) != 0xFF)
			opaque = 0;
	blend = p->op == SoverD && !opaque;
	w = 0;
	if(!c.gouraud)
		for(j = 0; j < 4; j++)
			w |= calc11(p->v[0].c >> (24-8*j) & 0xFF,
				c.srgba >> (24-8*j) & 0xFF) << 8*obyte[j];
	mulc = c.gouraud || w != 0xFFFFFFFF;
	c.mulsrc = c.gouraud && c.srgba != 0xFFFFFFFF;
	if(c.mulsrc){
		/* the source colour as a pixel word, for the shader */
		w = 0;
		for(j = 0; j < 4; j++)
			w |= (c.srgba >> (24-8*j) & 0xFF) << 8*obyte[j];
	}
	q = fixq;
	unif = fixunif;
	n = mkshader(q, c.gouraud, c.mulsrc, c.t, c.ntex, c.persp, mulc,
		c.zbits, blend);
	if(n > Maxshader)	/* q has overflowed: a bug here */
		panic("v3d: a shader of %d instructions", n);
	u = unif;
	if(!c.gouraud || c.mulsrc)	/* the shader reads it */
		*u++ = w;
	for(i = 0; i < c.ntex; i++){
		u = texunif(u, &c.t[i]);
		/* the texture as it is in RAM */
		cachedwbse(byteaddr(c.t[i].i, c.t[i].i->r.min), Dy(c.t[i].i->r)*c.t[i].i->width*4);
	}
	if(blend){
		*u++ = 255;
		*u++ = 128;
	}

draw:
	if(n > v3d.longest)
		v3d.longest = n;
	/*
	 * In pieces of what a slot's vertices hold, each made while the
	 * GPU draws the one before, or the last call, from the other slot.
	 */
	started = 0;
	for(i = 0; i+3 <= p->n; ){
		s = v3d.mem + v3d.slot*Slotsize;
		memmove(s + Sshader, q, n*sizeof(Qinst));
		for(j = 0; j < u - unif; j++)
			put32(s + Sunif + 4*j, unif[j]);
		c.v = s + Sverts;
		c.nv = 0;
		vend = s + Sverts + Vertsize - 3*(Maxclip-2)*Maxvbytes;
		while(i+3 <= p->n && c.v <= vend){
			tri(&c, &p->v[i], p->uv2 != nil ? &p->uv2[i] : nil,
				c.prog ? p->pass + i*4*c.npass : nil, p->mode);
			i += 3;
		}
		if(c.nv == 0)
			continue;
		gpuidle();
		if(v3d.init <= 0){
			nogo("engine");
			return started;	/* BUG: memdraw draws none of the rest */
		}
		/* the rows the GPU loads and stores, out of the caches */
		v3drows(&c, fb, dr);
		cachedwbinvse(v3d.rows, v3d.nrows);
		run(&c, dr, fbb, z, p->mode, n);
		started = 1;
		v3d.ndrawn++;
		if(z != nil && (p->mode & Zwrite))
			z->state = Zgpu;
	}
	return 1;
}

static int
v3dinit(void)
{
	if(v3d.reg == nil || v3d.mem == nil)
		return -1;
	if((R(IDENT0) & 0xFFFFFF) != 0x443356){
		print("v3d: no 3D engine: IDENT0 %#ux"
			" (gpu_mem too small?)\n", R(IDENT0));
		return -1;
	}
	R(INTDIS) = ~0;
	R(CT0CS) = CTRSTA;
	R(CT1CS) = CTRSTA;
	print("v3d: 3D engine on\n");
	return 1;
}

/*
 * Power off, then on: a V3D that hung, now or under a kernel before a
 * reboot, gets a fresh start, which a control thread's reset is not. 0,
 * or -1 if the firmware does not answer.
 */
static int
v3dstart(void)
{
	v3dpower(0);
	if(v3dpower(1) < 0)
		return -1;
	/*
	 * From a cold start the firmware may leave its clock off:
	 * on, at its highest rate.
	 */
	setclkrate(ClkV3d, 0);
	if((R(IDENT0) & 0xFFFFFF) != 0x443356){
		v3dpower(1);
		setclkrate(ClkV3d, 0);
	}
	return 0;
}

/*
 * After a hang: 1 if the engine is back, else -1, off. It stays off
 * after Maxreset resets, each within Resetgap seconds of the one before.
 */
static int
v3dreset(void)
{
	uvlong t;

	t = fastticks2us(fastticks(nil));
	if(t - v3d.lastreset > Resetgap*1000000ULL)
		v3d.resets = 0;
	v3d.lastreset = t;
	if(++v3d.resets > Maxreset){
		print("v3d: off, after %d resets\n", Maxreset);
		return -1;
	}
	if(v3dstart() < 0){
		print("v3d: off, no answer from the firmware\n");
		return -1;
	}
	return v3dinit();
}

/* the engine, started on first use; 0 if off or not there */
static int
v3don(void)
{
	if(!v3d.hwaccel)	/* echo hwaccel off >/dev/vgactl */
		return 0;
	if(v3d.init == 0){
		v3d.init = -1;	/* its print may draw on the screen */
		v3d.init = v3dinit();
		if(v3d.init > 0){
			memsynchook = v3dsync;
			memfreehook = v3dfreed;
		}
	}else if(v3d.init == Hung && up != nil && islo()){
		v3d.init = -1;
		v3d.init = v3dreset();
	}
	return v3d.init > 0;
}

static int
v3dgo(Memtriparam *p, Rectangle r, Point zoff)
{
	if(!v3don())
		return 0;
	return v3dtri(p, r, zoff);
}

/* a rectangle's two triangles, by corner */
static Point corner[6] = {
	{0, 0}, {1, 0}, {0, 1},
	{1, 0}, {1, 1}, {0, 1},
};

/*
 * An integer's float, without the FPU: the queue may go out with
 * interrupts off.
 */
static u32int
fbits(int n)
{
	u32int sign;
	int e;

	if(n == 0)
		return 0;
	sign = 0;
	if(n < 0){
		sign = 1U<<31;
		n = -n;
	}
	for(e = 23; !(n & (1<<e)); e--)
		;
	return sign | (u32int)(e+127)<<23 | ((u32int)n << (23-e) & 0x7FFFFF);
}

/*
 * The frame of a call on dst: its rows, from its first pixel, as
 * v3dtri lays it out. Its bus address, or 0 if the GPU cannot draw
 * on dst.
 */
static ulong
dqframe(Memimage *dst, Call *c)
{
	uchar *fb;
	ulong fbb;

	if(dst->chan != XRGB32 && dst->chan != ARGB32 || dst->flags&Fbuf
	|| !memapart(dst->data))
		return 0;
	c->o = dst->r.min;
	c->fw = dst->width;
	c->fh = Dy(dst->r);
	if(c->fw > Maxframe || c->fh > Maxframe || c->fw % 4 != 0)
		return 0;
	fb = byteaddr(dst, c->o);
	fbb = inram(fb, (ulong)c->fw*c->fh*4) ? bus(fb)
		: fbbus(fb, (ulong)c->fw*c->fh*4);
	if(fbb == 0 || ((uintptr)fb & 15) != 0)
		return 0;
	if(dst->data->allocd && dst->data->base != nil
	&& fb + (ulong)c->fw*c->fh*4 > (uchar*)dst->data->base
		+ poolmsize(imagmem, dst->data->base))
		return 0;
	return fbb;
}

/* a copy of i for the queue */
static void
dqimage(Memimage *q, Memimage *i)
{
	*q = *i;
	q->clipr = i->r;
	q->layer = nil;
}

/* i has the pixels of q, the queue's copy */
static int
dqsame(Memimage *q, Memimage *i)
{
	return q->data == i->data && q->zero == i->zero
		&& q->width == i->width && q->chan == i->chan
		&& eqrect(q->r, i->r);
}

/*
 * A 'd' through a mask, queued if the GPU can draw it: SoverD of a
 * 1×1 colour through a GREY1 or GREY8 image (a font's cache, an
 * anti-aliased one, a shape's mask), any size.
 */
static int
dqadd(Memdrawparam *par)
{
	Memimage *dst, *src, *mask;
	Call c;
	u32int w;
	int j;

	dst = par->dst;
	src = par->src;
	mask = par->mask;
	if(par->op != SoverD || !(par->state & Simplesrc)
	|| mask->flags&Frepl || mask->chan != GREY1 && mask->chan != GREY8)
		return 0;
	/*
	 * memdraw's chardraw takes no longer for a 1-bit glyph than
	 * queueing it does, however many there are
	 */
	if(mask->chan == GREY1 && Dx(par->r)*Dy(par->r) < Mindraw)
		return 0;
	if(mask->r.min.x < 0 || mask->r.min.y < 0
	|| mask->r.max.x > 4096 || mask->r.max.y > 4096
	|| mask->data == dst->data || mask->data->hw != nil
	|| src->data->hw != nil
	|| !inram(byteaddr(mask, mask->r.min), Dy(mask->r)*mask->width*4))
		return 0;
	if(dq.n == 0 || !dqsame(&dq.dst, dst)){
		if(dqframe(dst, &c) == 0)
			return 0;
	}
	w = 0;
	for(j = 0; j < 4; j++)
		w |= (par->srgba >> (24-8*j) & 0xFF) << 8*obyte[j];
	if(dq.n != 0 && (w != dq.w || dq.n == Maxq
	|| !dqsame(&dq.dst, dst) || !dqsame(&dq.mask, mask)))
		dqflush();
	if(dq.n == 0){
		dqimage(&dq.dst, dst);
		dqimage(&dq.src, src);
		dqimage(&dq.mask, mask);
		dq.w = w;
		dq.bbox = par->r;
	}else
		combinerect(&dq.bbox, par->r);
	dq.e[dq.n].r = par->r;
	dq.e[dq.n].sp = par->sr.min;
	dq.e[dq.n].mp = par->mr.min;
	dq.n++;
	memsyncall = 1;		/* memdraw asks before it touches them */
	return 1;
}

/* the queued draws by memdraw, when the GPU cannot */
static void
dqmemdraw(int n)
{
	int i;

	dq.replay = 1;
	for(i = 0; i < n; i++)
		memimagedraw(&dq.dst, dq.e[i].r, &dq.src, dq.e[i].sp,
			&dq.mask, dq.e[i].mp, SoverD);
	dq.replay = 0;
}

/*
 * Before the screen is shown: the queue goes out, unless the
 * screen is being drawn with interrupts off (screenputs), when
 * the GPU cannot be waited for; the next flush takes it.
 */
static void
dqscreen(void)
{
	if(dq.n != 0 && up != nil && islo())
		dqflush();
}

/* the queued draws to the GPU, as one call */
static void
dqflush(void)
{
	Memimage *dst, *mask;
	Call c;
	Dqent *e;
	Rectangle dr;
	uchar *s, *fb, *p;
	ulong fbb;
	int k, n, w, h, ns;
	static Qinst q[Maxshader];

	n = dq.n;
	if(n == 0)
		return;
	dq.n = 0;	/* memsync from here on does not come back */
	dst = &dq.dst;
	mask = &dq.mask;
	memset(&c, 0, sizeof c);
	if(v3d.init <= 0 || gpuidle() < 0 || (fbb = dqframe(dst, &c)) == 0){
		dqmemdraw(n);
		return;
	}
	dr = rectsubpt(dq.bbox, c.o);
	if(!rectclip(&dr, Rect(0, 0, c.fw, c.fh)))
		return;
	c.nvary = 2;
	ns = mkmaskshader(q, mask->chan == GREY1);
	if(ns > v3d.longest)
		v3d.longest = ns;
	s = v3d.mem + v3d.slot*Slotsize;
	memmove(s + Sshader, q, ns*sizeof(Qinst));
	p = s + Sunif;
	p = put32(p, dq.w);
	p = put32(p, mask->width*4);
	p = put32(p, bus(byteaddr(mask, ZP)));
	p = put32(p, 255);
	put32(p, 128);
	p = s + Sverts;
	for(e = dq.e; e < dq.e + n; e++){
		w = Dx(e->r);
		h = Dy(e->r);
		for(k = 0; k < 6; k++){
			p = put16(p, (e->r.min.x - c.o.x + corner[k].x*w) << 4);
			p = put16(p, (e->r.min.y - c.o.y + corner[k].y*h) << 4);
			p = put32(p, 0x3F000000);	/* z 0.5 */
			p = put32(p, 0x3F800000);	/* 1/w 1.0 */
			p = put32(p, fbits(e->mp.x + corner[k].x*w));
			p = put32(p, fbits(e->mp.y + corner[k].y*h));
		}
	}
	c.v = p;
	c.nv = 6*n;

	/* the rows the GPU loads and stores, out of the caches */
	fb = byteaddr(dst, c.o);
	v3drows(&c, fb, dr);
	cachedwbinvse(v3d.rows, v3d.nrows);
	/* the mask as it is in RAM */
	cachedwbse(byteaddr(mask, mask->r.min), Dy(mask->r)*mask->width*4);
	run(&c, dr, fbb, nil, 0, ns);
	v3d.ndrawn++;
	v3d.ndraws += n;
}

/*
 * 'd' as two triangles of 'T' (draw3d doc/2d.md §4a): SoverD of a
 * 32-bit image with alpha or a translucent 1×1 value through a full
 * mask, Mindraw pixels or more. Exact: the corners are on pixel
 * corners, so no edge goes through a pixel centre; each centre
 * samples a texel centre, half a texel from any edge, nearest; and
 * c is white, so the colour is not multiplied. v3dtri refuses the
 * rest (src the same pixels as dst, chans, sizes) and memdraw
 * draws it.
 */
static int
v3ddraw(Memdrawparam *par)
{
	Memtriparam t;
	Vertex v[6];
	Rectangle r;
	int i, w, h;

	if(!v3d.hwdraw || dq.replay || !v3don())
		return 0;
	/* screenputs and the cursor draw with interrupts off */
	if(up == nil || !islo())
		return 0;
	if(par->dst->flags&Fbuf)
		return par->op == S && par->src->chan == par->dst->chan
			&& (par->state & (Simplesrc|Fullmask)) == (Simplesrc|Fullmask)
			&& zclear(par->dst, par->r, par->sval);
	if(!(par->state & Fullmask))
		return dqadd(par);
	/*
	 * blends only: memdraw's memmove and memset copy and fill
	 * faster than the GPU does on this Pi (draw3d log 2026-12-21)
	 */
	if(par->op != SoverD || !(par->state & Fullmask))
		return 0;
	if(par->state & Simplesrc ? (par->srgba & 0xFF) == 0xFF
	: par->src->chan == XRGB32)
		return 0;
	r = par->r;
	w = Dx(r);
	h = Dy(r);
	if(w*h < Mindraw)
		return 0;
	memset(v, 0, sizeof v);
	for(i = 0; i < 6; i++){
		v[i].xy.x = (r.min.x + corner[i].x*w) << 4;
		v[i].xy.y = (r.min.y + corner[i].y*h) << 4;
		v[i].q = 1U<<31;
		v[i].uv.x = corner[i].x*w << 16;
		v[i].uv.y = corner[i].y*h << 16;
		v[i].c = 0xFFFFFFFF;
	}
	memset(&t, 0, sizeof t);
	t.dst = par->dst;
	t.src = par->src;
	t.sp = par->sr.min;
	t.v = v;
	t.n = 6;
	t.op = par->op;
	t.r = r;
	if(!v3dtri(&t, r, ZP))
		return 0;
	v3d.ndraws++;
	return 1;
}

/* t's n samples as the shader's table, every other word from w */
static void
yuvtable(u32int *w, Memyuvtap *t, int n)
{
	int i;

	for(i = 0; i < n; i++)
		w[2*i] = t[i].i | (t[i].j != t[i].i ? t[i].f : 0)<<16;
	/* pixels beside the picture, which the GPU works out in fours */
	w[-2] = w[0];
	w[2*n] = w[2*(n-1)];
}

/*
 * 'V': one rectangle, shaded by mkyuvshader. 1 if the GPU draws the
 * part clipr of the picture; memdraw's pixels, exactly.
 */
static int
v3dyuv(Memyuvparam *par, Rectangle clipr)
{
	Memimage *im[3];
	Memyuvmatrix *m;
	Memyuvtap *t;
	Call c;
	Rectangle dr;
	uchar *s, *p, *v, *fb;
	u32int *tab;
	ulong fbb;
	int i, k, nx, ny, ns, smooth, black, x0, y0;
	static Qinst q[Maxshader];

	if(!v3d.hwdraw || !v3don() || up == nil || !islo())
		return 0;
	nx = Dx(clipr);
	ny = Dy(clipr);
	if(nx*ny < Mindraw)
		return 0;
	if(dq.n != 0)
		dqflush();	/* queued draws come first */
	memset(&c, 0, sizeof c);
	if((fbb = dqframe(par->dst, &c)) == 0)
		return nogo("dst");
	im[0] = par->y;
	im[1] = par->u;
	im[2] = par->v;
	for(i = 0; i < 3; i++)
		if(Dx(im[i]->r) > 0xFFFF || Dy(im[i]->r) > 0xFFFF
		|| im[i]->data->hw != nil || !inram(byteaddr(im[i], im[i]->r.min),
				(ulong)Dy(im[i]->r)*im[i]->width*4))
			return nogo("src");
	dr = rectsubpt(clipr, c.o);
	if(!rectinrect(dr, Rect(0, 0, c.fw, c.fh)))
		return nogo("dst");
	t = malloc(2*(nx > ny ? nx : ny)*sizeof *t);
	if(t == nil)
		return 0;
	if(gpuidle() < 0){
		free(t);
		return nogo("engine");
	}

	s = v3d.mem + v3d.slot*Slotsize;
	smooth = (par->flags & Ysmooth) != 0;
	ns = mkyuvshader(q, smooth);
	if(ns > Maxshader)
		panic("v3d: a shader of %d instructions", ns);
	if(ns > v3d.longest)
		v3d.longest = ns;
	memmove(s + Sshader, q, ns*sizeof(Qinst));

	/* the tables, a column or row more on each side */
	tab = (u32int*)(s + Sverts + BY2PG);
	_memyuvtaps(par, 0, clipr.min.x, nx, t, t+nx);
	yuvtable(tab+2, t, nx);
	yuvtable(tab+3, t+nx, nx);
	x0 = 2*(dr.min.x - 1);
	_memyuvtaps(par, 1, clipr.min.y, ny, t, t+ny);
	yuvtable(tab + 2*(nx+2) + 2, t, ny);
	yuvtable(tab + 2*(nx+2) + 3, t+ny, ny);
	y0 = 2*(dr.min.y - 1);
	free(t);
	cachedwbse(tab, 2*(nx+2 + ny+2)*sizeof *tab);

	/* the matrix, for samples from 0 with 7 bits of fraction, rounded */
	m = _memyuvmatrix(par->flags);
	black = (m->y0<<7)*m->y - (1<<(Yuvcbits+7-1));
	p = s + Sunif;
	p = put32(p, bus(tab) - 4*x0);
	p = put32(p, bus(tab + 2*(nx+2)) - 4*y0);
	p = put32(p, 0xFFFF);
	p = put32(p, 255);
	p = put32(p, 1<<Yuvwbits);
	for(i = 0; i < 3; i++){
		v = byteaddr(im[i], im[i]->r.min);
		p = put32(p, im[i]->width*4);
		p = put32(p, bus(v));
		/* the plane as it is in RAM */
		cachedwbse(v, Dy(im[i]->r)*im[i]->width*4);
	}
	p = put32(p, m->y);
	p = put32(p, 0xFF000000);
	p = put32(p, m->rv);
	p = put32(p, black + (m->rv<<14));
	p = put32(p, -m->gu);
	p = put32(p, -m->gv);
	p = put32(p, (-m->gu - m->gv<<14) - black);
	p = put32(p, m->bu);
	put32(p, black + (m->bu<<14));

	p = s + Sverts;
	for(k = 0; k < 6; k++){
		p = put16(p, (dr.min.x + corner[k].x*nx) << 4);
		p = put16(p, (dr.min.y + corner[k].y*ny) << 4);
		p = put32(p, 0x3F000000);	/* z 0.5 */
		p = put32(p, 0x3F800000);	/* 1/w 1.0 */
	}
	c.v = p;
	c.nv = 6;

	fb = byteaddr(par->dst, c.o);
	v3drows(&c, fb, dr);
	cachedwbinvse(v3d.rows, v3d.nrows);
	run(&c, dr, fbb, nil, 0, ns);
	v3d.ndrawn++;
	return 1;
}

/* the engine's lines of #v/vgactl, as on a PC */
static char*
v3dstat(char *p, char *e)
{
	return seprint(p, e, "hwaccel %s\nhwdraw %s\n"
		"gpubusy render %llud blit 0 video %llud\n"
		"v3d drawn %lud ('d' %lud, 'V' %lud) refused %lud (the last: %s)\n"
		"v3d longest shader %d\n"
		"v3d clock %lud of %lud Hz, core %lud of %lud\n",
		v3d.hwaccel ? "on" : "off",
		v3d.hwdraw ? "on" : "off",
		v3d.busyns, videodev != nil ? videodev->busy : 0,
		v3d.ndrawn, v3d.ndraws, gpuyuvs, v3d.nrefused,
		v3d.nogo != nil ? v3d.nogo : "none", v3d.longest,
		getclkrate(ClkV3d), getclkmax(ClkV3d),
		getclkrate(ClkV3d-1), getclkmax(ClkV3d-1));
}

/* hwaccel: the GPU at all; hwdraw: 'd' and 'V' on it as well as 'T' */
static int
v3dctl(char *what, char *arg)
{
	int *p;

	if(strcmp(what, "hwaccel") == 0)
		p = &v3d.hwaccel;
	else if(strcmp(what, "hwdraw") == 0)
		p = &v3d.hwdraw;
	else
		return 0;
	if(strcmp(arg, "on") == 0)
		*p = 1;
	else if(strcmp(arg, "off") == 0)
		*p = 0;
	else
		error(Ebadctl);
	return 1;
}

void
v3dlink(void)
{
	v3d.reg = (u32int*)(soc.virtio + V3dregoff);
	if(v3dstart() < 0){
		print("v3d: no answer from the firmware to power it on\n");
		return;
	}
	if((R(IDENT0) & 0xFFFFFF) != 0x443356){
		/* start_cd.elf, which gpu_mem=16 loads, has no V3D */
		print("v3d: no 3D engine: IDENT0 %#ux, clock %lud Hz"
			" (gpu_mem too small?)\n",
			R(IDENT0), getclkrate(ClkV3d));
		return;
	}
	v3d.mem = xspanalloc(Nslot*Slotsize, BY2PG, 0);
	if(v3d.mem == nil){
		print("v3d: no memory\n");
		return;
	}
	memset(v3d.mem, 0, Nslot*Slotsize);
	cachedwbinvse(v3d.mem, Nslot*Slotsize);
	addclock0link(v3dtick, 1);
	gpustat = v3dstat;
	gpuctl = v3dctl;
	gputri = v3dgo;
	gpudraw = v3ddraw;
	gpuyuv = v3dyuv;
	gpuflush = dqscreen;
}
