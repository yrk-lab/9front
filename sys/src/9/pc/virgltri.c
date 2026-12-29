/*
 * Triangles ('T') and video ('V') through virgl, and copies between
 * the images it keeps on the host (protocol §8.2): memsync brings back
 * what memdraw touches. Only src the GPU's sampler can read (§5.3) goes
 * this way.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include "../../libmemdraw/prog.h"
#include "virgl.h"

extern int (*gpudraw)(Memdrawparam*);
extern int gpuleft(char*);
extern int hwaccel;

enum {
	Nimg = 64,	/* images kept on the host */
	Maxbytes = 256*1024*1024,
	Vfloats = 12,	/* pos 4, c 4, uv 2, base 2 */
	Maxv = 4095,	/* vertices a draw, whole triangles */
	Maxcmd = 64*1024,	/* dwords */
	Vmax = 8192,	/* viewport, a power of two */
	Maxpoly = 9,
	Maxgv = 4*Maxpoly,
	Pmax = 3*4096,	/* vertices a batch of lines and polys */
	Nring = 16,	/* draws of Maxv vertices the vertex buffer holds */

	/* what of a program every host can take (OpenGL 3); the rest is memdraw's */
	Maxsrc = 16,
	Maxpass = 15,
	Maxconst = 256,
	Far = 1<<24,	/* where its u, v end */
	Nprog = 32,	/* programs kept as shaders */
};

typedef struct Vimg Vimg;
typedef struct Map Map;
typedef struct Pt2 Pt2;
typedef struct Vprog Vprog;
typedef struct Vsrc Vsrc;

/* an image kept on the host: texel (0, 0) is r.min */
struct Vimg
{
	Memdata	*md;
	int	res;
	int	fmt, bpp;
	Rectangle	r;
	int	zero, width;	/* of the Memimage it was made for */
	int	screen;	/* the scanout's resource; gen is its generation */
	int	gen;
	int	surf;
	int	view;
	int	viewkind;	/* Talpha, Tnoalpha or Tdepth */
	int	mip;	/* of a Memmips' image: its levels as a texture, */
	int	mipview;
	int	mipold;	/* not yet copied there */
	Rectangle	cpu;	/* the CPU's copy is newer here */
	Rectangle	gpu;	/* the host's copy is newer here */
	Rectangle	valid;	/* ... except here, read back */
	ulong	used;
	int	inuse;	/* in the call being drawn */
};

struct Map
{
	vlong	ox, oy;	/* the texture's origin, 28.4 */
	Rectangle	clip;	/* the area and a pixel round it, from the origin */
	int	vx, vy, v;	/* viewport */
	int	repl;
	int	bx, by;	/* sp - src->r.min */
	int	tw, th;
	int	z16;	/* Z16: depth k/(2^16-1), k = z>>16 (arith/virtio §4) */
	int	prog;	/* a program's pixel part draws it */
	int	npass;	/* its passed-on values, in fours */
	int	nf;	/* floats in a vertex */
};

struct Pt2
{
	double	x, y;
};

/* the pixel part of a program as a shader: the same for all with the same words */
struct Vprog
{
	u32int	*w;	/* those of the instructions */
	int	n;
	int	npass, nsrc, narg, nkonst;
	ulong	mips;	/* the sources that have levels, by bits */
	int	fs;
	ulong	used;
};

/* a source as the host samples it */
struct Vsrc
{
	Memimage	*i;
	ulong	how;
	Memmips	*mip;
	Vimg	*v;
};

static struct {
	int	init;	/* 1 ready, -1 failed */
	int	handle;
	int	vs, fs, fskill, fsflat, fsyuv[2], curfs, ve;
	int	rs[2];	/* the front counterclockwise, or clockwise (Gcw) */
	int	blend[16][2];
	int	dsa[2][8][2];
	int	dsastencil;	/* the last with a stencil */
	int	samp[4][4][2][2];
	Vprog	prog[Nprog];
	int	pvs[Maxpass+2], pve[Maxpass+2];	/* for programs' vertices, by the fours in one */
	int	nfour;	/* of those bound; 0: vs and ve */
	int	vbuf;
	int	ring;	/* the next draw's place in vbuf */
	Vimg	img[Nimg];
	vlong	bytes;
	ulong	tick;
	int	busy;	/* drawing: the flush hook keeps out */
	int	taps, tapw, tapview;	/* virglyuv's, and how wide */
	u32int	*cmd;
	int	ncmd;
	int	over;
	float	*gv;
	int	ngv;	/* floats in gv */
} vg;

/*
 * Lines and convex polys of one value that hides what is under it
 * (S, or SoverD opaque), into one image of one clipping, wait here
 * and are drawn in one draw (pflush) before anything else is done
 * with that image or the host (protocol §8.2 point 4).
 */
static struct {
	Vimg	*v;
	int	alpha;
	u32int	rgba;
	Rectangle	clip;
	Rectangle	bb;	/* what they cover */
	float	*xy;	/* x, y in dst's pixels */
	int	n;
	int	busy;
} pb;

static void	pflush(void);

static char vstext[] =
	"VERT\n"
	"DCL IN[0]\n"
	"DCL IN[1]\n"
	"DCL IN[2]\n"
	"DCL IN[3]\n"
	"DCL OUT[0], POSITION\n"
	"DCL OUT[1], GENERIC[0]\n"
	"DCL OUT[2], GENERIC[1]\n"
	"DCL OUT[3], GENERIC[2]\n"
	"  0: MOV OUT[0], IN[0]\n"
	"  1: MOV OUT[1], IN[1]\n"
	"  2: MOV OUT[2], IN[2]\n"
	"  3: MOV OUT[3], IN[3]\n"
	"  4: END\n";

/*
 * The sampler path of M4's GL back end: s from the sampler, c
 * without perspective, CALC11 in float (exact below 2^24); under
 * SoverD a result of 0 is discarded (CONST[0].z is -0.5).
 * CONST[0].xy: 1/the texture's size.
 */
static char fskilltext[] =
	"FRAG\n"
	"DCL IN[0], GENERIC[0], LINEAR\n"
	"DCL IN[1], GENERIC[1], PERSPECTIVE\n"
	"DCL IN[2], GENERIC[2], CONSTANT\n"
	"DCL OUT[0], COLOR\n"
	"DCL SAMP[0]\n"
	"DCL SVIEW[0], 2D, FLOAT\n"
	"DCL CONST[0]\n"
	"DCL TEMP[0..3]\n"
	"IMM[0] FLT32 { 255.0, 0.5, 128.0, 0.00390625 }\n"
	"IMM[1] FLT32 { 0.0039215688593685627, 1.0, 0.0, 0.0 }\n"
	"  0: ADD TEMP[0].xy, IN[2].xyyy, IN[1].xyyy\n"
	"  1: MUL TEMP[0].xy, TEMP[0].xyyy, CONST[0].xyyy\n"
	"  2: TEX TEMP[1], TEMP[0], SAMP[0], 2D\n"
	"  3: MAD TEMP[1], TEMP[1], IMM[0].xxxx, IMM[0].yyyy\n"
	"  4: FLR TEMP[1], TEMP[1]\n"
	"  5: ADD TEMP[2], IN[0], IMM[0].yyyy\n"
	"  6: FLR TEMP[2], TEMP[2]\n"
	"  7: MIN TEMP[2], TEMP[2], IMM[0].xxxx\n"
	"  8: MAX TEMP[2], TEMP[2], IMM[1].zzzz\n"
	"  9: MAD TEMP[3], TEMP[1], TEMP[2], IMM[0].zzzz\n"
	" 10: MUL TEMP[2], TEMP[3], IMM[0].wwww\n"
	" 11: FLR TEMP[2], TEMP[2]\n"
	" 12: ADD TEMP[3], TEMP[3], TEMP[2]\n"
	" 13: MUL TEMP[3], TEMP[3], IMM[0].wwww\n"
	" 14: FLR TEMP[3], TEMP[3]\n"
	" 15: DP4 TEMP[2].x, TEMP[3], IMM[1].yyyy\n"
	" 16: ADD TEMP[2].x, TEMP[2].xxxx, CONST[0].zzzz\n"
	" 17: KILL_IF TEMP[2].xxxx\n"
	" 18: MUL OUT[0], TEMP[3], IMM[1].xxxx\n"
	" 19: END\n";

/* one colour, CONST[0], for lines and polys */
static char fsflattext[] =
	"FRAG\n"
	"DCL OUT[0], COLOR\n"
	"DCL CONST[0]\n"
	"  0: MOV OUT[0], CONST[0]\n"
	"  1: END\n";

/* the same with no discard, for every other Drawop: the host keeps its early depth test */
static char fstext[] =
	"FRAG\n"
	"DCL IN[0], GENERIC[0], LINEAR\n"
	"DCL IN[1], GENERIC[1], PERSPECTIVE\n"
	"DCL IN[2], GENERIC[2], CONSTANT\n"
	"DCL OUT[0], COLOR\n"
	"DCL SAMP[0]\n"
	"DCL SVIEW[0], 2D, FLOAT\n"
	"DCL CONST[0]\n"
	"DCL TEMP[0..3]\n"
	"IMM[0] FLT32 { 255.0, 0.5, 128.0, 0.00390625 }\n"
	"IMM[1] FLT32 { 0.0039215688593685627, 1.0, 0.0, 0.0 }\n"
	"  0: ADD TEMP[0].xy, IN[2].xyyy, IN[1].xyyy\n"
	"  1: MUL TEMP[0].xy, TEMP[0].xyyy, CONST[0].xyyy\n"
	"  2: TEX TEMP[1], TEMP[0], SAMP[0], 2D\n"
	"  3: MAD TEMP[1], TEMP[1], IMM[0].xxxx, IMM[0].yyyy\n"
	"  4: FLR TEMP[1], TEMP[1]\n"
	"  5: ADD TEMP[2], IN[0], IMM[0].yyyy\n"
	"  6: FLR TEMP[2], TEMP[2]\n"
	"  7: MIN TEMP[2], TEMP[2], IMM[0].xxxx\n"
	"  8: MAX TEMP[2], TEMP[2], IMM[1].zzzz\n"
	"  9: MAD TEMP[3], TEMP[1], TEMP[2], IMM[0].zzzz\n"
	" 10: MUL TEMP[2], TEMP[3], IMM[0].wwww\n"
	" 11: FLR TEMP[2], TEMP[2]\n"
	" 12: ADD TEMP[3], TEMP[3], TEMP[2]\n"
	" 13: MUL TEMP[3], TEMP[3], IMM[0].wwww\n"
	" 14: FLR TEMP[3], TEMP[3]\n"
	" 15: MUL OUT[0], TEMP[3], IMM[1].xxxx\n"
	" 16: END\n";

/*
 * 'V': memyuv's arithmetic in its fixed point, so the pixels are
 * memdraw's. IN[0].xy is the pixel in the part drawn. Its columns' and
 * rows' samples (Memyuvtap) are texels of SAMP[0], floats that hold
 * integers: rows 0 and 1 are the columns' luma and chroma, 2 and 3 the
 * rows'. CONST[0], CONST[1] are the matrix, for samples of 7 bits of
 * fraction (smooth) or none.
 */
#define	Yhead \
	"FRAG\n" \
	"DCL IN[0], GENERIC[0], LINEAR\n" \
	"DCL OUT[0], COLOR\n" \
	"DCL SAMP[0]\n" \
	"DCL SAMP[1]\n" \
	"DCL SAMP[2]\n" \
	"DCL SAMP[3]\n" \
	"DCL SVIEW[0], 2D, FLOAT\n" \
	"DCL SVIEW[1], 2D, FLOAT\n" \
	"DCL SVIEW[2], 2D, FLOAT\n" \
	"DCL SVIEW[3], 2D, FLOAT\n" \
	"DCL CONST[0..1]\n" \
	"DCL TEMP[0..9]\n" \
	"IMM[0] FLT32 { 255.0, 0.5, 0.0039215688593685627, 1.0 }\n" \
	"IMM[1] INT32 { 0, 1, 2, 3 }\n" \
	"IMM[2] INT32 { 4096, 12, 4, 13 }\n" \
	"IMM[3] INT32 { 8, 7, 0, 255 }\n" \
	"FLR TEMP[0].xy, IN[0].xyyy\n" \
	"F2I TEMP[0].xy, TEMP[0].xyyy\n" \
	Ytap("TEMP[1]", "xxxx", "xxxx") \
	Ytap("TEMP[2]", "xxxx", "yyyy") \
	Ytap("TEMP[3]", "yyyy", "zzzz") \
	Ytap("TEMP[4]", "yyyy", "wwww")
#define	Ytap(o, c, row) \
	"MOV TEMP[9], IMM[1].xxxx\n" \
	"MOV TEMP[9].x, TEMP[0]." c "\n" \
	"MOV TEMP[9].y, IMM[1]." row "\n" \
	"TXF " o ", TEMP[9], SAMP[0], 2D\n" \
	"F2I " o ", " o "\n"
/* TEMP[8].o is the sample (h.x, v.y) of a plane, h and v of TEMP[1..4] */
#define	Ypx(o, s, h, v) \
	"MOV TEMP[9], IMM[1].xxxx\n" \
	"MOV TEMP[9].x, " h "\n" \
	"MOV TEMP[9].y, " v "\n" \
	"TXF TEMP[9], TEMP[9], " s ", 2D\n" \
	"MOV TEMP[8]." o ", TEMP[9].xxxx\n"
#define	Yint \
	"MAD TEMP[8], TEMP[8], IMM[0].xxxx, IMM[0].yyyy\n" \
	"F2I TEMP[8], TEMP[8]\n"
/* TEMP[5].o between four samples: along the two rows (stretch), then between them */
#define	Ybi(o, s, h, v) \
	Ypx("x", s, h ".xxxx", v ".xxxx") \
	Ypx("y", s, h ".xxxx", v ".yyyy") \
	Ypx("z", s, h ".yyyy", v ".xxxx") \
	Ypx("w", s, h ".yyyy", v ".yyyy") \
	Yint \
	"INEG TEMP[9].xy, TEMP[8].xyyy\n" \
	"UADD TEMP[9].xy, TEMP[8].zwww, TEMP[9].xyyy\n" \
	"UMUL TEMP[9].xy, TEMP[9].xyyy, " h ".zzzz\n" \
	"UMAD TEMP[9].xy, TEMP[8].xyyy, IMM[2].xxxx, TEMP[9].xyyy\n" \
	"UADD TEMP[9].xy, TEMP[9].xyyy, IMM[3].xxxx\n" \
	"ISHR TEMP[9].xy, TEMP[9].xyyy, IMM[2].zzzz\n" \
	"INEG TEMP[8].x, " v ".zzzz\n" \
	"UADD TEMP[8].x, IMM[2].xxxx, TEMP[8].xxxx\n" \
	"UMAD TEMP[8].x, TEMP[9].xxxx, TEMP[8].xxxx, IMM[2].xxxx\n" \
	"UMAD TEMP[8].x, TEMP[9].yyyy, " v ".zzzz, TEMP[8].xxxx\n" \
	"ISHR TEMP[5]." o ", TEMP[8].xxxx, IMM[2].wwww\n"
/*
 * y, u, v to RGB. CONST[0]: what to add to y*CONST[0].y, that factor,
 * -128 and the shift; CONST[1]: rv, gu, gv, bu.
 */
#define	Yend \
	"UADD TEMP[5].yz, TEMP[5].yyzz, CONST[0].zzzz\n" \
	"UMAD TEMP[6].x, TEMP[5].xxxx, CONST[0].yyyy, CONST[0].xxxx\n" \
	"UMUL TEMP[7].x, TEMP[5].zzzz, CONST[1].xxxx\n" \
	"UMUL TEMP[7].y, TEMP[5].yyyy, CONST[1].yyyy\n" \
	"UMAD TEMP[7].y, TEMP[5].zzzz, CONST[1].zzzz, TEMP[7].yyyy\n" \
	"UMUL TEMP[7].z, TEMP[5].yyyy, CONST[1].wwww\n" \
	"UADD TEMP[7].xyz, TEMP[7].xyzz, TEMP[6].xxxx\n" \
	"ISHR TEMP[7].xyz, TEMP[7].xyzz, CONST[0].wwww\n" \
	"IMAX TEMP[7].xyz, TEMP[7].xyzz, IMM[3].zzzz\n" \
	"IMIN TEMP[7].xyz, TEMP[7].xyzz, IMM[3].wwww\n" \
	"I2F TEMP[7].xyz, TEMP[7].xyzz\n" \
	"MUL TEMP[7].xyz, TEMP[7].xyzz, IMM[0].zzzz\n" \
	"MOV TEMP[7].w, IMM[0].wwww\n" \
	"MOV OUT[0], TEMP[7]\n" \
	"END\n"

static char fsyuvtext[] =
	Yhead
	Ypx("x", "SAMP[1]", "TEMP[1].xxxx", "TEMP[3].xxxx")
	Ypx("y", "SAMP[2]", "TEMP[2].xxxx", "TEMP[4].xxxx")
	Ypx("z", "SAMP[3]", "TEMP[2].xxxx", "TEMP[4].xxxx")
	"MOV TEMP[8].w, IMM[1].xxxx\n"
	Yint
	"MOV TEMP[5], TEMP[8]\n"
	Yend;

static char fsyuvsmoothtext[] =
	Yhead
	Ybi("x", "SAMP[1]", "TEMP[1]", "TEMP[3]")
	Ybi("y", "SAMP[2]", "TEMP[2]", "TEMP[4]")
	Ybi("z", "SAMP[3]", "TEMP[2]", "TEMP[4]")
	Yend;

static u32int
fu(float f)
{
	union {
		float	f;
		u32int	u;
	} x;

	x.f = f;
	return x.u;
}

static void
cmd(u32int w)
{
	if(vg.ncmd < Maxcmd)
		vg.cmd[vg.ncmd++] = w;
	else
		vg.over = 1;
}

static void
cmd0(int c, int obj, int len)
{
	cmd(c | obj<<8 | len<<16);
}

static int
submit(void)
{
	int r;

	r = 0;
	if(vg.over)
		r = -1;
	else if(vg.ncmd > 0)
		r = vgsubmit(vg.cmd, vg.ncmd);
	vg.ncmd = 0;
	vg.over = 0;
	return r;
}

/* room for n more dwords, submitting what is there if need be */
static void
room(int n)
{
	if(vg.ncmd + n > Maxcmd)
		submit();
}

/*
 * n vertices (whole triangles) of nf floats drawn. Each draw's vertices go in a
 * place of their own in the vertex buffer, never written while a
 * draw sent before may still read it: going round, it waits for the
 * host to finish what was sent (a fence).
 */
static void
vdraw(float *g, int n, int nf)
{
	int i, j, k, nb, off, max;

	max = Maxv*Vfloats/nf/3*3;
	for(i=0; i<n; i+=k){
		k = n-i;
		if(k > max)
			k = max;
		if(vg.ring == Nring){
			submit();
			vgfence();
			vg.ring = 0;
		}
		off = vg.ring++*Maxv*Vfloats*sizeof(float);
		nb = k*nf*sizeof(float);
		room(12 + nb/4 + 4 + 13);
		cmd0(VCinlinewrite, 0, 11 + nb/4);
		cmd(vg.vbuf);
		cmd(0);	/* level */
		cmd(0);	/* usage */
		cmd(0);	/* stride */
		cmd(0);	/* layer stride */
		cmd(off); cmd(0); cmd(0);	/* x, y, z */
		cmd(nb); cmd(1); cmd(1);	/* w, h, d */
		for(j=0; j<nb/4; j++)
			cmd(((u32int*)g)[i*nf+j]);
		cmd0(VCvertexbuffers, 0, 3);
		cmd(nf*sizeof(float));
		cmd(off);
		cmd(vg.vbuf);
		cmd0(VCdraw, 0, 12);
		cmd(0);	/* start */
		cmd(k);	/* count */
		cmd(4);	/* triangles */
		cmd(0);	/* indexed */
		cmd(1);	/* instances */
		cmd(0); cmd(0); cmd(0); cmd(0);
		cmd(0);	/* min index */
		cmd(k-1);	/* max index */
		cmd(0);
	}
}

static int
mkshader(int type, char *s, int tokens)
{
	int h, n, i, j;
	u32int w;

	n = strlen(s)+1;
	h = ++vg.handle;
	cmd0(VCcreate, VOshader, 5 + (n+3)/4);
	cmd(h);
	cmd(type);
	cmd(n);	/* the whole length; no continuation */
	cmd(tokens);
	cmd(0);	/* no stream output */
	for(i=0; i<n; i+=4){
		w = 0;
		for(j=0; j<4 && i+j<n; j++)
			w |= (u32int)(uchar)s[i+j] << 8*j;
		cmd(w);
	}
	return h;
}

static void
bind(int obj, int h)
{
	cmd0(VCbind, obj, 1);
	cmd(h);
}

static void
destroy(int obj, int h)
{
	cmd0(VCdestroy, obj, 1);
	cmd(h);
}

/* h, a depth and stencil state, in place of the last with a stencil */
static void
stencil(int h, int ref)
{
	bind(VOdsa, h);
	if(vg.dsastencil != 0)
		destroy(VOdsa, vg.dsastencil);
	vg.dsastencil = h;
	cmd0(VCstencilref, 0, 1);
	cmd(ref<<8 | ref);
}

static int
mkvelems(void)
{
	static int off[4] = {0, 16, 32, 40};
	static int fmt[4] = {VFr32g32b32a32, VFr32g32b32a32, VFr32g32, VFr32g32};
	int h, i;

	h = ++vg.handle;
	cmd0(VCcreate, VOvelems, 1+4*4);
	cmd(h);
	for(i=0; i<4; i++){
		cmd(off[i]);
		cmd(0);
		cmd(0);
		cmd(fmt[i]);
	}
	return h;
}

static int
mkrasterizer(int ccw)
{
	int h;

	h = ++vg.handle;
	cmd0(VCcreate, VOrasterizer, 9);
	cmd(h);
	/* clip_halfz, scissor, half pixel centres; depth clamped; no cull (done here) */
	cmd(1<<2 | 1<<14 | ccw<<15 | 1<<29);
	cmd(fu(1.0));
	cmd(0);
	cmd(0);
	cmd(fu(1.0));
	cmd(0);
	cmd(0);
	cmd(0);
	return h;
}

/* Porter–Duff on premultiplied alpha, as memdraw composites (Q18) */
enum {
	One = 1,
	Srca = 3,
	Dsta = 4,
	Zero = 0x11,
	Isrca = 0x13,
	Idsta = 0x14,
};

static int
mkblend(int op, int alpha)
{
	int h, s, d;

	switch(op){
	default:
	case Clear:	s = Zero; d = Zero; break;
	case DoutS:	s = Zero; d = Isrca; break;
	case SoutD:	s = Idsta; d = Zero; break;
	case SxorD:	s = Idsta; d = Isrca; break;
	case DinS:	s = Zero; d = Srca; break;
	case D:	s = Zero; d = One; break;
	case DatopS:	s = Idsta; d = Srca; break;
	case DoverS:	s = Idsta; d = One; break;
	case SinD:	s = Dsta; d = Zero; break;
	case SatopD:	s = Dsta; d = Isrca; break;
	case S:	s = One; d = Zero; break;
	case SoverD:	s = One; d = Isrca; break;
	}
	if(!alpha){
		/* no alpha channel: alpha is 255 */
		if(s == Dsta)
			s = One;
		else if(s == Idsta)
			s = Zero;
	}
	h = ++vg.handle;
	cmd0(VCcreate, VOblend, 11);
	cmd(h);
	cmd(0);
	cmd(0);
	cmd(1 | s<<4 | d<<9 | s<<17 | d<<22 | (alpha ? 0xF : 0x7)<<27);
	cmd(0); cmd(0); cmd(0); cmd(0); cmd(0); cmd(0); cmd(0);
	return h;
}

/* one side's test and what comes of it: draw's actions are Gallium's */
static u32int
side(Stencil *st, Stencilside *t)
{
	return 1 | t->func<<1 | t->fail<<4 | t->pass<<7 | t->zfail<<10
		| st->rmask<<13 | st->wmask<<21;
}

static int
mkdsa(int on, int func, int write, Stencil *st)
{
	int h;

	h = ++vg.handle;
	cmd0(VCcreate, VOdsa, 5);
	cmd(h);
	cmd(on ? 1 | write<<1 | func<<2 : 0);
	cmd(st != nil ? side(st, &st->front) : 0);
	cmd(st != nil ? side(st, &st->back) : 0);
	cmd(0);
	return h;
}

enum {
	Repeat = 0,
	Edge = 2,
	Border = 3,	/* transparent */
};

static int
mksampler(int u, int v, int smooth, int mip)
{
	int h, f;

	f = smooth ? 1 : 0;
	h = ++vg.handle;
	cmd0(VCcreate, VOsampler, 9);
	cmd(h);
	cmd(u | v<<3 | v<<6 | f<<9 | (mip ? 0 : 2)<<11 | f<<13);	/* the nearest level, or none */
	cmd(0);
	cmd(0);
	cmd(fu(mip ? 32 : 0));	/* the last level */
	cmd(0); cmd(0); cmd(0); cmd(0);	/* border */
	return h;
}

static int
sampler(int u, int v, int smooth, int mip)
{
	int *s;

	s = &vg.samp[u][v][smooth != 0][mip != 0];
	if(*s == 0)
		*s = mksampler(u, v, smooth, mip);
	return *s;
}

/* room for n floats in vg.gv, whose content goes */
static int
gvroom(int n)
{
	float *g;

	if(vg.ngv >= n)
		return 0;
	g = malloc(n*sizeof(float));
	if(g == nil)
		return -1;
	free(vg.gv);
	vg.gv = g;
	vg.ngv = n;
	return 0;
}

static int
vginit(void)
{
	vg.cmd = malloc(Maxcmd*sizeof(u32int));
	if(vg.cmd == nil || gvroom(1024*Vfloats) < 0)
		return -1;
	vg.vbuf = vgnewres(VTbuffer, VFr8, VBvertex, Nring*Maxv*Vfloats*sizeof(float), 1, 1, 0);
	if(vg.vbuf <= 0)
		return -1;
	vg.vs = mkshader(VSvertex, vstext, 1024);
	vg.fs = mkshader(VSfragment, fstext, 1024);
	vg.fskill = mkshader(VSfragment, fskilltext, 1024);
	vg.fsflat = mkshader(VSfragment, fsflattext, 1024);
	vg.fsyuv[0] = mkshader(VSfragment, fsyuvtext, 1024);
	vg.fsyuv[1] = mkshader(VSfragment, fsyuvsmoothtext, 1024);
	vg.curfs = vg.fs;
	vg.ve = mkvelems();
	vg.rs[0] = mkrasterizer(1);
	vg.rs[1] = mkrasterizer(0);
	cmd0(VCbindshader, 0, 2);
	cmd(vg.vs);
	cmd(VSvertex);
	cmd0(VCbindshader, 0, 2);
	cmd(vg.fs);
	cmd(VSfragment);
	bind(VOvelems, vg.ve);
	bind(VOrasterizer, vg.rs[0]);
	if(submit() < 0)
		return -1;
	return 1;
}

static int
colorfmt(ulong chan, int *alpha)
{
	*alpha = 1;
	switch(chan){
	case XRGB32:	*alpha = 0; return VFb8g8r8x8;
	case ARGB32:	return VFb8g8r8a8;
	case XBGR32:	*alpha = 0; return VFr8g8b8x8;
	case ABGR32:	return VFr8g8b8a8;
	case RGBA32:	return VFa8b8g8r8;
	}
	return 0;
}

/* ABGR64 and ABGR128, or 0 */
static int
numfmt(ulong chan)
{
	switch(chan){
	case ABGR64:	return VFr16g16b16a16f;
	case ABGR128:	return VFr32g32b32a32;
	}
	return 0;
}

static int
depthfmt(ulong chan)
{
	switch(chan){
	case Z16:	return VFz16;
	case Z24X8:	return VFs8z24;
	case Z24S8:	return VFs8z24;	/* its bytes are the same */
	case ZAUTO:	return VFs8z24;	/* the hardware's 24 bits (§2.2) */
	}
	return 0;
}

/* a pixel's bytes */
static int
fmtsize(int fmt)
{
	switch(fmt){
	case VFr8:	return 1;
	case VFz16:	return 2;
	case VFr16g16b16a16f:	return 8;
	case VFr32g32b32a32:	return 16;
	}
	return 4;
}

/* what a program reads: colours with alpha or without, or depth */
enum
{
	Tnone,
	Talpha,
	Tnoalpha,
	Tdepth,
};

static int
texkind(ulong chan, int *fmt)
{
	int alpha;

	if((*fmt = colorfmt(chan, &alpha)) != 0)
		return alpha ? Talpha : Tnoalpha;
	if((*fmt = numfmt(chan)) != 0)
		return Talpha;
	if((*fmt = depthfmt(chan)) != 0)
		return Tdepth;
	return Tnone;
}

static int
empty(Rectangle r)
{
	return Dx(r) <= 0 || Dy(r) <= 0;
}

static Rectangle
join(Rectangle a, Rectangle b)
{
	if(empty(a))
		return b;
	if(empty(b))
		return a;
	combinerect(&a, b);
	return a;
}

static Rectangle
meet(Rectangle a, Rectangle b)
{
	if(empty(a) || empty(b) || !rectclip(&a, b))
		return ZR;
	return a;
}

/* r of v's CPU copy to the host or back */
static int
xfer(Vimg *v, Rectangle r, int up)
{
	uchar *p, *q;
	int y, n, ps, qs;

	if(empty(r = meet(r, v->r)))
		return 0;
	if(!up && vgget(v->res, r.min.x-v->r.min.x, r.min.y-v->r.min.y, Dx(r), Dy(r)) < 0)
		return -1;
	if(!v->screen){
		/* the image's bytes and the resource's backing, both rows */
		p = v->md->bdata + v->zero + r.min.y*v->width*sizeof(u32int) + r.min.x*v->bpp;
		ps = v->width*sizeof(u32int);
		qs = Dx(v->r)*v->bpp;
		q = vgmem(v->res) + (r.min.y-v->r.min.y)*qs + (r.min.x-v->r.min.x)*v->bpp;
		n = Dx(r)*v->bpp;
		for(y=0; y<Dy(r); y++, p+=ps, q+=qs)
			if(up)
				memmove(q, p, n);
			else
				memmove(p, q, n);
	}
	if(up)
		return vgput(v->res, r.min.x-v->r.min.x, r.min.y-v->r.min.y, Dx(r), Dy(r));
	return 0;
}

/* r of the host's copy back, keeping what the CPU changed */
static int
fetch(Vimg *v, Rectangle r)
{
	if(!empty(meet(r, v->cpu))){
		if(xfer(v, v->cpu, 1) < 0)
			return -1;
		v->cpu = ZR;
	}
	return xfer(v, r, 0);
}

static void
dropimg(Vimg *v)
{
	if(pb.n > 0 && pb.v == v)
		pflush();
	if(v->surf)
		destroy(VOsurface, v->surf);
	if(v->view)
		destroy(VOsview, v->view);
	if(v->mipview)
		destroy(VOsview, v->mipview);
	submit();
	if(v->mip)
		vgfreeres(v->mip);
	if(!v->screen){
		vgfreeres(v->res);
		vg.bytes -= (vlong)Dx(v->r)*Dy(v->r)*v->bpp;
	}
	v->md->hw = nil;
	memset(v, 0, sizeof *v);
}

/* the CPU's copy made whole, and v dropped */
static void
evict(Vimg *v)
{
	if(pb.n > 0 && pb.v == v)
		pflush();
	if(!empty(v->gpu))
		fetch(v, v->gpu);
	dropimg(v);
}

/* memsynchook: memdraw is about to touch r of m */
static void
vsync(Memimage *m, Rectangle r, int mode)
{
	Vimg *v;
	Rectangle d;
	int gen;

	if(m == nil)
		return;		/* the host has pixels of its own: blocks may move */
	v = m->data->hw;
	if(pb.n > 0 && pb.v == v)
		pflush();
	if(mode == Mwait){
		submit();
		vgfence();
		return;
	}
	if(v->screen && vgscreen(m->data->bdata, &gen) != v->res || v->screen && gen != v->gen){
		dropimg(v);	/* the screen was made again */
		return;
	}
	if(m->zero != v->zero || m->width != v->width)
		r = v->r;	/* another view of the bytes */
	if(empty(r = meet(r, v->r)))
		return;
	d = meet(r, v->gpu);
	if(!empty(d) && !rectinrect(d, v->valid)){
		if(mode == Mover && rectinrect(v->gpu, r)){
			v->gpu = v->valid = ZR;
		}else if(rectinrect(v->gpu, r) || rectinrect(v->gpu, join(d, v->valid))){
			fetch(v, v->gpu);
			v->gpu = v->valid = ZR;
		}else{
			/*
			 * read back from the first row touched to the end, so
			 * that reads going down (unloadimage's chunks) take one
			 * transfer; keep CPU changes in one valid area
			 */
			if(!empty(v->cpu)){
				xfer(v, v->cpu, 1);
				v->cpu = ZR;
			}
			if(mode != Mover){
				d = Rect(v->gpu.min.x, d.min.y, v->gpu.max.x, v->gpu.max.y);
				xfer(v, d, 0);
			}
			v->valid = d;
		}
	}
	if(mode == Mread)
		return;
	/* the CPU's changes must stay where its copy is current */
	d = meet(join(v->cpu, r), v->gpu);
	if(!empty(d) && !rectinrect(d, v->valid)){
		fetch(v, v->gpu);
		v->gpu = v->valid = ZR;
	}
	v->cpu = join(v->cpu, r);
}

/* memfreehook */
static int
freed(Memdata *md)
{
	if(pb.v == md->hw)
		pb.n = 0;	/* not drawn: no one will see it */
	dropimg(md->hw);
	return 0;
}

/* before the host reads or writes v: what the CPU changed goes there */
static int
gpuuse(Vimg *v)
{
	if(!empty(v->cpu)){
		if(xfer(v, v->cpu, 1) < 0)
			return -1;
		v->cpu = ZR;
		v->mipold = 1;
	}
	return 0;
}

/* the host drew r of v */
static void
gpudrew(Vimg *v, Rectangle r)
{
	r = meet(r, v->r);
	v->gpu = join(v->gpu, r);
	if(!empty(meet(v->valid, r)))
		v->valid = ZR;
}

/* m's image on the host, made if need be */
static Vimg*
getimg(Memimage *m, int fmt, int bind)
{
	Vimg *v, *old;
	vlong n;
	int i, res, gen, bpp;

	v = m->data->hw;
	if(v != nil){
		if(v->fmt == fmt && v->zero == m->zero && v->width == m->width
		&& (!v->screen || vgscreen(m->data->bdata, &gen) == v->res && gen == v->gen))
			goto found;
		evict(v);
	}
	res = vgscreen(m->data->bdata, &gen);
	if(res > 0 && fmt != colorfmt(m->chan, &i))
		return nil;
	bpp = fmtsize(fmt);
	n = (vlong)Dx(m->r)*Dy(m->r)*bpp;
	for(;;){
		old = nil;
		v = nil;
		for(i=0; i<Nimg; i++){
			if(vg.img[i].md == nil){
				if(v == nil)
					v = &vg.img[i];
			}else if(!vg.img[i].inuse && (old == nil || vg.img[i].used < old->used))
				old = &vg.img[i];
		}
		if(v != nil && (res > 0 || vg.bytes + n <= Maxbytes))
			break;
		if(old == nil)
			return nil;
		evict(old);
	}
	if(res <= 0){
		res = vgnewres(VT2d, fmt, bind, Dx(m->r), Dy(m->r), bpp, 0);
		if(res <= 0)
			return nil;
		vg.bytes += n;
	}else
		v->screen = 1;
	v->md = m->data;
	v->res = res;
	v->gen = gen;
	v->fmt = fmt;
	v->bpp = bpp;
	v->r = m->r;
	v->zero = m->zero;
	v->width = m->width;
	v->cpu = m->r;	/* the CPU's copy is all there is */
	m->data->hw = v;
found:
	v->inuse = 1;
	v->used = ++vg.tick;
	return v;
}

static void
unuse(void)
{
	int i;

	for(i=0; i<Nimg; i++)
		vg.img[i].inuse = 0;
	vg.busy = 0;
}

static int
surface(Vimg *v)
{
	if(v->surf == 0){
		v->surf = ++vg.handle;
		cmd0(VCcreate, VOsurface, 5);
		cmd(v->surf);
		cmd(v->res);
		cmd(v->fmt);
		cmd(0);
		cmd(0);
	}
	return v->surf;
}

static int
mkview(int res, int fmt, int kind, int levels)
{
	/* where red, green, blue and alpha come from; 4 is zero, 5 is one */
	static int from[] = {
	[Talpha]	0 | 1<<3 | 2<<6 | 3<<9,
	[Tnoalpha]	0 | 1<<3 | 2<<6 | 5<<9,
	[Tdepth]	0 | 4<<3 | 4<<6 | 5<<9,
	};
	int h;

	h = ++vg.handle;
	cmd0(VCcreate, VOsview, 6);
	cmd(h);
	cmd(res);
	cmd(fmt);
	cmd(0);
	cmd(levels<<8);	/* from 0 to the last */
	cmd(from[kind]);
	return h;
}

static int
view(Vimg *v, int kind)
{
	if(v->view && v->viewkind != kind){
		destroy(VOsview, v->view);
		v->view = 0;
	}
	if(v->view == 0){
		v->view = mkview(v->res, v->fmt, kind, 0);
		v->viewkind = kind;
	}
	return v->view;
}

/* the vertices are now those without a program, or a program's: n fours, the first the place */
static void
usevs(int n)
{
	char *s, *p, *e;
	int i, h;

	if(n == vg.nfour)
		return;
	if(n > 0 && vg.pvs[n] == 0){
		s = malloc(2048);
		if(s == nil)
			return;
		p = s;
		e = s+2048;
		p = seprint(p, e, "VERT\n");
		for(i=0; i<n; i++)
			p = seprint(p, e, "DCL IN[%d]\n", i);
		p = seprint(p, e, "DCL OUT[0], POSITION\n");
		for(i=1; i<n; i++)
			p = seprint(p, e, "DCL OUT[%d], GENERIC[%d]\n", i, i-1);
		for(i=0; i<n; i++)
			p = seprint(p, e, "MOV OUT[%d], IN[%d]\n", i, i);
		seprint(p, e, "END\n");
		vg.pvs[n] = mkshader(VSvertex, s, 1024);
		free(s);
		h = ++vg.handle;
		cmd0(VCcreate, VOvelems, 1+4*n);
		cmd(h);
		for(i=0; i<n; i++){
			cmd(16*i);
			cmd(0);
			cmd(0);
			cmd(VFr32g32b32a32);
		}
		vg.pve[n] = h;
	}
	cmd0(VCbindshader, 0, 2);
	cmd(n > 0 ? vg.pvs[n] : vg.vs);
	cmd(VSvertex);
	bind(VOvelems, n > 0 ? vg.pve[n] : vg.ve);
	vg.nfour = n;
}

static void
usefs(int fs)
{
	if(fs == vg.curfs)
		return;
	cmd0(VCbindshader, 0, 2);
	cmd(fs);
	cmd(VSfragment);
	vg.curfs = fs;
}

/* draw in surf, with zsurf's depths or 0, by m's viewport and clipped to r */
static void
target(int surf, int zsurf, Map *m, Rectangle r)
{
	cmd0(VCframebuffer, 0, 3);
	cmd(1);
	cmd(zsurf);
	cmd(surf);
	cmd0(VCviewport, 0, 7);
	cmd(0);
	cmd(fu(m->v/2));
	cmd(fu(m->v/2));
	cmd(fu(1.0));
	cmd(fu(m->vx + m->v/2));
	cmd(fu(m->vy + m->v/2));
	cmd(fu(0.0));
	cmd0(VCscissor, 0, 3);
	cmd(0);
	cmd(r.min.x | r.min.y<<16);
	cmd(r.max.x | r.max.y<<16);
}

/* x, y: 28.4 from the texture's origin; q in (0, 1] */
static void
place(Map *m, float *g, double x, double y, double z, double q)
{
	double w;

	w = 1/q;
	g[0] = ((x/16 - m->vx)*2/m->v - 1)*w;
	g[1] = ((y/16 - m->vy)*2/m->v - 1)*w;
	if(m->z16)
		g[2] = (double)(uvlong)(z/65536)/65535*w;
	else
		g[2] = z/4294967296.0*w;
	g[3] = w;
}

static void
emit(Map *m, float *g, double x, double y, double z, double c[4],
	double q, double u, double v, int bu, int bv)
{
	int i;

	place(m, g, x, y, z, q);
	for(i=0; i<4; i++)
		g[4+i] = c[i];
	g[8] = u;
	g[9] = v;
	g[10] = bu;
	g[11] = bv;
}

static double
round16(double x)
{
	x *= 16;
	x = x < 0 ? -(vlong)(-x+0.5) : (vlong)(x+0.5);
	return x/16;
}

static int
cliphalf(Pt2 *in, int n, Pt2 *out, int axis, double lim, int keepless)
{
	Pt2 a, b, p;
	double ac, bc, t;
	int i, m, ain, bin;

	m = 0;
	for(i=0; i<n; i++){
		a = in[i];
		b = in[(i+1)%n];
		ac = axis ? a.y : a.x;
		bc = axis ? b.y : b.x;
		ain = keepless ? ac <= lim : ac >= lim;
		bin = keepless ? bc <= lim : bc >= lim;
		if(ain)
			out[m++] = a;
		if(ain != bin){
			t = (lim - ac)/(bc - ac);
			if(axis){
				p.y = lim;
				p.x = a.x + (b.x - a.x)*t;
			}else{
				p.x = lim;
				p.y = a.y + (b.y - a.y)*t;
			}
			/* to the GPU's 1/256 pixel grid */
			p.x = round16(p.x);
			p.y = round16(p.y);
			out[m++] = p;
		}
	}
	return m;
}

/* one triangle, and what its vertices pass on, into g; returns the number of vertices */
static int
tri(Map *m, Vertex *v, u32int *pass, ulong mode, float *g)
{
	vlong x[3], y[3], o, cx, cy, lim;
	double c[3][4], q[3], u[3], vv[3], dc[4];
	double lam[3], A, lc[4], lq, lu, lv, lz;
	Pt2 a[16], b[16];
	u32int qmax;
	int i, j, k, n, p, r, bu, bv, front, cull, inside;
	vlong eu, ev;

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
	bu = v[0].uv.x >> 16;
	bv = v[0].uv.y >> 16;
	/* the texel base in the texture, wrapped: float keeps its fraction */
	eu = bu + m->bx;
	ev = bv + m->by;
	if(m->repl){
		eu = (eu % m->tw + m->tw) % m->tw;
		ev = (ev % m->th + m->th) % m->th;
	}
	cx = 16*(vlong)(m->vx + m->v/2);
	cy = 16*(vlong)(m->vy + m->v/2);
	lim = 16*(vlong)(m->v/2 - 1);
	inside = 1;
	for(i=0; i<3; i++){
		x[i] = v[i].xy.x - m->ox;
		y[i] = v[i].xy.y - m->oy;
		if(x[i] - cx < -lim || x[i] - cx > lim || y[i] - cy < -lim || y[i] - cy > lim)
			inside = 0;
		for(j=0; j<4; j++)
			c[i][j] = v[i].c >> (24-8*j) & 0xFF;
		q[i] = (double)v[i].q / qmax;
		u[i] = ((vlong)v[i].uv.x - ((vlong)bu<<16)) / 65536.0;
		vv[i] = ((vlong)v[i].uv.y - ((vlong)bv<<16)) / 65536.0;
	}
	if(inside){
		for(i=0; i<3; i++)
			if(m->prog){
				place(m, g+i*m->nf, x[i], y[i], v[i].z, q[i]);
				memmove(g+i*m->nf+4, pass+i*4*m->npass, 16*m->npass);
			}else
				emit(m, g+i*Vfloats, x[i], y[i], v[i].z, c[i], q[i], u[i], vv[i], eu, ev);
		return 3;
	}

	/* clip to the area and a pixel round it (§7.3) */
	for(i=0; i<3; i++){
		a[i].x = x[i];
		a[i].y = y[i];
	}
	n = cliphalf(a, 3, b, 0, 16*m->clip.min.x, 0);
	n = cliphalf(b, n, a, 0, 16*m->clip.max.x, 1);
	n = cliphalf(a, n, b, 1, 16*m->clip.min.y, 0);
	n = cliphalf(b, n, a, 1, 16*m->clip.max.y, 1);
	if(n < 3)
		return 0;
	A = o;
	for(j=0; j<n; j++){
		/* the new vertex's attributes, from its barycentrics; all linear on the screen */
		for(i=0; i<3; i++){
			p = (i+1)%3;
			r = (i+2)%3;
			lam[i] = ((double)(x[r] - x[p])*(a[j].y - y[p])
				- (double)(y[r] - y[p])*(a[j].x - x[p])) / A;
		}
		lz = lq = lu = lv = 0;
		lc[0] = lc[1] = lc[2] = lc[3] = 0;
		for(i=0; i<3; i++){
			lz += lam[i]*v[i].z;
			lq += lam[i]*q[i];
			lu += lam[i]*q[i]*u[i];
			lv += lam[i]*q[i]*vv[i];
			for(k=0; k<4; k++)
				lc[k] += lam[i]*c[i][k];
		}
		if(m->prog){
			for(i=0; i<3; i++)
				lam[i] *= q[i]/lq;
			place(m, g+(3*n+j)*m->nf, a[j].x, a[j].y, lz, lq);
			if(_progbetween((u32int*)g+(3*n+j)*m->nf+4, pass, 4*m->npass, lam) < 0)
				return 0;	/* what it draws is not said (§10.4) */
			continue;
		}
		for(k=0; k<4; k++)
			dc[k] = lc[k];
		emit(m, g+(3*n+j)*Vfloats, a[j].x, a[j].y, lz, dc, lq, lu/lq, lv/lq, eu, ev);
	}
	/* a fan; the polygon's vertices were put after the 3(n-2) used */
	k = 0;
	for(j=1; j+1<n; j++){
		memmove(g+(k++)*m->nf, g+(3*n)*m->nf, m->nf*sizeof(float));
		memmove(g+(k++)*m->nf, g+(3*n+j)*m->nf, m->nf*sizeof(float));
		memmove(g+(k++)*m->nf, g+(3*n+j+1)*m->nf, m->nf*sizeof(float));
	}
	return k;
}

/* the texels the call can sample, in src's coordinates, before wrapping */
static Rectangle
reach(Memtriparam *p)
{
	vlong u0, u1, v0, v1;
	int i;

	u0 = v0 = 1LL<<40;
	u1 = v1 = -(1LL<<40);
	for(i=0; i<p->n; i++){
		if(p->v[i].uv.x < u0) u0 = p->v[i].uv.x;
		if(p->v[i].uv.x > u1) u1 = p->v[i].uv.x;
		if(p->v[i].uv.y < v0) v0 = p->v[i].uv.y;
		if(p->v[i].uv.y > v1) v1 = p->v[i].uv.y;
	}
	return Rect(p->sp.x + (u0>>16) - 2, p->sp.y + (v0>>16) - 2,
		p->sp.x + (u1>>16) + 3, p->sp.y + (v1>>16) + 3);
}

/* a copy on the host, of sr of sres to dp of dres */
static void
copyregion(int dres, int level, Point dp, int sres, Rectangle sr)
{
	cmd0(VCcopyregion, 0, 13);
	cmd(dres);
	cmd(level);
	cmd(dp.x);
	cmd(dp.y);
	cmd(0);
	cmd(sres);
	cmd(0);
	cmd(sr.min.x);
	cmd(sr.min.y);
	cmd(0);
	cmd(Dx(sr));
	cmd(Dy(sr));
	cmd(1);
}

/*
 * The screen's resource keeps row 0 at the top for the display
 * (Y_0_TOP), the others at the bottom as GL draws; virglrenderer's
 * copy_region copies rows as they lie, its blit turns them. So a copy
 * that has the screen on one side is a blit (a scissor, the whole
 * target, as it is not turned, keeps it from becoming a copy_region),
 * and nothing is drawn or sampled in it.
 */
static void
hostcopy(int dres, int dscreen, Point dp, int sres, int sscreen, Rectangle sr, int fmt)
{
	if(!dscreen && !sscreen){
		copyregion(dres, 0, dp, sres, sr);
		return;
	}
	cmd0(VCblit, 0, 21);
	cmd(0xF | 1<<10);	/* RGBA, nearest, scissor */
	cmd(0);	/* the whole target: GL's rows, not ours */
	cmd(0xFFFF | 0xFFFF<<16);
	cmd(dres);
	cmd(0);
	cmd(fmt);
	cmd(dp.x);
	cmd(dp.y);
	cmd(0);
	cmd(Dx(sr));
	cmd(Dy(sr));
	cmd(1);
	cmd(sres);
	cmd(0);
	cmd(fmt);
	cmd(sr.min.x);
	cmd(sr.min.y);
	cmd(0);
	cmd(Dx(sr));
	cmd(Dy(sr));
	cmd(1);
}

static Vimg*	pbatch(Memimage*, Memimage*, int, int);
static void	prect(Rectangle);

/*
 * A fill of one value that hides what is under it, into an image
 * kept on the host, where the host has newer pixels or the fill is
 * big: two triangles in the batch of lines and polys. Small fills
 * elsewhere are cheaper on the CPU (glyphs).
 */
static int
vfill(Memdrawparam *par)
{
	Vimg *v;

	v = par->dst->data->hw;
	if(v == nil || !(par->state&Simplesrc))
		return 0;
	if(par->mask != memopaque && !(par->state&Fullmask))
		return 0;
	if(Dx(par->r)*Dy(par->r) < 64*64 && empty(meet(par->r, v->gpu)) && !(pb.n > 0 && pb.v == v))
		return 0;
	if(pbatch(par->dst, par->src, par->op, 6) == nil)
		return 0;
	prect(par->r);
	return 1;
}

/*
 * gpudraw: a copy from an image the host drew to another it keeps
 * or the screen, done there. Others stay with memdraw.
 */
static int
virgldraw(Memdrawparam *par)
{
	Memimage *dst, *src;
	Vimg *dv, *sv;
	int df, sf, a;

	dst = par->dst;
	src = par->src;
	if(vg.init <= 0 || !hwaccel)
		return 0;
	if(vfill(par))
		return 1;
	if(src->data->hw == nil || src->data == dst->data)
		return 0;
	pflush();
	sv = src->data->hw;
	if(sv->screen || empty(meet(par->sr, sv->gpu)) || src->zero != sv->zero || src->width != sv->width)
		return 0;
	if(src->flags&Frepl || (dst->flags|src->flags)&Fbuf)
		return 0;
	if(par->mask != memopaque && !(par->state&Fullmask))
		return 0;
	if((df = colorfmt(dst->chan, &a)) == 0 || (sf = colorfmt(src->chan, &a)) == 0 || df != sf)
		return 0;
	if(par->op != S && !(par->op == SoverD && !a))
		return 0;
	vg.busy = 1;
	dv = getimg(dst, df, VBrender|VBsampler);
	sv = getimg(src, sf, VBrender|VBsampler);
	if(dv == nil || sv == nil || gpuuse(dv) < 0 || gpuuse(sv) < 0){
		unuse();
		return 0;
	}
	hostcopy(dv->res, dv->screen, subpt(par->r.min, dv->r.min), sv->res, 0, rectsubpt(par->sr, sv->r.min), df);
	if(submit() < 0){
		unuse();
		return 0;
	}
	gpudrew(dv, par->r);
	unuse();
	return 1;
}

/*
 * vgflushhook: the screen's r is about to be shown. If the host drew
 * there, it has the pixels: only what the CPU changed is sent, and 1
 * says the transfer of r is done.
 */
static int
flushhook(Rectangle r)
{
	Vimg *v;
	int i;

	if(vg.busy)
		return 0;
	pflush();
	for(i=0; i<Nimg; i++){
		v = &vg.img[i];
		if(v->md != nil && v->screen)
			break;
	}
	if(i == Nimg || empty(meet(r, v->gpu)))
		return 0;
	if(!empty(v->cpu)){
		xfer(v, v->cpu, 1);
		v->cpu = ZR;
	}
	return 1;
}

/*
 * A colour target lined up with the depth buffer, for a layer, whose
 * depth buffer is anchored to the window and not to the screen.
 */
static struct {
	int	res, fmt, w, h, surf;
} scratch;

static int
getscratch(int fmt, int w, int h)
{
	if(scratch.res && (scratch.fmt != fmt || scratch.w < w || scratch.h < h)){
		destroy(VOsurface, scratch.surf);
		submit();
		vgfreeres(scratch.res);
		scratch.res = 0;
	}
	if(scratch.res == 0){
		scratch.res = vgnewres(VT2d, fmt, VBrender|VBsampler, w, h, fmtsize(fmt), 0);
		if(scratch.res <= 0){
			scratch.res = 0;
			return -1;
		}
		scratch.fmt = fmt;
		scratch.w = w;
		scratch.h = h;
		scratch.surf = ++vg.handle;
		cmd0(VCcreate, VOsurface, 5);
		cmd(scratch.surf);
		cmd(scratch.res);
		cmd(fmt);
		cmd(0);
		cmd(0);
	}
	return scratch.surf;
}

/* n more vertices into the batch for dst, of src's value: nil leaves it to memdraw */
static Vimg*
pbatch(Memimage *dst, Memimage *src, int op, int n)
{
	Vimg *v;
	u32int rgba;
	int alpha;

	if(vg.init <= 0 || pb.busy || vg.busy || n > Pmax)
		return nil;
	v = dst->data->hw;
	if(v == nil || v->screen || v->zero != dst->zero || v->width != dst->width)
		return nil;	/* the screen is not drawn in: see hostcopy */
	if(colorfmt(dst->chan, &alpha) != v->fmt)
		return nil;
	if(!(src->flags&Frepl) || Dx(src->r) != 1 || Dy(src->r) != 1 || src->data == dst->data)
		return nil;
	if(!rectinrect(dst->clipr, v->r))
		return nil;
	memsync(src, src->r, Mread);
	rgba = _imgtorgba(src, _pixelbits(src, src->r.min));
	if(op != S && !(op == SoverD && (rgba&0xFF) == 0xFF))
		return nil;
	if(pb.n > 0 && (pb.v != v || pb.rgba != rgba || !eqrect(pb.clip, dst->clipr) || pb.n+n > Pmax))
		pflush();
	if(pb.xy == nil && (pb.xy = malloc(2*Pmax*sizeof(float))) == nil)
		return nil;
	if(pb.n == 0){
		pb.v = v;
		pb.alpha = alpha;
		pb.rgba = rgba;
		pb.clip = dst->clipr;
		pb.bb = ZR;
	}
	return v;
}

/* a vertex at x, y in dst's pixels (centres at +0.5) */
static void
pvert(double x, double y)
{
	pb.xy[2*pb.n] = x;
	pb.xy[2*pb.n+1] = y;
	pb.n++;
}

static void
pcover(Rectangle r)
{
	pb.bb = join(pb.bb, meet(r, pb.clip));
}

static void
prect(Rectangle r)
{
	pvert(r.min.x, r.min.y);
	pvert(r.max.x, r.min.y);
	pvert(r.min.x, r.max.y);
	pvert(r.max.x, r.min.y);
	pvert(r.max.x, r.max.y);
	pvert(r.min.x, r.max.y);
	pcover(r);
}

/* the batch, drawn */
static void
pflush(void)
{
	Vimg *v;
	Rectangle r;
	float *g;
	u32int c;
	int i, n, vx, vy, busy;

	if(pb.n == 0 || pb.busy)
		return;
	pb.busy = 1;
	busy = vg.busy;
	vg.busy = 1;
	v = pb.v;
	r = pb.bb;
	n = pb.n;
	if(empty(r) || gpuuse(v) < 0)
		goto out;
	if(gvroom(n*Vfloats) < 0)
		goto out;	/* lost: should not happen */
	vx = (r.min.x + r.max.x)/2 - v->r.min.x - Vmax/2;
	vy = (r.min.y + r.max.y)/2 - v->r.min.y - Vmax/2;
	g = vg.gv;
	memset(g, 0, n*Vfloats*sizeof(float));
	for(i=0; i<n; i++){
		g[i*Vfloats+0] = (pb.xy[2*i] - v->r.min.x - vx)*2/Vmax - 1;
		g[i*Vfloats+1] = (pb.xy[2*i+1] - v->r.min.y - vy)*2/Vmax - 1;
		g[i*Vfloats+3] = 1;
	}
	if(vg.blend[S][pb.alpha] == 0)
		vg.blend[S][pb.alpha] = mkblend(S, pb.alpha);
	if(vg.dsa[0][0][0] == 0)
		vg.dsa[0][0][0] = mkdsa(0, 0, 0, nil);
	usevs(0);
	usefs(vg.fsflat);
	cmd0(VCframebuffer, 0, 3);
	cmd(1);
	cmd(0);
	cmd(surface(v));
	cmd0(VCviewport, 0, 7);
	cmd(0);
	cmd(fu(Vmax/2));
	cmd(fu(Vmax/2));
	cmd(fu(1.0));
	cmd(fu(vx + Vmax/2));
	cmd(fu(vy + Vmax/2));
	cmd(fu(0.0));
	cmd0(VCscissor, 0, 3);
	cmd(0);
	cmd((pb.clip.min.x-v->r.min.x) | (pb.clip.min.y-v->r.min.y)<<16);
	cmd((pb.clip.max.x-v->r.min.x) | (pb.clip.max.y-v->r.min.y)<<16);
	bind(VOblend, vg.blend[S][pb.alpha]);
	bind(VOdsa, vg.dsa[0][0][0]);
	c = pb.rgba;
	cmd0(VCconstbuf, 0, 2+4);
	cmd(VSfragment);
	cmd(0);
	cmd(fu((c>>24)/255.0));
	cmd(fu(((c>>16)&0xFF)/255.0));
	cmd(fu(((c>>8)&0xFF)/255.0));
	cmd(fu((c&0xFF)/255.0));
	vdraw(vg.gv, n, Vfloats);
	if(submit() == 0)
		gpudrew(v, r);
out:
	pb.n = 0;
	pb.v = nil;
	vg.busy = busy;
	pb.busy = 0;
}

/* memfillpolyhook: a convex poly, as a fan */
static int
vpoly(Memimage *dst, Point *vert, int nvert, int wind, Memimage *src, int fixshift, int op)
{
	vlong cr;
	int i, d, d0, nch, sign, s1;
	double f;
	Point a, b, c;
	Rectangle bb;

	USED(wind);
	if(!hwaccel)
		return 0;
	if(nvert < 3)
		return 0;
	/* convex: every turn the same way (ignoring straight ones) */
	sign = 0;
	for(i=0; i<nvert; i++){
		a = vert[i];
		b = vert[(i+1)%nvert];
		c = vert[(i+2)%nvert];
		cr = (vlong)(b.x-a.x)*(c.y-b.y) - (vlong)(b.y-a.y)*(c.x-b.x);
		if(cr == 0)
			continue;
		s1 = cr > 0 ? 1 : -1;
		if(sign == 0)
			sign = s1;
		else if(s1 != sign)
			return 0;
	}
	if(sign == 0)
		return 0;	/* no area: memdraw's detail may still draw pixels */
	/* and simple: going round it, x changes direction twice */
	d0 = 0;
	nch = 0;
	for(i=0; i<=nvert; i++){
		d = vert[(i+1)%nvert].x - vert[i%nvert].x;
		d = d > 0 ? 1 : d < 0 ? -1 : 0;
		if(d == 0)
			continue;
		if(d0 != 0 && d != d0)
			nch++;
		d0 = d;
	}
	if(nch > 2)
		return 0;
	if(pbatch(dst, src, op, 3*(nvert-2)) == nil)
		return 0;
	f = 1.0/(1<<fixshift);
	bb = Rect(vert[0].x, vert[0].y, vert[0].x, vert[0].y);
	for(i=1; i+1<nvert; i++){
		pvert(vert[0].x*f, vert[0].y*f);
		pvert(vert[i].x*f, vert[i].y*f);
		pvert(vert[i+1].x*f, vert[i+1].y*f);
	}
	for(i=0; i<nvert; i++){
		if(vert[i].x < bb.min.x) bb.min.x = vert[i].x;
		if(vert[i].y < bb.min.y) bb.min.y = vert[i].y;
		if(vert[i].x > bb.max.x) bb.max.x = vert[i].x;
		if(vert[i].y > bb.max.y) bb.max.y = vert[i].y;
	}
	bb.min.x >>= fixshift;
	bb.min.y >>= fixshift;
	bb.max.x = (bb.max.x >> fixshift) + 1;
	bb.max.y = (bb.max.y >> fixshift) + 1;
	pcover(bb);
	return 1;
}

/* memdischook: a line's disc end, the brush's runs of set pixels (exact) */
static int
vdisc(Memimage *dst, Rectangle r, Memimage *brush, Memimage *src, int op)
{
	uchar *b;
	int x, y, x0, n;

	if(!hwaccel || op != SoverD || brush->depth != 1)
		return 0;	/* under S the brush's clear pixels are zeroed */
	n = 0;
	for(y=0; y<Dy(r); y++){
		b = byteaddr(brush, Pt(0, y));
		for(x=0; x<Dx(r); x++)
			if((b[x>>3]>>(7-(x&7)) & 1) && (x == 0 || !(b[(x-1)>>3]>>(7-((x-1)&7)) & 1)))
				n++;
	}
	if(pbatch(dst, src, op, 6*n) == nil)
		return 0;
	for(y=0; y<Dy(r); y++){
		b = byteaddr(brush, Pt(0, y));
		x0 = -1;
		for(x=0; x<=Dx(r); x++){
			if(x < Dx(r) && (b[x>>3]>>(7-(x&7)) & 1)){
				if(x0 < 0)
					x0 = x;
			}else if(x0 >= 0){
				prect(Rect(r.min.x+x0, r.min.y+y, r.min.x+x, r.min.y+y+1));
				x0 = -1;
			}
		}
	}
	return 1;
}

static void
hooks(void)
{
	memsynchook = vsync;
	memfreehook = freed;
	memfillpolyhook = vpoly;
	memdischook = vdisc;
	gpudraw = virgldraw;
	vgflushhook = flushhook;
}

static int
vgready(void)
{
	if(vg.init == 0 && (vg.init = vginit()) > 0)
		hooks();
	return vg.init > 0;
}

/*
 * The pixel part of a program (drawprog(6)) as TGSI. Its inputs are
 * those of usevs; CONST has two pairs for each source, what to add to
 * u, v and one over the size, then the args and the constants. The
 * level of a source that has them is worked out here, as hosts do it
 * in ways of their own: half of log2 of the larger change's square.
 */
static char *opnames[Nopcode] = {
	[Omov] "MOV", [Oadd] "ADD", [Omul] "MUL", [Omad] "MAD",
	[Odp3] "DP3", [Odp4] "DP4", [Omin] "MIN", [Omax] "MAX",
	[Ocmp] "CMP", [Oflr] "FLR", [Ofrc] "FRC", [Orcp] "RCP",
	[Orsq] "RSQ", [Olg2] "LG2", [Oex2] "EX2", [Okil] "KILL_IF",
	[Oddx] "DDX", [Oddy] "DDY",
};

/* operand w, its parts taken in this order */
static char*
operand(char *p, char *e, Memprog *g, u32int w, char *order)
{
	char o[5], *file;
	int i, n;

	n = REG(w);
	file = "TEMP";
	switch(SFILE(w)){
	case Rin:
		file = "IN";
		break;
	case Rconst:
		n += g->n[Harg];
	case Rarg:
		n += g->nsrc;
		file = "CONST";
		break;
	}
	for(i=0; i<4; i++)
		o[i] = "xyzw"[SORDER(w, order[i]-'0')];
	o[4] = 0;
	return seprint(p, e, "%s%s[%d].%s", w&Oneg ? "-" : "", file, n, o);
}

static char*
texins(char *p, char *e, Memprog *g, u32int *w, char *dst, int mip)	/* tex or txl */
{
	int t, i;

	t = g->ntemp[1];	/* two temps of its own */
	i = w[2];
	p = operand(seprint(p, e, "ADD TEMP[%d].xy, ", t), e, g, w[1], "0111");
	p = seprint(p, e, ", CONST[%d].xyyy\n", i);
	p = seprint(p, e, "MUL TEMP[%d].xy, TEMP[%d].xyyy, CONST[%d].zwww\n", t, t, i);
	if(mip && OP(w[0]) == Otxl){
		/* k while z ≤ k+½: -⌊½-z⌋ */
		p = operand(seprint(p, e, "ADD TEMP[%d].w, IMM[0].xxxx, ", t), e, g, w[1]^Oneg, "2222");
		p = seprint(p, e, "\nFLR TEMP[%d].w, TEMP[%d].wwww\n", t, t);
		p = seprint(p, e, "MAX TEMP[%d].w, -TEMP[%d].wwww, IMM[0].zzzz\n", t, t);
	}else if(mip){
		t++;
		p = operand(seprint(p, e, "DDX TEMP[%d].xy, ", t), e, g, w[1], "0111");
		p = operand(seprint(p, e, "\nDDY TEMP[%d].zw, ", t), e, g, w[1], "0101");
		p = seprint(p, e, "\nMUL TEMP[%d], TEMP[%d], TEMP[%d]\n", t, t, t);
		p = seprint(p, e, "ADD TEMP[%d].xy, TEMP[%d].xzzz, TEMP[%d].ywww\n", t, t, t);
		p = seprint(p, e, "MAX TEMP[%d].x, TEMP[%d].xxxx, TEMP[%d].yyyy\n", t, t, t);
		p = seprint(p, e, "MAX TEMP[%d].x, TEMP[%d].xxxx, IMM[0].yyyy\n", t, t);
		p = seprint(p, e, "LG2 TEMP[%d].x, TEMP[%d].xxxx\n", t, t);
		p = seprint(p, e, "MUL TEMP[%d].w, TEMP[%d].xxxx, IMM[0].xxxx\n", t-1, t);
		t--;
	}
	return seprint(p, e, "%s %s, TEMP[%d], SAMP[%d], 2D\n", mip ? "TXL" : "TEX", dst, t, i);
}

static char*
progtext(char *p, char *e, Memprog *g, ulong mips)
{
	u32int *w;
	char dst[32], *d;
	int i, j, op, n;

	p = seprint(p, e, "FRAG\n");
	for(i=0; i<g->npass; i++)
		p = seprint(p, e, "DCL IN[%d], GENERIC[%d], PERSPECTIVE\n", i, i);
	p = seprint(p, e, "DCL OUT[0], COLOR\n");
	for(i=0; i<g->nsrc; i++)
		p = seprint(p, e, "DCL SAMP[%d]\n", i);
	for(i=0; i<g->nsrc; i++)
		p = seprint(p, e, "DCL SVIEW[%d], 2D, FLOAT\n", i);
	n = g->nsrc + g->n[Harg] + g->n[Hconst];
	if(n > 0)
		p = seprint(p, e, "DCL CONST[0..%d]\n", n-1);
	p = seprint(p, e, "DCL TEMP[0..%d]\n", g->ntemp[1]+1);
	p = seprint(p, e, "IMM[0] FLT32 { 0.5, 1.0, 0.0, 0.0 }\n");
	w = g->ins[1];
	for(i=0; i<g->npix; i++, w += Pins){
		op = OP(w[0]);
		d = seprint(dst, dst+sizeof dst, "%s[%d].", DFILE(w[0]) == Rout ? "OUT" : "TEMP", REG(w[0]));
		for(j=0; j<4; j++)
			if(DMASK(w[0]) & 1<<j)
				*d++ = "xyzw"[j];
		*d = 0;
		if(op == Otex || op == Otxl){
			p = texins(p, e, g, w, dst, mips>>w[2] & 1);
			continue;
		}
		p = seprint(p, e, "%s ", opnames[op]);
		if(op != Okil)
			p = seprint(p, e, "%s, ", dst);
		for(j=0; j<_opinfo[op].nsrc; j++){
			if(j > 0)
				p = seprint(p, e, ", ");
			/* what takes x alone: virglrenderer takes the result's part */
			p = operand(p, e, g, w[1+j], _opinfo[op].reads == 1 ? "0000" : "0123");
		}
		p = seprint(p, e, "\n");
	}
	return seprint(p, e, "END\n");
}

static void
dropprog(Vprog *v)
{
	if(v->fs == vg.curfs)
		usefs(vg.fs);
	if(v->fs != 0)
		destroy(VOshader, v->fs);
	free(v->w);
	memset(v, 0, sizeof *v);
}

/* the shader for g's pixel part, or 0 */
static int
progshader(Memprog *g, ulong mips)
{
	Vprog *v, *o;
	u32int *w;
	char *s, *e;
	int i, n, ntex;

	n = Pins*g->npix;
	o = vg.prog;
	for(v=vg.prog; v<vg.prog+Nprog; v++){
		if(v->fs != 0 && v->n == n && v->mips == mips
		&& v->npass == g->npass && v->nsrc == g->nsrc
		&& v->narg == g->n[Harg] && v->nkonst == g->n[Hconst]
		&& memcmp(v->w, g->ins[1], n*sizeof(u32int)) == 0){
			v->used = ++vg.tick;
			return v->fs;
		}
		if(v->used < o->used)
			o = v;
	}
	ntex = 0;
	for(i=0; i<n; i+=Pins)
		ntex += OP(g->ins[1][i]) == Otex || OP(g->ins[1][i]) == Otxl;
	i = 4096 + 128*g->npix + 512*ntex;
	s = malloc(i);
	w = malloc(n*sizeof(u32int));
	if(s == nil || w == nil)
		goto no;
	e = progtext(s, s+i, g, mips);
	if(e-s > 4*(Maxcmd-1024))
		goto no;
	dropprog(o);
	room((e-s)/4 + 16);
	o->fs = mkshader(VSfragment, s, 2048 + 16*(g->npix + 8*ntex));
	free(s);
	memmove(w, g->ins[1], n*sizeof(u32int));
	o->w = w;
	o->n = n;
	o->mips = mips;
	o->npass = g->npass;
	o->nsrc = g->nsrc;
	o->narg = g->n[Harg];
	o->nkonst = g->n[Hconst];
	o->used = ++vg.tick;
	return o->fs;
no:
	free(s);
	free(w);
	return 0;
}

/* the levels that v's image has side by side, as those of a texture */
static int
levels(Vimg *v, Memmips *m)
{
	Rectangle r;
	int k;

	if(v->mip == 0){
		r = m->level[0];
		k = vgnewres(VT2d, v->fmt, VBrender|VBsampler, Dx(r), Dy(r), v->bpp, m->n);
		if(k <= 0)
			return -1;
		v->mip = k;
		v->mipold = 1;
	}
	if(v->mipold)
		for(k=0; k<=m->n; k++)
			copyregion(v->mip, k, ZP, v->res, m->level[k]);
	v->mipold = 0;
	return 0;
}

/*
 * Whether the host's sampler reads s as protocol §5.3 says, for u, v
 * in r. Its border is transparent, which only texels with alpha can be;
 * around a depth buffer, x is 0.
 */
static int
cansample(Vsrc *s, Rectangle r)
{
	Memimage *i;
	int fmt, kind, edges;

	i = s->i;
	kind = texkind(s->mip != nil ? s->mip->i->chan : i->chan, &fmt);
	if(kind == Tnone)
		return 0;
	edges = (s->how & (Gclampu|Gclampv)) == (Gclampu|Gclampv);
	if(edges || (i->flags & Frepl) == 0)
		r = i->r;
	if(!edges && (i->flags & Frepl) == 0 && kind == Tnoalpha)
		return 0;
	return s->mip != nil || rectinrect(r, i->clipr);
}

static int
wrapof(Vsrc *s, ulong clamp)
{
	if(s->how & clamp)
		return Edge;
	return s->i->flags & Frepl ? Repeat : Border;
}

/* views, samplers and constants for the ns sources, and code's own */
static void
setsources(Vsrc *s, int ns, Memprog *code, u32int *arg)
{
	Vsrc *t;
	u32int h[Maxsrc];
	Rectangle r;
	int i, n, fmt, kind;

	if(ns > 0){
		for(i=0; i<ns; i++){
			t = &s[i];
			kind = texkind(t->mip != nil ? t->mip->i->chan : t->i->chan, &fmt);
			if(t->mip == nil)
				h[i] = view(t->v, kind);
			else{
				if(t->v->mipview == 0)
					t->v->mipview = mkview(t->v->mip, t->v->fmt, kind, t->mip->n);
				h[i] = t->v->mipview;
			}
		}
		cmd0(VCsamplerviews, 0, 2+ns);
		cmd(VSfragment);
		cmd(0);
		for(i=0; i<ns; i++)
			cmd(h[i]);
		for(i=0; i<ns; i++)
			h[i] = sampler(wrapof(&s[i], Gclampu), wrapof(&s[i], Gclampv),
				(s[i].how & Gsmooth) != 0, s[i].mip != nil);
		cmd0(VCsamplerstates, 0, 2+ns);
		cmd(VSfragment);
		cmd(0);
		for(i=0; i<ns; i++)
			cmd(h[i]);
	}
	if(code == nil){
		cmd0(VCconstbuf, 0, 2+4);
		cmd(VSfragment);
		cmd(0);
		cmd(fu(1.0/Dx(s[0].i->r)));
		cmd(fu(1.0/Dy(s[0].i->r)));
		cmd(fu(-0.5));
		cmd(0);
		return;
	}
	n = 4*(ns + code->n[Harg] + code->n[Hconst]);
	if(n == 0)
		return;
	cmd0(VCconstbuf, 0, 2+n);
	cmd(VSfragment);
	cmd(0);
	for(i=0; i<ns; i++){
		r = s[i].i->r;
		cmd(fu(-r.min.x));
		cmd(fu(-r.min.y));
		cmd(fu(1.0/Dx(r)));
		cmd(fu(1.0/Dy(r)));
	}
	for(i=0; i<4*code->n[Harg]; i++)
		cmd(arg[i]);
	for(i=0; i<4*code->n[Hconst]; i++)
		cmd(code->konst[i]);
}

/*
 * par's triangles into par->dst, clipped to r; the depth of dst
 * pixel p is at p+zoff in par->zbuf. Returns 0 to leave it to memdraw.
 * The blocks of a program's mipmaps, ddx and ddy are those of the
 * colour target, whose first pixel is dst->r.min.
 */
int
virgltri(Memtriparam *p, Rectangle r, Point zoff)
{
	Memimage *dst, *zb;
	Stencil *st;
	Memprog *code;
	Vimg *ct, *zt;
	Vsrc s[Maxsrc];
	Map m;
	Point org;
	ulong mips;
	int i, n, f, cf, zf, alpha, zfunc, zw, surf, ns, fs;

	dst = p->dst;
	zb = p->zbuf;
	code = p->code;
	if(p->prog != 0)
		return gpuleft("program");
	if(zb != nil && !(zb->flags&Fbuf))
		return gpuleft("dst");
	if(code == nil && (p->mode & (Gclampu|Gclampv) || p->mip != nil))
		return gpuleft("src");
	if(p->op >= Ncomp)	/* SmulD, SscreenD */
		return gpuleft("drawop");
	if(!vgready())
		return gpuleft("engine");
	gpuleft("memory");	/* unless it says otherwise */
	pflush();
	cf = colorfmt(dst->chan, &alpha);
	if(cf == 0)
		cf = numfmt(dst->chan);
	if(cf == 0)
		return gpuleft("dst");
	zf = 0;
	if(zb != nil && (zf = depthfmt(zb->chan)) == 0)
		return gpuleft("depth");
	if(!rectclip(&r, p->r))
		return 1;
	if(Dx(dst->r) > Vmax || Dy(dst->r) > Vmax
	|| zb != nil && (Dx(zb->r) > Vmax || Dy(zb->r) > Vmax))
		return gpuleft("size");
	ns = 1;
	if(code != nil){
		ns = code->nsrc;
		if(ns > Maxsrc || code->npass > Maxpass
		|| ns + code->n[Harg] + code->n[Hconst] > Maxconst)
			return gpuleft("program");
	}
	mips = 0;
	for(i=0; i<ns; i++){
		if(i == 0){
			s[i].i = p->src;
			s[i].how = p->mode;
			s[i].mip = p->mip;
		}else{
			s[i].i = p->more[i-1].i;
			s[i].how = p->more[i-1].how;
			s[i].mip = p->more[i-1].mip;
		}
		if(s[i].mip != nil)
			mips |= 1UL<<i;
		if(s[i].i->data == dst->data)
			return gpuleft("src");	/* read while drawn: memdraw's order */
		if(Dx(s[i].i->r) > Vmax || Dy(s[i].i->r) > Vmax)
			return gpuleft("size");
		if(!cansample(&s[i], code == nil ? reach(p) : Rect(-Far, -Far, Far, Far)))
			return gpuleft("src");
	}

	vg.busy = 1;
	ct = getimg(dst, cf, VBrender|VBsampler);
	zt = nil;
	if(zb != nil)
		zt = getimg(zb, zf, VBdepth|VBsampler);
	if(ct == nil || gpuuse(ct) < 0 || (zb != nil && (zt == nil || gpuuse(zt) < 0)))
		goto no;
	for(i=0; i<ns; i++){
		dst = s[i].mip != nil ? s[i].mip->i : s[i].i;
		if(vgscreen(dst->data->bdata, &n) != 0)
			goto no;	/* not sampled: see hostcopy */
		if(texkind(dst->chan, &f) == Tdepth)
			s[i].v = getimg(dst, f, VBdepth|VBsampler);
		else
			s[i].v = getimg(dst, f, VBrender|VBsampler);
		if(s[i].v == nil || gpuuse(s[i].v) < 0)
			goto no;
		if(s[i].mip != nil && levels(s[i].v, s[i].mip) < 0)
			goto no;
	}
	if(code == nil)
		fs = p->op == SoverD ? vg.fskill : vg.fs;
	else if((fs = progshader(code, mips)) == 0){
		gpuleft("program");
		goto no;
	}
	/*
	 * Where texel (0, 0) of the colour target is, in dst. The screen
	 * (see hostcopy), and a dst whose depth buffer is not lined up with
	 * it (a layer's), are drawn in a scratch target that is.
	 */
	org = ct->r.min;
	surf = surface(ct);
	if(zt != nil)
		surface(zt);
	if(ct->screen || zt != nil && !eqpt(addpt(org, zoff), zt->r.min)){
		if(zt != nil){
			org = subpt(zt->r.min, zoff);
			surf = getscratch(cf, Dx(zt->r), Dy(zt->r));
		}else{
			org = Pt(r.min.x & ~1, r.min.y & ~1);
			surf = getscratch(cf, r.max.x-org.x, r.max.y-org.y);
		}
		if(surf < 0)
			goto no;
		hostcopy(scratch.res, 0, subpt(r.min, org), ct->res, ct->screen, rectsubpt(r, ct->r.min), cf);
	}

	memset(&m, 0, sizeof m);
	m.ox = 16*(vlong)org.x;
	m.oy = 16*(vlong)org.y;
	m.clip = rectsubpt(insetrect(r, -1), org);
	m.v = Vmax;
	m.vx = (m.clip.min.x + m.clip.max.x)/2 - m.v/2;
	m.vy = (m.clip.min.y + m.clip.max.y)/2 - m.v/2;
	m.z16 = zf == VFz16;
	m.nf = Vfloats;
	if(code != nil){
		m.prog = 1;
		m.npass = code->npass;
		m.nf = 4 + 4*code->npass;
	}else{
		m.repl = (s[0].i->flags&Frepl) != 0;
		m.bx = p->sp.x - s[0].i->r.min.x;
		m.by = p->sp.y - s[0].i->r.min.y;
		m.tw = Dx(s[0].i->r);
		m.th = Dy(s[0].i->r);
	}
	if(gvroom((p->n/3)*Maxgv*m.nf) < 0)
		goto no;
	n = 0;
	for(i=0; i+3<=p->n; i+=3)
		n += tri(&m, &p->v[i], code != nil ? p->pass + i*4*m.npass : nil, p->mode, vg.gv + n*m.nf);
	if(n == 0){
		submit();
		unuse();
		return 1;
	}

	zfunc = p->mode&Zfuncmask;
	zw = (p->mode&Zwrite) != 0 && zt != nil;
	if(vg.blend[p->op&15][alpha] == 0)
		vg.blend[p->op&15][alpha] = mkblend(p->op, alpha);
	if(vg.dsa[zt != nil][zfunc][zw] == 0)
		vg.dsa[zt != nil][zfunc][zw] = mkdsa(zt != nil, zfunc, zw, nil);

	usevs(m.prog ? 1+m.npass : 0);
	usefs(fs);
	target(surf, zt != nil ? zt->surf : 0, &m, rectsubpt(r, org));
	bind(VOblend, vg.blend[p->op&15][alpha]);
	bind(VOrasterizer, vg.rs[(p->mode&Gcw) != 0]);
	st = p->mode & Gstencil && zt != nil ? p->stencil : nil;
	if(st != nil)
		stencil(mkdsa(1, zfunc, zw, st), st->ref);
	else
		bind(VOdsa, vg.dsa[zt != nil][zfunc][zw]);
	setsources(s, ns, code, p->arg);
	vdraw(vg.gv, n, m.nf);
	if(ns > 1){
		/* they may go before the next draw binds others */
		cmd0(VCsamplerviews, 0, 2+ns);
		cmd(VSfragment);
		cmd(0);
		for(i=0; i<ns; i++)
			cmd(0);
	}
	if(surf != ct->surf)
		hostcopy(ct->res, ct->screen, subpt(r.min, ct->r.min), scratch.res, 0, rectsubpt(r, org), cf);
	if(submit() < 0){
		unuse();
		return 0;
	}
	gpudrew(ct, r);
	if(zw || st != nil)
		gpudrew(zt, rectaddpt(r, zoff));
	unuse();
	return 1;
no:
	submit();
	unuse();
	return 0;
}

/* the columns' and rows' samples of r, in vg.taps */
static int
loadtaps(Memyuvparam *p, Rectangle r)
{
	Memyuvtap *t;
	float *b, *q;
	int i, j, n, w;

	w = Dx(r) > Dy(r) ? Dx(r) : Dy(r);
	if(w > vg.tapw){
		if(vg.taps > 0){
			destroy(VOsview, vg.tapview);
			submit();
			vgfreeres(vg.taps);
			vg.tapw = 0;
		}
		vg.taps = vgnewres(VT2d, VFr32g32b32a32, VBsampler, w, 4, 4*sizeof(float), 0);
		if(vg.taps <= 0)
			return -1;
		vg.tapw = w;
		vg.tapview = mkview(vg.taps, VFr32g32b32a32, Talpha, 0);
	}
	t = malloc(2*w*sizeof t[0]);
	if(t == nil)
		return -1;
	b = (float*)vgmem(vg.taps);
	for(i=0; i<2; i++){
		n = i == 0 ? Dx(r) : Dy(r);
		_memyuvtaps(p, i, i == 0 ? r.min.x : r.min.y, n, t, t+w);
		for(j=0; j<2*w; j++){
			if(j%w >= n)
				continue;
			q = b + 4*((2*i + j/w)*vg.tapw + j%w);
			q[0] = t[j].i;
			q[1] = t[j].j;
			q[2] = t[j].f;
		}
	}
	free(t);
	return vgput(vg.taps, 0, 0, w, 4);
}

static Vimg*
plane(Memimage *m)
{
	Vimg *v;

	v = getimg(m, VFr8, VBsampler);
	if(v == nil || gpuuse(v) < 0)
		return nil;
	view(v, Talpha);
	return v;
}

/*
 * par's picture into par->dst, clipped to r: two triangles that cover
 * it. Returns 0 to leave it to memdraw.
 */
int
virglyuv(Memyuvparam *p, Rectangle r)
{
	Memimage *dst;
	Memyuvmatrix *mat;
	Vimg *ct, *pl[3];
	Map m;
	Point org, c;
	double col[4];
	int i, cf, alpha, smooth, s, surf, samp;

	dst = p->dst;
	if(!vgready())
		return 0;
	pflush();
	if((cf = colorfmt(dst->chan, &alpha)) == 0)
		return 0;
	if(Dx(r)*Dy(r) < 64*64 && (dst->data->hw == nil || empty(meet(r, ((Vimg*)dst->data->hw)->gpu))))
		return 0;	/* memdraw is as fast */
	if(Dx(dst->r) > Vmax || Dy(dst->r) > Vmax || Dx(p->y->r) > Vmax || Dy(p->y->r) > Vmax)
		return 0;

	vg.busy = 1;
	ct = getimg(dst, cf, VBrender|VBsampler);
	if(ct == nil)
		goto no;
	pl[0] = plane(p->y);
	pl[1] = plane(p->u);
	pl[2] = plane(p->v);
	if(pl[0] == nil || pl[1] == nil || pl[2] == nil || loadtaps(p, r) < 0)
		goto no;
	/* r is overwritten: what the CPU changed there need not be sent */
	if(rectinrect(ct->cpu, r))
		ct->cpu = ZR;
	if(gpuuse(ct) < 0)
		goto no;
	org = ct->r.min;
	surf = surface(ct);
	if(ct->screen){	/* see hostcopy */
		org = r.min;
		surf = getscratch(cf, Dx(r), Dy(r));
		if(surf < 0)
			goto no;
	}

	memset(&m, 0, sizeof m);
	m.v = Vmax;
	m.vx = (r.min.x + r.max.x)/2 - org.x - m.v/2;
	m.vy = (r.min.y + r.max.y)/2 - org.y - m.v/2;
	memset(col, 0, sizeof col);
	for(i=0; i<6; i++){
		/* the corners 0 1 2, 1 3 2 */
		c.x = i == 1 || i == 3 || i == 4 ? r.max.x : r.min.x;
		c.y = i == 2 || i == 4 || i == 5 ? r.max.y : r.min.y;
		col[0] = c.x - r.min.x;
		col[1] = c.y - r.min.y;
		emit(&m, vg.gv + i*Vfloats, 16*(c.x-org.x), 16*(c.y-org.y), 0, col, 1, 0, 0, 0, 0);
	}

	samp = sampler(Border, Border, 0, 0);
	smooth = (p->flags&Ysmooth) != 0;
	target(surf, 0, &m, rectsubpt(r, org));
	if(vg.blend[S][alpha] == 0)
		vg.blend[S][alpha] = mkblend(S, alpha);
	if(vg.dsa[0][0][0] == 0)
		vg.dsa[0][0][0] = mkdsa(0, 0, 0, nil);
	bind(VOblend, vg.blend[S][alpha]);
	bind(VOdsa, vg.dsa[0][0][0]);
	usevs(0);
	usefs(vg.fsyuv[smooth]);
	cmd0(VCsamplerviews, 0, 2+4);
	cmd(VSfragment);
	cmd(0);
	cmd(vg.tapview);
	for(i=0; i<3; i++)
		cmd(pl[i]->view);
	cmd0(VCsamplerstates, 0, 2+4);
	cmd(VSfragment);
	cmd(0);
	for(i=0; i<4; i++)
		cmd(samp);
	mat = _memyuvmatrix(p->flags);
	s = smooth ? 7 : 0;
	cmd0(VCconstbuf, 0, 2+8);
	cmd(VSfragment);
	cmd(0);
	cmd((1<<(Yuvcbits-1+s)) - (mat->y0<<s)*mat->y);
	cmd(mat->y);
	cmd(-(128<<s));
	cmd(Yuvcbits+s);
	cmd(mat->rv);
	cmd(mat->gu);
	cmd(mat->gv);
	cmd(mat->bu);
	vdraw(vg.gv, 6, Vfloats);
	/* the planes may go before the next draw binds others */
	cmd0(VCsamplerviews, 0, 2+4);
	cmd(VSfragment);
	cmd(0);
	for(i=0; i<4; i++)
		cmd(0);
	if(surf != ct->surf)
		hostcopy(ct->res, ct->screen, subpt(r.min, ct->r.min), scratch.res, 0, rectsubpt(r, org), cf);
	if(submit() < 0)
		goto no;
	gpudrew(ct, r);
	unuse();
	return 1;
no:
	submit();
	unuse();
	return 0;
}
