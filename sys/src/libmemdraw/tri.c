#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "tri.h"
#include "flt.h"
#include "prog.h"

/*
 * Triangles ('T', 'G', draw3d doc/protocol.md §4, §5) in software.
 * Each interpolated value is a ratio P/den, P linear in the pixel.
 * It is stepped from pixel to pixel as an exact floor quotient and
 * remainder (draw3d doc/m2.md), so coverage, z, c and affine u, v
 * are those of the exact definition, bit for bit. So are the ends of
 * each span, stepped from row to row the same way.
 *
 * A built-in program ('G', §10.4) reads up to three sources; each is
 * a Tex, sampled on its own, and the samples of a chunk of pixels are
 * then combined into one before the colour is multiplied in.
 *
 * With a client's pixel part none of that: what the vertices pass on is
 * v0 + s·(v1-v0) + t·(v2-v0) in float32, where s and t are the weights
 * of v1 and v2 at the pixel, in perspective, and progrun.c runs it on W
 * pixels at a time.
 */

typedef struct Val Val;
typedef struct Ratio Ratio;
typedef struct Bound Bound;
typedef struct Tex Tex;
typedef struct Step Step;
typedef struct Tri Tri;
typedef struct Spanbuf Spanbuf;

struct Val
{
	uvlong	q;	/* floor, modulo 2^64 */
	uvlong	r;	/* remainder, 0 ≤ r < den */
};

struct Ratio
{
	Val	v;	/* at (t->x, y) */
	uvlong	qx, kx;	/* one pixel right adds qx + (den-kx)/den */
	uvlong	qy, ky;	/* one row down */
	uvlong	den;
};

/* where one edge lets a span start or end, from row to row */
struct Bound
{
	int	kind;
	Val	k;	/* in pixels from x0 */
	uvlong	qy, ky;
	uvlong	den;
	vlong	e;	/* Bnone, Ball: the edge function */
	vlong	ey;
};

enum
{
	Rz,
	Rr, Rg, Rb, Ra,
	Ru,
	Rv,
	Ru2,	/* the second u, v */
	Rv2,
	Rd,	/* perspective: ⌊2^31·Σλq⌋; Ru, Rv, … are then ⌊Σλqu⌋ */
	Nratio,
	Rs	= Ru,	/* with a pixel part: ⌊2^31·λ₁q₁⌋ */
	Rt	= Rv,	/* and ⌊2^31·λ₂q₂⌋ */

	Bstart	= 0,	/* the span starts at x0+k */
	Bend,	/* the span ends after x0+k */
	Bflat,	/* a horizontal edge: all or nothing */

	Frac	= 1<<16,
	Chunk	= 64,	/* pixels a span loop does at a time */
	Edge	= 8,	/* perspective u within this of a texel edge is checked */
	Miprun	= 8,	/* pixels in perspective that share a mipmap level */
	Short	= 8,	/* a shorter span divides at every pixel, not in pieces */

	Fgen	= 0,	/* pixel formats with fast paths */
	Frgba,
	Fxrgb,
	Fargb,
	Fplane,	/* a video plane, sampled to 8.16 */
	Fdepth,	/* a depth buffer, for a pixel part */
	Fnum16,	/* half floats, ABGR64, and */
	Fnum32,	/* float32s, ABGR128 (num.c): pixels of other sizes than 4 bytes */

	Ntex	= 3,	/* sources of a built-in program */

	Reach	= 1<<15,	/* texels that u, v can be from sp, */
	Progreach	= 1<<24,	/* and in a client's program */
};

/* a source */
struct Tex
{
	Memimage	*src;
	Point	sp;
	u32int	how;	/* Gsmooth, Gclampu, Gclampv, Gmip */
	int	halfu, halfv;	/* 1: a chroma plane half as wide, high */
	vlong	ou, ov;	/* its corner in u, v, which halving leaves */
	int	sfmt;
	int	sall;	/* src->clipr cuts no reachable texel */
	int	smask;	/* src->r is replicated, a power of 2 wide and high */
	int	sfast;	/* 32-bit texels in a rectangle k, addressed directly */
	uchar	*sbase;	/* k.min's texel */
	uvlong	sstride;	/* bytes per row */
	uvlong	sw, sh;	/* Dx, Dy of k */
	int	sx, sy;	/* sp - k.min */

	Memmips	*mip;	/* its levels, or nil: k is then the current one's place */
	int	level;
	int	swrap;	/* replicated, but smask is not set */
	vlong	mu, mv;	/* sp - src->r.min, 16.16 */
	double	gu[3], gv[3], gd[3];	/* perspective: Σequ, Σeqv, Σeq at (x0, y0), their steps */

	int	ru, rv;	/* the ratios of its u, v */
	Point	uv[3];	/* at t[i] */
	int	one;	/* u, v constant: one sample */
	u32int	s;	/* the sample, when one */
};

struct Tri
{
	Memimage	*dst;
	Memimage	*zb;
	Point	zoff;	/* the depth of dst pixel p is at p+zoff */
	u32int	mode;
	Stencil	*stencil;	/* or nil */
	int	front;	/* the side of it that shows */
	int	op;
	int	dfmt;
	int	prog;
	Tex	*tex;
	int	ntex;	/* 0 with a pixel part, which reads them itself */
	vlong	m[3][4];	/* Pyuv: args times 2^msh */
	int	msh[3];

	Regs	*regs;	/* a client's pixel part, or nil */
	uchar	*in;	/* the parts it reads of what is passed on */
	int	npass;	/* in fours */
	u32int	*lerp;	/* v0, v1-v0 and v2-v0 of each passed-on number */
	int	wsh;	/* their weights are stepped times 2^wsh */
	int	block;	/* it runs on blocks of 2×2 pixels, for mipmaps, ddx and ddy */
	uchar	run[W];	/* the pixels it runs on that are drawn */
	Numbuf	*num;	/* if dst or a source has floats */

	Vertex	*t[3];	/* clockwise on screen (y down) */
	vlong	e[3];	/* edge functions at (x0, y0), e[i] opposite t[i] */
	vlong	ex[3];	/* their steps */
	vlong	ey[3];
	uvlong	area;	/* twice the area, 28.4² */
	int	ebits;	/* every |e|, |ex|, |ey| < 2^ebits */
	vlong	x0, y0;
	vlong	x;	/* where the ratios are, on the row */

	int	persp;
	int	one;	/* every source is */
	int	flat;	/* c constant */
	int	gray;	/* r = g = b at each vertex, a constant: only Rr is stepped */
	u32int	c;
	u32int	s;	/* the samples combined, when one */

	Bound	b[3];
	Ratio	r[Nratio];
	int	act[Nratio];	/* the ratios in use */
	int	nact;
	Spanbuf	*buf;
};

/* a ratio being stepped along a span */
typedef struct Lin Lin;
struct Lin
{
	uvlong	q, r;
	uvlong	qx, kx, den;
};

/*
 * A ratio whose values fit in 32 bits at covered pixels: z, c and
 * affine u, v (m2.md §5). With den < 2^32 it is stepped in 32 bits,
 * q modulo 2^32, so 32-bit targets need no runtime calls per pixel.
 */
typedef struct Run Run;
struct Run
{
	int	big;	/* den ≥ 2^32: stepped in l */
	Lin	l;
	u32int	q, r, qx, kx, den;
};

/* a source's u, v along a span */
struct Step
{
	Run	u, v;
	Lin	pu, pv, d;	/* perspective */
};

/* span's arrays, off the stack: a kernel stack is 4K on 386 */
struct Spanbuf
{
	u32int	zf[Chunk];
	u32int	frag[Ntex][Chunk];
	Step	st[Ntex];
	u32int	ch[4][Chunk];
	uvlong	nu[Chunk];
	uvlong	nv[Chunk];
	uvlong	dd[Chunk];
	uchar	ok[Chunk];
	uchar	pass[Chunk];	/* ok, but for a pixel that only changes its stencil */
	uchar	stencil[Chunk];	/* what each becomes, if it isn't discarded */
	Lin	pix[2][3];	/* Rs, Rt and Rd along this row, and along its block's other */
	/* for W pixels of a client's program */
	vlong	val[3][W];	/* the same */
	vlong	fu[W], fv[W];
	u32int	ws[W], wt[W];	/* the weights */
	u32int	tmp[W];
	u32int	full[W];
};

static vlong
fdiv(vlong a, vlong b)	/* ⌊a/b⌋, b > 0 */
{
	vlong q;

	q = a/b;
	if(a%b != 0 && a < 0)
		q--;
	return q;
}

static int
wrap(vlong a, int n)	/* a mod n in [0, n) */
{
	a %= n;
	return a < 0 ? a+n : a;
}

static int
pow2(int n)
{
	return n > 0 && (n & (n-1)) == 0;
}

static vlong
clamp(vlong a, vlong lo, vlong hi)	/* into [lo, hi) */
{
	return a < lo ? lo : a >= hi ? hi-1 : a;
}

/* memdraw's CALC11 and CALC12: a·v/255 rounded to nearest */
static u32int
calc11(u32int a, u32int v)
{
	u32int t;

	t = a*v + 128;
	return (t + (t>>8)) >> 8;
}

static u32int
calc12(u32int a1, u32int v1, u32int a2, u32int v2)
{
	u32int t;

	t = a1*v1 + a2*v2 + 128;
	return (t + (t>>8)) >> 8;
}

/* channel by channel product, premultiplied 0xRRGGBBAA */
static u32int
mulrgba(u32int s, u32int c)
{
	if(c == 0xFFFFFFFF)
		return s;
	return calc11(s>>24, c>>24)<<24 | calc11(s>>16&0xFF, c>>16&0xFF)<<16
		| calc11(s>>8&0xFF, c>>8&0xFF)<<8 | calc11(s&0xFF, c&0xFF);
}

/* s over d, saturating (Q30) */
static u32int
over(u32int s, u32int d)
{
	u32int fd, r, x;
	int k;

	fd = 255 - (s&0xFF);
	r = 0;
	for(k=24; k>=0; k-=8){
		x = calc12(255, s>>k & 0xFF, fd, d>>k & 0xFF);
		if(x > 255)
			x = 255;
		r |= x<<k;
	}
	return r;
}

/* compositing as memdraw does it with an opaque mask, saturating (Q18, Q30) */
static u32int
composite(int op, u32int s, u32int d)
{
	u32int sa, da, fs, fd, r, x;
	int k;

	sa = s & 0xFF;
	da = d & 0xFF;
	switch(op){
	default:
	case Clear:	fs = 0; fd = 0; break;
	case DoutS:	fs = 0; fd = 255-sa; break;
	case SoutD:	fs = 255-da; fd = 0; break;
	case SxorD:	fs = 255-da; fd = 255-sa; break;
	case DinS:	fs = 0; fd = sa; break;
	case D:	return d;
	case DatopS:	fs = 255-da; fd = sa; break;
	case DoverS:	fs = 255-da; fd = 255; break;
	case SinD:	fs = da; fd = 0; break;
	case SatopD:	fs = da; fd = 255-sa; break;
	case S:	return s;
	case SoverD:
		if(sa == 255)
			return s;
		fs = 255; fd = 255-sa;
		break;
	case SmulD:	fs = 0; fd = 255-sa; break;	/* fs, fd per channel below */
	case SscreenD:	fs = 255; fd = 0; break;
	}
	r = 0;
	for(k=24; k>=0; k-=8){
		if(op == SmulD)
			fs = d>>k & 0xFF;
		else if(op == SscreenD)
			fd = 255 - (s>>k & 0xFF);
		x = calc12(fs, s>>k & 0xFF, fd, d>>k & 0xFF);
		if(x > 255)
			x = 255;
		r |= x<<k;
	}
	return r;
}

static u32int
getle(uchar *p)
{
	return p[0] | p[1]<<8 | p[2]<<16 | (u32int)p[3]<<24;
}

static void
putle(uchar *p, u32int v)
{
	p[0] = v;
	p[1] = v>>8;
	p[2] = v>>16;
	p[3] = v>>24;
}

static int
pixfmt(Memimage *i)
{
	switch(i->chan){
	case RGBA32:
		return Frgba;
	case XRGB32:
		return Fxrgb;
	case ARGB32:
		return Fargb;
	case Z16:
	case Z24X8:
	case ZAUTO:
	case Z24S8:
		return Fdepth;
	case ABGR64:
		return Fnum16;
	case ABGR128:
		return Fnum32;
	}
	return Fgen;
}

/*
 * A pixel of a fast format as premultiplied 0xRRGGBBAA, and back:
 * a rotation, and alpha 255 or x 0 without an alpha channel.
 */
static int frot[] = { [Frgba] 0, [Fxrgb] 8, [Fargb] 8 };
static u32int fone[] = { [Frgba] 0, [Fxrgb] 0xFF, [Fargb] 0 };
static u32int fmask[] = { [Frgba] ~0, [Fxrgb] 0x00FFFFFF, [Fargb] ~0 };

static u32int
fromfmt(int f, u32int v)
{
	return ((uvlong)v<<32 | v) >> (32-frot[f]) | fone[f];
}

static u32int
tofmt(int f, u32int v)
{
	return ((uvlong)v<<32 | v) >> frot[f] & fmask[f];
}

/* the pixel at p as premultiplied 0xRRGGBBAA; alpha 255 without an alpha channel */
static u32int
getrgba(Memimage *i, int f, Point p)
{
	if(f != Fgen)
		return fromfmt(f, getle(byteaddr(i, p)));
	return _imgtorgba(i, _pixelbits(i, p));
}

static void
putrgba(Memimage *i, Point p, u32int v)
{
	uchar *a;
	int d, sh, n;
	u32int m;

	a = byteaddr(i, p);
	v = _rgbatoimg(i, v);
	switch(d = i->depth){
	case 1:
	case 2:
	case 4:
		n = 8/d;
		sh = d*(n-1-p.x%n);
		m = ((1<<d)-1) << sh;
		*a = (*a & ~m) | (v<<sh & m);
		break;
	case 8:
		a[0] = v;
		break;
	case 16:
		a[0] = v;
		a[1] = v>>8;
		break;
	case 24:
		a[0] = v;
		a[1] = v>>8;
		a[2] = v>>16;
		break;
	case 32:
		putle(a, v);
		break;
	}
}

/* a depth buffer's bits, and what is in them at p */
static int
depthbits(Memimage *i)
{
	return i->chan == Z24X8 || i->chan == Z24S8 ? 24 : i->depth;
}

/* the stencil v after op, in the bits that may change */
static int
stencilop(Stencil *s, int op, int v)
{
	int r;

	switch(op){
	default:
		return v;
	case Stzero:
		r = 0;
		break;
	case Streplace:
		r = s->ref;
		break;
	case Stinc:
		r = v == 0xFF ? v : v+1;
		break;
	case Stdec:
		r = v == 0 ? v : v-1;
		break;
	case Stincwrap:
		r = v+1;
		break;
	case Stdecwrap:
		r = v-1;
		break;
	case Stinvert:
		r = ~v;
		break;
	}
	return v ^ (v^r) & s->wmask;
}

/* whether a stands to b as func, a set of relations, says: 1 <, 2 =, 4 > */
static int
stands(int func, u32int a, u32int b)
{
	return func >> (a < b ? 0 : a == b ? 1 : 2) & 1;
}

static u32int
depthat(Memimage *i, Point p)
{
	uchar *b;

	b = byteaddr(i, p);
	if(i->depth == 16)
		return b[0] | b[1]<<8;
	return getle(b) >> 32-depthbits(i);
}

/*
 * The texel at sp + (x, y), as draw does it (§5.3): the point must
 * lie in clipr; a replicated src repeats src->r over the plane, any
 * other src is 0 outside src->r, but where the mode has Gclampu or
 * Gclampv src->r's edge goes on instead.
 */
static u32int
texel(Tex *t, vlong x, vlong y)
{
	Memimage *s;
	Rectangle *r;

	if(t->sfast){
		/*
		 * k is src->r, replicated and a power of 2 in size, or
		 * src->r ∩ clipr of a src not replicated, 0 outside it
		 */
		x += t->sx;
		y += t->sy;
		if(t->how&Gclampu)
			x = clamp(x, 0, t->sw);
		if(t->how&Gclampv)
			y = clamp(y, 0, t->sh);
		if(t->smask){
			x &= t->sw-1;
			y &= t->sh-1;
		}else if(t->swrap){
			x = wrap(x, t->sw);
			y = wrap(y, t->sh);
		}else if((uvlong)x >= t->sw || (uvlong)y >= t->sh)
			return 0;
		if(t->sfmt == Fplane)
			return t->sbase[y*t->sstride + x];
		return fromfmt(t->sfmt, getle(t->sbase + y*t->sstride + 4*x));
	}
	s = t->src;
	x += t->sp.x;
	y += t->sp.y;
	r = &s->r;
	if(t->how&Gclampu)
		x = clamp(x, r->min.x, r->max.x);
	if(t->how&Gclampv)
		y = clamp(y, r->min.y, r->max.y);
	if(!t->sall){
		r = &s->clipr;
		if(x < r->min.x || x >= r->max.x || y < r->min.y || y >= r->max.y)
			return 0;
		r = &s->r;
	}
	if(s->flags&Frepl){
		x = r->min.x + wrap(x - r->min.x, Dx(*r));
		y = r->min.y + wrap(y - r->min.y, Dy(*r));
	}else if(x < r->min.x || x >= r->max.x || y < r->min.y || y >= r->max.y)
		return 0;
	if(t->sfmt == Fplane)
		return *byteaddr(s, Pt(x, y));
	if(t->sfmt == Fdepth)
		return depthat(s, Pt(x, y));
	return getrgba(s, t->sfmt, Pt(x, y));
}

/* where the texel of an image of floats is, by the same rules, or nil where it is 0 */
static uchar*
numaddr(Tex *t, vlong x, vlong y)
{
	Rectangle *r;
	Point p;

	x += t->sx;
	y += t->sy;
	if(t->how&Gclampu)
		x = clamp(x, 0, t->sw);
	if(t->how&Gclampv)
		y = clamp(y, 0, t->sh);
	if(!t->sall){
		r = &t->src->clipr;
		p = t->src->r.min;
		if(x+p.x < r->min.x || x+p.x >= r->max.x || y+p.y < r->min.y || y+p.y >= r->max.y)
			return nil;
	}
	if(t->smask){
		x &= t->sw-1;
		y &= t->sh-1;
	}else if(t->swrap){
		x = wrap(x, t->sw);
		y = wrap(y, t->sh);
	}else if((uvlong)x >= t->sw || (uvlong)y >= t->sh)
		return nil;
	return t->sbase + y*t->sstride + x*(t->src->depth/8);
}

/* bytes 0 and 2 of s, 32 bits apart */
static uvlong
lanes(u32int s)
{
	return (s & 0xFF) | (uvlong)(s & 0xFF0000) << 16;
}

static u32int
blend(uvlong gy, uvlong fy, uvlong a, uvlong b)
{
	return (gy*a + fy*b + (1ULL<<31)) >> 32;
}

/* a video plane's sample at (u, v) of the luma, 8.16 and rounded to nearest */
static u32int
planesample(Tex *t, vlong u, vlong v)
{
	uvlong fx, fy, a, b;
	vlong i, j;

	u = (u - t->ou >> t->halfu) + t->ou;
	v = (v - t->ov >> t->halfv) + t->ov;
	if(!(t->how&Gsmooth))
		return texel(t, u>>16, v>>16) << 16;
	u -= Frac/2;
	v -= Frac/2;
	i = u>>16;
	j = v>>16;
	fx = u & (Frac-1);
	fy = v & (Frac-1);
	a = (Frac-fx)*texel(t, i, j) + fx*texel(t, i+1, j);
	b = (Frac-fx)*texel(t, i, j+1) + fx*texel(t, i+1, j+1);
	return ((Frac-fy)*a + fy*b + Frac/2) >> 16;
}

/* read tx's level k from now on */
static void
setlevel(Tex *tx, int k)
{
	Rectangle r;

	r = tx->mip->level[k];
	tx->level = k;
	tx->sbase = byteaddr(tx->mip->i, r.min);
	tx->sw = Dx(r);
	tx->sh = Dy(r);
	tx->smask = tx->swrap = 0;
	if(tx->src->flags & Frepl){
		tx->smask = pow2(tx->sw) && pow2(tx->sh);
		tx->swrap = !tx->smask;
	}
}

/* n, 16.16 in a level 0 of size full, in one of size part */
static vlong
scaled(vlong n, int k, int full, int part)
{
	if(pow2(full) && full>>k != 0)
		return n >> k;
	return fdiv(n*part, full);
}

/* u or v, 16.16 from the corner of an image with levels, in its current one */
static vlong
inlevel(Tex *t, vlong n, int full, int part)
{
	if(t->level == 0)
		return n;
	return scaled(n, t->level, full, part);
}

/*
 * The level for pixel (x, y), counted from (x0, y0): 0 while u, v
 * change by at most √2 to the next pixel, and one more for each
 * doubling (§10.3). In doubles, so a tie may go either way.
 */
static int
levelat(Tex *tx, double x, double y)
{
	double u, v, d, a, b, m, m1, lim;
	int k;

	u = tx->gu[0] + x*tx->gu[1] + y*tx->gu[2];
	v = tx->gv[0] + x*tx->gv[1] + y*tx->gv[2];
	d = tx->gd[0] + x*tx->gd[1] + y*tx->gd[2];
	a = tx->gu[1]*d - u*tx->gd[1];
	b = tx->gv[1]*d - v*tx->gd[1];
	m = a*a + b*b;
	a = tx->gu[2]*d - u*tx->gd[2];
	b = tx->gv[2]*d - v*tx->gd[2];
	m1 = a*a + b*b;
	if(m1 > m)
		m = m1;
	d *= d;
	lim = 2.0*Frac*Frac*d*d;
	for(k=0; k<tx->mip->n && m>lim; k++)
		lim *= 4;
	return k;
}

/*
 * Sample at (u, v), 16.16 texels from sp (§5.3, §5.4). If wide is not
 * nil the channels go there instead, red first, in 8.16.
 */
static u32int
sample(Tex *t, vlong u, vlong v, u32int *wide)
{
	u32int s0, s1, s2, s3;
	uvlong fx, fy, gx, gy, a0, a1, b0, b1, x0, x1;
	uchar *y0, *y1;
	vlong i, j;

	if(t->sfmt == Fplane)
		return planesample(t, u, v);
	if(t->mip != nil){
		u = inlevel(t, u + t->mu, Dx(t->mip->r), t->sw);
		v = inlevel(t, v + t->mv, Dy(t->mip->r), t->sh);
	}
	if(!(t->how&Gsmooth)){
		s0 = texel(t, u>>16, v>>16);
		if(wide != nil){
			wide[0] = s0>>24 << 16;
			wide[1] = (s0>>16 & 0xFF) << 16;
			wide[2] = (s0>>8 & 0xFF) << 16;
			wide[3] = (s0 & 0xFF) << 16;
		}
		return s0;
	}
	u -= Frac/2;
	v -= Frac/2;
	i = u>>16;
	j = v>>16;
	fx = u & (Frac-1);
	fy = v & (Frac-1);
	gx = Frac - fx;
	gy = Frac - fy;
	if(t->smask && !(t->how&(Gclampu|Gclampv))){
		/* the four texels of a replicated power-of-2 src, addressed once */
		x0 = (i + t->sx) & (t->sw-1);
		x1 = (x0 + 1) & (t->sw-1);
		y0 = t->sbase + ((j + t->sy) & (t->sh-1))*t->sstride;
		y1 = t->sbase + ((j + t->sy + 1) & (t->sh-1))*t->sstride;
		s0 = fromfmt(t->sfmt, getle(y0 + 4*x0));
		s1 = fromfmt(t->sfmt, getle(y0 + 4*x1));
		s2 = fromfmt(t->sfmt, getle(y1 + 4*x0));
		s3 = fromfmt(t->sfmt, getle(y1 + 4*x1));
	}else{
		s0 = texel(t, i, j);
		s1 = texel(t, i+1, j);
		s2 = texel(t, i, j+1);
		s3 = texel(t, i+1, j+1);
	}
	/*
	 * Each channel is ⌊(2^31 + Σ w·s)/2^32⌋, w = gx·gy, fx·gy, gx·fy,
	 * fx·fy: done as gy·(gx·s0 + fx·s1) + fy·(gx·s2 + fx·s3), the
	 * inner sums two channels at a time, 32 bits apart; each is below
	 * 2^24, so they cannot carry into one another.
	 */
	a0 = gx*lanes(s0) + fx*lanes(s1);
	b0 = gx*lanes(s2) + fx*lanes(s3);
	a1 = gx*lanes(s0>>8) + fx*lanes(s1>>8);
	b1 = gx*lanes(s2>>8) + fx*lanes(s3>>8);
	if(wide != nil){
		wide[0] = (gy*(a1>>32) + fy*(b1>>32)) >> 16;
		wide[1] = (gy*(a0>>32) + fy*(b0>>32)) >> 16;
		wide[2] = (gy*(a1&0xFFFFFFFF) + fy*(b1&0xFFFFFFFF)) >> 16;
		wide[3] = (gy*(a0&0xFFFFFFFF) + fy*(b0&0xFFFFFFFF)) >> 16;
		return 0;
	}
	return blend(gy, fy, a0>>32, b0>>32) << 16
		| blend(gy, fy, a1>>32, b1>>32) << 24
		| blend(gy, fy, a0 & 0xFFFFFFFF, b0 & 0xFFFFFFFF)
		| blend(gy, fy, a1 & 0xFFFFFFFF, b1 & 0xFFFFFFFF) << 8;
}

static int
nbits(uvlong x)
{
	int n;

	n = 0;
	if(x >= 1ULL<<32){ n += 32; x >>= 32; }
	if(x >= 1<<16){ n += 16; x >>= 16; }
	if(x >= 1<<8){ n += 8; x >>= 8; }
	if(x >= 1<<4){ n += 4; x >>= 4; }
	if(x >= 1<<2){ n += 2; x >>= 2; }
	if(x >= 1<<1){ n += 1; x >>= 1; }
	return n + x;
}

/*
 * u in 16.16 from n = ⌊Σλqu⌋ and d = ⌊2^31·Σλq⌋ ≥ 2^31 (m2.md §3):
 * d cut to its top 32 bits, d>>t, then one 64 by 32-bit division.
 */
static vlong
persp1(vlong n, uvlong d, int t)
{
	vlong num;

	if(t <= 31)
		num = (vlong)((uvlong)n << (31-t));
	else
		num = n >> (t-31);
	return fdiv(num, d);
}

/* u and v from nu, nv and their d */
static void
persp2(vlong nu, vlong nv, uvlong d, vlong *u, vlong *v)
{
	int t;

	t = nbits(d) - 32;
	d >>= t;
	*u = persp1(nu, d, t);
	*v = persp1(nv, d, t);
}

/*
 * Near a texel edge, the exact ⌊u⌋ of Σe·q·u / (2^16·Σe·q) at pixel
 * (x, y), for exact nearest sampling. u is within Edge of the exact value.
 */
static vlong
exactu(Tri *t, Tex *tx, vlong x, vlong y, vlong u, int k)
{
	Wide w;
	vlong e, f, fl;
	int i;

	fl = u>>16 << 16;
	if((u & (Frac-1)) >= Frac/2)
		fl += Frac;	/* the edge it is near */
	wzero(&w);
	for(i=0; i<3; i++){
		/* in steps: 8c runs out of registers on the whole */
		e = (x - t->x0)*t->ex[i];
		e += (y - t->y0)*t->ey[i];
		e += t->e[i];
		f = k ? tx->uv[i].y : tx->uv[i].x;
		wmuladd(&w, e, (vlong)t->t[i]->q * f);
		wmuladd(&w, e, -(vlong)t->t[i]->q * fl);
	}
	/* the sign of Σe·q·(u - fl) is that of u - fl, since Σe·q > 0 */
	if(w.l[Nwide-1]>>31)
		return fl - Frac;
	return fl;
}

static void
step(Val *v, uvlong q, uvlong k, uvlong den)
{
	uvlong b;

	/* without a branch: carries look random to a predictor (m2.md §2) */
	b = v->r < k;
	v->r = v->r - k + (den & -b);
	v->q += q + 1 - b;
}

static void
unstep(Val *v, uvlong q, uvlong k, uvlong den)
{
	if(v->r >= den-k){
		v->r -= den-k;
		v->q -= q;
	}else{
		v->r += k;
		v->q -= q+1;
	}
}

static void
split(Val *v, Wide *w, uvlong den)
{
	wdiv(w, den, &v->q, &v->r);
}

static uvlong
mag(vlong a)
{
	return a < 0 ? -(uvlong)a : a;
}

/* ⌊a/den⌋ and the remainder, in 64 bits */
static void
vsplit(Val *v, vlong a, uvlong den)
{
	vlong q;
	int a32, d32, q32, r32;

	if(a == (int)a && den < 1U<<31){
		/* 32-bit division is the cheaper on most machines */
		a32 = a;
		d32 = den;
		q32 = a32/d32;
		r32 = a32%d32;
		if(r32 < 0){
			q32--;
			r32 += d32;
		}
		v->q = (vlong)q32;
		v->r = r32;
		return;
	}
	q = fdiv(a, den);
	v->q = q;
	v->r = a - q*(vlong)den;
}

/* Σ e·f + add, when no product or sum can pass 2^63 */
static vlong
vsum(vlong *e, vlong *f, vlong add)
{
	return e[0]*f[0] + e[1]*f[1] + e[2]*f[2] + add;
}

/*
 * (Σ e·f + add)/den at (x0, y0), and its steps. Small triangles
 * have small e, so the sums usually fit in 64 bits.
 */
static void
setratio(Tri *t, int n, vlong *f, vlong add, uvlong den)
{
	Ratio *p;
	Wide w;
	Val s;
	uvlong m;
	int i;

	p = &t->r[n];
	p->den = den;
	m = mag(f[0]) | mag(f[1]) | mag(f[2]);
	if(t->ebits + nbits(m) + 2 < 63 && mag(add) < 1ULL<<61 && den < 1ULL<<62){
		vsplit(&p->v, vsum(t->e, f, add), den);
		vsplit(&s, vsum(t->ex, f, 0), den);
		p->qx = s.q;
		p->kx = den - s.r;
		vsplit(&s, vsum(t->ey, f, 0), den);
		p->qy = s.q;
		p->ky = den - s.r;
		t->act[t->nact++] = n;
		return;
	}
	wzero(&w);
	for(i=0; i<3; i++)
		wmuladd(&w, t->e[i], f[i]);
	waddv(&w, add);
	split(&p->v, &w, den);
	wzero(&w);
	for(i=0; i<3; i++)
		wmuladd(&w, t->ex[i], f[i]);
	split(&s, &w, den);
	p->qx = s.q;
	p->kx = den - s.r;
	wzero(&w);
	for(i=0; i<3; i++)
		wmuladd(&w, t->ey[i], f[i]);
	split(&s, &w, den);
	p->qy = s.q;
	p->ky = den - s.r;
	t->act[t->nact++] = n;
}

/* rounded to nearest, halves up: (2·Σe·f + A)/2A */
static void
setround(Tri *t, int n, u32int f0, u32int f1, u32int f2)
{
	vlong f[3];

	f[0] = 2*(vlong)f0;
	f[1] = 2*(vlong)f1;
	f[2] = 2*(vlong)f2;
	setratio(t, n, f, t->area, 2*t->area);
}

/*
 * Where edge i lets spans start or end. The centre at x0+k is inside
 * when e + k·ex - bias ≥ 0, bias 0 on a top or left edge (§5.1), else 1.
 */
static void
setbound(Tri *t, int i, int tl)
{
	Bound *b;
	Wide w;
	Val s;
	vlong bias, e, ex, ey;

	b = &t->b[i];
	bias = !tl;
	e = t->e[i];
	ex = t->ex[i];
	ey = t->ey[i];
	if(ex == 0){
		b->kind = Bflat;
		b->e = e - bias;
		b->ey = ey;
		return;
	}
	wzero(&w);
	if(ex > 0){
		/* k ≥ ⌈(bias - e)/ex⌉ = ⌊(bias - e + ex - 1)/ex⌋ */
		b->kind = Bstart;
		b->den = ex;
		if(t->ebits < 61)
			vsplit(&b->k, bias + ex - 1 - e, b->den);
		else{
			waddv(&w, bias + ex - 1);
			wmuladd(&w, e, -1);
			split(&b->k, &w, b->den);
		}
		ey = -ey;
	}else{
		/* k ≤ ⌊(e - bias)/-ex⌋ */
		b->kind = Bend;
		b->den = -ex;
		if(t->ebits < 61)
			vsplit(&b->k, e - bias, b->den);
		else{
			waddv(&w, -bias);
			wmuladd(&w, e, 1);
			split(&b->k, &w, b->den);
		}
	}
	vsplit(&s, ey, b->den);
	b->qy = s.q;
	b->ky = b->den - s.r;
}

/*
 * Move the ratios along the row to x. A step adds qx + f/den,
 * f = den-kx, so n steps right add n·qx + ⌊(r + n·f)/den⌋ to q:
 * one division when n·f cannot overflow, else n steps.
 */
static void
moveto(Tri *t, vlong x)
{
	Ratio *r;
	uvlong f, a, n;
	vlong i;
	int k;

	for(k=0; k<t->nact; k++){
		r = &t->r[t->act[k]];
		if(x > t->x && r->den < 1ULL<<32 && x - t->x < 1LL<<31){
			n = x - t->x;
			f = r->den - r->kx;
			a = r->v.r + n*f;
			r->v.q += n*r->qx + a/r->den;
			r->v.r = a%r->den;
			continue;
		}
		for(i=t->x; i<x; i++)
			step(&r->v, r->qx, r->kx, r->den);
		for(i=t->x; i>x; i--)
			unstep(&r->v, r->qx, r->kx, r->den);
	}
	t->x = x;
}

/*
 * 1: perspective u, v computed at every pixel, exact for nearest
 * sampling, as draw3d's tests want; 0: in pieces (m2.md §5)
 */
int memtriexact;

/*
 * Perspective in pieces (m2.md §5): u at the ends of a piece of at
 * most 16 pixels, linear in between. A piece is halved while
 * |Δu|·|ΔD| > 4·min(D)·¼ texel, which keeps it within ¼ texel of
 * the projective u, inside §5.5's ½.
 */
static int
bent(vlong ua, vlong ub, uvlong da, uvlong db)
{
	uvlong du, dd, m;
	int t;

	du = ua < ub ? ub-ua : ua-ub;
	if(du >= 1ULL<<32)
		return 1;
	t = nbits(da > db ? da : db) - 32;
	if(t > 0){
		da >>= t;
		db >>= t;
	}
	dd = da < db ? db-da : da-db;
	m = da < db ? da : db;
	return du*dd > m*Frac;
}

/* samples at pixels [a, a+l) of a chunk, l a power of 2, from u, v at a and a+l */
static void
piece(Tex *t, u32int *frag, uchar *ok, uvlong *nu, uvlong *nv, uvlong *dd, int a, int l, vlong ua, vlong va, vlong ub, vlong vb)
{
	vlong um, vm, du, dv;
	int i, m, sh;

	if(l > 1 && (bent(ua, ub, dd[a], dd[a+l]) || bent(va, vb, dd[a], dd[a+l]))){
		m = a + l/2;
		persp2(nu[m], nv[m], dd[m], &um, &vm);
		piece(t, frag, ok, nu, nv, dd, a, l/2, ua, va, um, vm);
		piece(t, frag, ok, nu, nv, dd, m, l/2, um, vm, ub, vb);
		return;
	}
	for(sh=0; 1<<sh < l; sh++)
		;
	du = ub - ua;
	dv = vb - va;
	for(i=0; i<l; i++)
		if(ok[a+i])
			frag[a+i] = sample(t, ua + (du*i >> sh), va + (dv*i >> sh), nil);
}

/* the samples of a chunk of n pixels, in pieces */
static void
pieces(Tex *t, u32int *frag, uchar *ok, uvlong *nu, uvlong *nv, uvlong *dd, int n)
{
	vlong ua, va, ub, vb;
	int a, l;

	persp2(nu[0], nv[0], dd[0], &ua, &va);
	for(a=0; a<n-1; a+=l){
		for(l=16; a+l > n-1; l >>= 1)
			;
		persp2(nu[a+l], nv[a+l], dd[a+l], &ub, &vb);
		piece(t, frag, ok, nu, nv, dd, a, l, ua, va, ub, vb);
		ua = ub;
		va = vb;
	}
	if(ok[n-1])
		frag[n-1] = sample(t, ua, va, nil);
}

static void
lin(Lin *l, Ratio *r)
{
	l->q = r->v.q;
	l->r = r->v.r;
	l->qx = r->qx;
	l->kx = r->kx;
	l->den = r->den;
}

static void
lstep(Lin *l)
{
	uvlong b;

	b = l->r < l->kx;
	l->r = l->r - l->kx + (l->den & -b);
	l->q += l->qx + 1 - b;
}

static void
run(Run *a, Ratio *r)
{
	a->big = r->den >= 1ULL<<32;
	lin(&a->l, r);
	a->q = r->v.q;
	a->r = r->v.r;
	a->qx = r->qx;
	a->kx = r->kx;
	a->den = r->den;
}

static void
rstep(Run *a)
{
	u32int b;

	b = a->r < a->kx;
	a->r = a->r - a->kx + (a->den & -b);
	a->q += a->qx + 1 - b;
}

/* the values at the next n pixels, into o */
static void
runs(Run *a, u32int *o, int n)
{
	u32int q, r, qx, kx, den, b;
	int i;

	if(a->big){
		for(i=0; i<n; i++){
			o[i] = a->l.q;
			lstep(&a->l);
		}
		return;
	}
	q = a->q;
	r = a->r;
	qx = a->qx;
	kx = a->kx;
	den = a->den;
	for(i=0; i<n; i++){
		o[i] = q;
		b = r < kx;
		r = r - kx + (den & -b);
		q += qx + 1 - b;
	}
	a->q = q;
	a->r = r;
}

/* the samples of one source at pixels [x, x+n) of row y, where ok, into frag */
static void
samples(Tri *t, Tex *tx, Step *st, u32int *frag, vlong y, vlong x, int n)
{
	uvlong *nu, *nv, *dd;
	u32int *us, *vs;
	uchar *ok;
	vlong u, v;
	int i, k, a, e;

	ok = t->buf->ok;
	if(tx->one){
		for(i=0; i<n; i++)
			frag[i] = tx->s;
		return;
	}
	if(!t->persp){
		/* u, v lie between the vertices' 16.16 ints */
		us = t->buf->ch[0];
		vs = t->buf->ch[1];
		runs(&st->u, us, n);
		runs(&st->v, vs, n);
		for(i=0; i<n; i++){
			frag[i] = 0;
			if(ok[i])
				frag[i] = sample(tx, (int)us[i], (int)vs[i], nil);
		}
		return;
	}
	if(!memtriexact && n >= Short){
		nu = t->buf->nu;
		nv = t->buf->nv;
		dd = t->buf->dd;
		for(i=0; i<n; i++){
			frag[i] = 0;
			nu[i] = st->pu.q;
			nv[i] = st->pv.q;
			dd[i] = st->d.q;
			lstep(&st->pu);
			lstep(&st->pv);
			lstep(&st->d);
		}
		if(tx->mip == nil){
			pieces(tx, frag, ok, nu, nv, dd, n);
			return;
		}
		/* runs of one level, found every Miprun pixels */
		x -= t->x0;
		y -= t->y0;
		k = levelat(tx, x+Miprun/2, y);
		for(a=0; a<n; a=e){
			setlevel(tx, k);
			for(e=a+Miprun; e<n; e+=Miprun)
				if((k = levelat(tx, x+e+Miprun/2, y)) != tx->level)
					break;
			if(e > n)
				e = n;
			pieces(tx, frag+a, ok+a, nu+a, nv+a, dd+a, e-a);
		}
		return;
	}
	if(tx->mip != nil)
		setlevel(tx, levelat(tx, x-t->x0+n/2, y-t->y0));
	for(i=0; i<n; i++){
		frag[i] = 0;
		if(ok[i]){
			if(tx->mip != nil && memtriexact)
				setlevel(tx, levelat(tx, x+i-t->x0, y-t->y0));
			persp2(st->pu.q, st->pv.q, st->d.q, &u, &v);
			if(memtriexact && !(tx->how&Gsmooth)){
				if(((u+Edge) & (Frac-1)) < 2*Edge)
					u = exactu(t, tx, x+i, y, u, 0);
				if(((v+Edge) & (Frac-1)) < 2*Edge)
					v = exactu(t, tx, x+i, y, v, 1);
			}
			frag[i] = sample(tx, u, v, nil);
		}
		lstep(&st->pu);
		lstep(&st->pv);
		lstep(&st->d);
	}
}

/*
 * The sources' samples as one colour. Pyuv: each of red, green and
 * blue is a row of the matrix, a0·Y + a1·Cb + a2·Cr + a3, rounded to
 * nearest and clamped; the samples are 8.16.
 */
static u32int
combine(Tri *t, u32int s0, u32int s1, u32int s2)
{
	u32int c;
	vlong a, *m;
	int k, sh;

	switch(t->prog){
	case Pmul:
		return mulrgba(s0, s1);
	case Pyuv:
		c = 0xFF;
		for(k=0; k<3; k++){
			m = t->m[k];
			sh = t->msh[k];
			a = m[0]*s0;
			a += m[1]*s1;
			a += m[2]*s2;
			a += m[3]<<16;
			if(sh > 0)
				a = (a + (1LL<<(sh-1))) >> sh;
			else if(a > 0)
				a = a > 255 || sh < -8 ? 255 : a << -sh;
			c |= (u32int)clamp(a, 0, 256) << (24-8*k);
		}
		return c;
	}
	return s0;
}

/*
 * A row of Pyuv's args, float32s, as integers times 2^k, k as large as
 * keeps every sum in 63 bits: samples are below 2^24, so terms below
 * 2^60. Then an arg is exact unless it is 2^12 times smaller than the
 * largest. *shp is the shift that takes a sum back to 0..255.
 */
static void
matrixrow(u32int *arg, vlong *m, int *shp)
{
	int e[4], i, max, k;
	vlong f;

	max = 1;
	for(i=0; i<4; i++){
		e[i] = arg[i]>>23 & 0xFF;
		if(e[i] > max)
			max = e[i];
	}
	/* |arg| < 2^(max-126), so |arg|·2^k < 2^36 */
	k = 36 - (max-126);
	if(k > 46)
		k = 46;	/* all are tiny */
	for(i=0; i<4; i++){
		f = arg[i] & 0x7FFFFF;
		if(e[i] != 0)
			f |= 0x800000;
		else
			e[i] = 1;
		/* f·2^(e-150) times 2^k */
		e[i] += k - 150;
		if(e[i] >= 0)
			f <<= e[i];
		else if(e[i] >= -25)
			f = (f + (1LL<<(-e[i]-1))) >> -e[i];
		else
			f = 0;
		m[i] = arg[i]>>31 ? -f : f;
	}
	*shp = k + 16;
}

/* u or v of n pixels in 16.16, held to what a program can read */
static void
progcoord(vlong *d, u32int *a, int n)
{
	int i;

	_progfix(d, a, 16, n);
	for(i=0; i<n; i++)
		d[i] = clamp(d[i], -(vlong)Progreach<<16, ((vlong)Progreach<<16)+1);
}

/* the level for pixel l of n, half of them in each of two rows of blocks (§10.3) */
static int
blocklevel(Tex *tx, vlong *u, vlong *v, int l, int n)
{
	double a, b, m, m1, lim;
	int j, k;

	j = l ^ 1;
	a = u[j] - u[l];
	b = v[j] - v[l];
	m = a*a + b*b;
	j = l < n/2 ? l+n/2 : l-n/2;
	a = u[j] - u[l];
	b = v[j] - v[l];
	m1 = a*a + b*b;
	if(m1 > m)
		m = m1;
	lim = 2.0*Frac*Frac;
	for(k=0; k<tx->mip->n && m>lim; k++)
		lim *= 4;
	return k;
}

/* the level a z of txl gives, of n and the full size: k while z ≤ k+½ (§10.4) */
static int
zlevel(u32int z, int n)
{
	int k;

	if(NOTNUM(z))
		return 0;
	for(k=0; k<n && _flless(_flflt(2*k+1, -1), z); k++)
		;
	return k;
}

/*
 * The texels that pixel l reads at (u, v) of an image of floats, to the
 * num's x; how far it is between them goes to fx, fy.
 */
static void
numtexels(Tri *t, Tex *tx, vlong u, vlong v, int l, vlong *fx, vlong *fy)
{
	Numbuf *b;
	uchar *a;
	vlong x, y;
	int i, k, n;

	b = t->num;
	if(tx->mip != nil){
		u = inlevel(tx, u + tx->mu, Dx(tx->mip->r), tx->sw);
		v = inlevel(tx, v + tx->mv, Dy(tx->mip->r), tx->sh);
	}
	n = 1;
	if(tx->how&Gsmooth){
		u -= Frac/2;
		v -= Frac/2;
		fx[l] = u & (Frac-1);
		fy[l] = v & (Frac-1);
		n = 4;
	}
	for(i=0; i<n; i++){
		/* one that weighs nothing may be infinite */
		x = (u>>16) + (i&1 && fx[l] != 0);
		y = (v>>16) + (i&2 && fy[l] != 0);
		a = numaddr(tx, x, y);
		if(a != nil)
			_getnum(b->x[i], l, a, tx->src->depth);
		else
			for(k=0; k<4; k++)
				b->x[i][k][l] = 0;
	}
}

/* what tex and txl read of source i (Progtex) */
void
_progtex(void *a, int i, u32int *u, u32int *v, u32int *z, u32int (*d)[W], int n)
{
	Tri *t;
	Tex *tx;
	vlong *fu, *fv, *fx, *fy;
	u32int s[4];
	int k, l, num;

	t = a;
	tx = &t->tex[i];
	num = tx->sfmt == Fnum16 || tx->sfmt == Fnum32;
	fx = t->buf->val[0];
	fy = t->buf->val[1];
	fu = t->buf->fu;
	fv = t->buf->fv;
	progcoord(fu, u, n);
	progcoord(fv, v, n);
	for(l=0; l<n; l++){
		/* pixels not drawn can matter to their neighbours */
		if(!t->run[l] && !t->block){
			d[0][l] = d[1][l] = d[2][l] = d[3][l] = 0;
			fx[l] = fy[l] = 0;
			continue;
		}
		if(tx->mip != nil){
			k = z != nil ? zlevel(z[l], tx->mip->n) : blocklevel(tx, fu, fv, l, n);
			if(k != tx->level)
				setlevel(tx, k);
		}
		if(num){
			numtexels(t, tx, fu[l], fv[l], l, fx, fy);
			continue;
		}
		if(tx->sfmt == Fdepth){
			d[0][l] = texel(tx, fu[l]>>16, fv[l]>>16);
			d[1][l] = d[2][l] = 0;
			d[3][l] = 255<<16;
			continue;
		}
		sample(tx, fu[l], fv[l], s);
		d[0][l] = s[0];
		d[1][l] = s[1];
		d[2][l] = s[2];
		d[3][l] = s[3];
	}
	if(num){
		if(tx->how&Gsmooth)
			_lerpnum(t->num, d, fx, fy, n);
		else
			for(k=0; k<4; k++)
				memmove(d[k], t->num->x[0][k], n*sizeof(u32int));
		return;
	}
	for(k=0; k<4; k++)
		if(k == 0 && tx->sfmt == Fdepth)
			_progdepth(d[0], d[0], depthbits(tx->src), n);
		else
			_progunit(d[k], d[k], n);
}

/* the weights of v1 and v2 at the next n pixels of l */
static void
weights(Tri *t, Lin *l, u32int *s, u32int *w, int n)
{
	vlong (*a)[W];
	u32int *d;
	int i, k;

	a = t->buf->val;
	d = t->buf->tmp;

	for(k=0; k<3; k++)
		for(i=0; i<n; i++){
			if(k == 2 && !t->persp){
				a[k][i] = 1LL<<t->wsh;
				continue;
			}
			a[k][i] = l[k].q;
			lstep(&l[k]);
		}
	_progfloat(s, a[0], n);
	_progfloat(w, a[1], n);
	_progfloat(d, a[2], n);
	_progdiv(s, s, d, n);
	_progdiv(w, w, d, n);
}

/*
 * The client's pixel part at the n pixels from x on, where ok; what kil
 * drops is not ok any more. In blocks, the other row's pixels run
 * after this one's, and x must be even but at the start of a span.
 */
static void
progpixels(Tri *t, vlong x, uchar *ok, u32int *frag, int n)
{
	Regs *r;
	Lin *l;
	u32int *s, *w, *full, *e;
	vlong *f;
	int a, b, i, j, k, m, any;

	r = t->regs;
	l = t->buf->pix[0];
	s = t->buf->ws;
	w = t->buf->wt;
	full = t->buf->full;
	f = t->buf->val[0];
	a = t->block ? -(x&1) : 0;
	b = t->block ? n + (n-a&1) : n;
	for(i=0; i<W; i++)
		full[i] = 0x437F0000;	/* 255 */
	for(; a<b; a+=m){
		m = b-a;
		if(m > (t->block ? W/2 : W))
			m = t->block ? W/2 : W;
		any = 0;
		for(i=0; i<m; i++){
			t->run[i] = a+i >= 0 && a+i < n && ok[a+i];
			any |= t->run[i];
		}
		if(!any){
			for(i=0; i<m; i++)
				for(k=0; k<6; k++)
					lstep(&l[k]);
			continue;
		}
		weights(t, l, s, w, m);
		k = m;
		if(t->block){
			weights(t, l+3, s+m, w+m, m);
			memset(t->run+m, 0, m);
			k = 2*m;
		}
		for(i=0; i<t->npass; i++)
			for(j=0; j<4; j++){
				e = t->lerp + 3*(4*i+j);
				if(t->in[i] & 1<<j)
					_proglerp(r->in[i][j], e, s, w, k);
			}
		_progpixels(r, t->run, k);
		for(j=0; j<4; j++){
			if(t->dfmt == Fnum16){
				for(i=0; i<m; i++)
					if(t->run[i])
						t->num->c[j][a+i] = r->pass[0][j][i];
				continue;
			}
			_progop(Omul, s, r->pass[0][j], full, nil, m);
			_progfix(f, s, 0, m);
			for(i=0; i<m; i++)
				if(t->run[i])
					frag[a+i] = frag[a+i]<<8 | (u32int)clamp(f[i], 0, 256);
		}
		for(i=0; i<m; i++)
			if(a+i >= 0 && a+i < n)
				ok[a+i] = t->run[i];
	}
}

/* what progpixels steps along the row, from x on */
static void
setpix(Tri *t, vlong x, vlong y)
{
	static int which[3] = { Rs, Rt, Rd };
	Ratio r;
	int i, k;

	t->regs->odd = y&1;
	for(i=0; i<2; i++)
		for(k=0; k<3; k++){
			if(k == 2 && !t->persp)
				continue;
			r = t->r[which[k]];
			if(i == 1){
				if(y&1)
					unstep(&r.v, r.qy, r.ky, r.den);
				else
					step(&r.v, r.qy, r.ky, r.den);
			}
			if(t->block && x&1)
				unstep(&r.v, r.qx, r.kx, r.den);
			lin(&t->buf->pix[i][k], &r);
		}
}

/*
 * The stencil's test and the depth test of the n pixels at zp, whose
 * depths are zf. ok: those that need a colour, as a discarded one leaves
 * its stencil alone too. How many are ok.
 */
static int
stenciltest(Tri *t, u32int *zf, uchar *zp, int n)
{
	Stencil *s;
	u32int zv;
	int i, v, r, func, fail, zfail, pass, nok;
	uchar *ok;

	s = t->stencil;
	if(t->front){
		func = s->front.func;
		fail = s->front.fail;
		zfail = s->front.zfail;
		pass = s->front.pass;
	}else{
		func = s->back.func;
		fail = s->back.fail;
		zfail = s->back.zfail;
		pass = s->back.pass;
	}
	ok = t->buf->ok;
	nok = 0;
	for(i=0; i<n; i++){
		zf[i] &= ~0xFF;
		zv = getle(zp+4*i);
		v = zv & 0xFF;
		zv &= ~0xFF;
		t->buf->pass[i] = 0;
		if(!stands(func, s->ref & s->rmask, v & s->rmask))
			r = stencilop(s, fail, v);
		else if(!stands(t->mode & Zfuncmask, zf[i], zv))
			r = stencilop(s, zfail, v);
		else{
			r = stencilop(s, pass, v);
			t->buf->pass[i] = 1;
		}
		t->buf->stencil[i] = r;
		ok[i] = t->buf->pass[i] || r != v;
		nok += ok[i];
	}
	return nok;
}

/*
 * The pixels [x, xe) of row y, all covered, in chunks: the depth
 * test, the colours, the samples and the writes each in a loop of
 * their own, so each loop is short and its state stays in registers.
 */
static void
span(Tri *t, vlong y, vlong x, vlong xe)
{
	Run z, cr, cg, cb, ca;
	Tex *tx;
	Step *st;
	u32int *zf, *frag, *f1, *f2, (*ch)[Chunk];
	uchar *ok, *dp, *zp;
	u32int zv, zmask, zkeep, s, c, f, fc, fill;
	int i, n, op, zfunc, zwrite, zw, z16, gouraud, tex, frags, dfmt, npass;

	zf = t->buf->zf;
	frag = t->buf->frag[0];
	f1 = t->buf->frag[1];
	f2 = t->buf->frag[2];
	ch = t->buf->ch;
	ok = t->buf->ok;
	op = t->op;
	dfmt = t->dfmt;
	dp = nil;
	if(dfmt != Fgen)
		dp = byteaddr(t->dst, Pt(x, y));
	zp = nil;
	zmask = zkeep = 0;
	z16 = 0;
	if(t->zb != nil){
		zp = byteaddr(t->zb, Pt(x+t->zoff.x, y+t->zoff.y));
		z16 = t->zb->depth == 16;
		zmask = depthbits(t->zb) == 24 ? ~0xFF : ~0;
		zkeep = t->zb->chan == Z24S8 ? 0xFF : 0;
		run(&z, &t->r[Rz]);
	}
	zfunc = t->mode&Zfuncmask;
	zwrite = t->mode&Zwrite;
	gouraud = !t->flat;
	if(gouraud){
		run(&cr, &t->r[Rr]);
		if(!t->gray){
			run(&cg, &t->r[Rg]);
			run(&cb, &t->r[Rb]);
			run(&ca, &t->r[Ra]);
		}
	}
	tex = !t->one;
	for(i=0; i<t->ntex; i++){
		tx = &t->tex[i];
		st = &t->buf->st[i];
		if(tx->one)
			continue;
		if(t->persp){
			lin(&st->pu, &t->r[tx->ru]);
			lin(&st->pv, &t->r[tx->rv]);
			lin(&st->d, &t->r[Rd]);
		}else{
			run(&st->u, &t->r[tx->ru]);
			run(&st->v, &t->r[tx->rv]);
		}
	}
	c = t->c;
	s = t->s;
	/* the fragment without a texture: the colour is multiplied in later */
	fc = gouraud ? s : mulrgba(s, c);
	frags = tex || gouraud || t->regs != nil;
	if(t->regs != nil)
		setpix(t, x, y);
	zw = zp != nil && zwrite;

	/* a fill: the same fragment everywhere, no depth */
	if(zp == nil && !frags && dp != nil){
		f = fc;
		if(op == SoverD && f == 0)
			return;
		if(op == S || (op == SoverD && (f&0xFF) == 0xFF)){
			fill = tofmt(dfmt, f);
			for(; x<xe; x++, dp+=4)
				putle(dp, fill);
			return;
		}
	}

	for(; x<xe; x+=n){
		n = Chunk;
		if(t->block)
			n -= x&1;
		if(n > xe-x)
			n = xe-x;

		/* the depth test */
		npass = n;
		if(zp == nil)
			memset(ok, 1, n);
		else if(z16){
			runs(&z, zf, n);
			npass = 0;
			for(i=0; i<n; i++){
				zf[i] >>= 16;
				zv = zp[2*i] | zp[2*i+1]<<8;
				/* zfunc is a set of relations: 1 <, 2 =, 4 > */
				ok[i] = zfunc >> (zf[i] < zv ? 0 : zf[i] == zv ? 1 : 2) & 1;
				npass += ok[i];
			}
		}else if(t->stencil != nil){
			runs(&z, zf, n);
			npass = stenciltest(t, zf, zp, n);
		}else{
			runs(&z, zf, n);
			npass = 0;
			for(i=0; i<n; i++){
				zf[i] &= zmask;
				zv = getle(zp+4*i) & zmask;
				ok[i] = zfunc >> (zf[i] < zv ? 0 : zf[i] == zv ? 1 : 2) & 1;
				npass += ok[i];
			}
		}

		/* the fragments: the samples where the test passed, times the colour */
		if(tex){
			for(i=0; i<t->ntex; i++)
				samples(t, &t->tex[i], &t->buf->st[i], t->buf->frag[i], y, x, n);
			if(t->prog != 0)
				for(i=0; i<n; i++)
					if(ok[i])
						frag[i] = combine(t, frag[i], f1[i], f2[i]);
		}
		if(gouraud && t->gray){
			runs(&cr, ch[0], n);
			for(i=0; i<n; i++){
				f = ch[0][i] * 0x01010100 | (c & 0xFF);
				frag[i] = mulrgba(f, tex ? frag[i] : fc);
			}
		}else if(gouraud && !cr.big){
			/* den is the same, 2A, for all four */
			for(i=0; i<n; i++){
				f = cr.q<<24 | cg.q<<16 | cb.q<<8 | ca.q;
				frag[i] = mulrgba(f, tex ? frag[i] : fc);
				rstep(&cr);
				rstep(&cg);
				rstep(&cb);
				rstep(&ca);
			}
		}else if(gouraud){
			runs(&cr, ch[0], n);
			runs(&cg, ch[1], n);
			runs(&cb, ch[2], n);
			runs(&ca, ch[3], n);
			for(i=0; i<n; i++){
				f = ch[0][i]<<24 | ch[1][i]<<16 | ch[2][i]<<8 | ch[3][i];
				frag[i] = mulrgba(f, tex ? frag[i] : fc);
			}
		}else if(tex && c != 0xFFFFFFFF)
			for(i=0; i<n; i++)
				frag[i] = mulrgba(frag[i], c);
		if(t->regs != nil)
			progpixels(t, x, ok, frag, n);

		if(dfmt == Fnum16 && npass > 0)
			_blendnum(t->num, op, dp, n);

		/* the writes, colour and depth, in one loop: spans are often short */
		if(npass > 0)
		for(i=0; i<n; i++){
			if(!ok[i])
				continue;
			f = frags ? frag[i] : fc;
			/* discard (Q18): 0 under SoverD changes neither colour nor depth */
			if(f == 0 && op == SoverD && t->regs == nil)
				continue;
			if(t->stencil != nil){
				zv = getle(zp+4*i) & ~0xFF;
				putle(zp+4*i, zv | t->buf->stencil[i]);
				if(!t->buf->pass[i])
					continue;
			}
			if(dfmt == Fnum16)
				memmove(dp+8*i, t->num->h+4*i, 8);
			else if(dp != nil){
				if(op == SoverD){
					if((f&0xFF) != 0xFF)
						f = over(f, fromfmt(dfmt, getle(dp+4*i)));
				}else if(op != S)
					f = composite(op, f, fromfmt(dfmt, getle(dp+4*i)));
				putle(dp+4*i, tofmt(dfmt, f));
			}else{
				if(op != S)
					f = composite(op, f, getrgba(t->dst, Fgen, Pt(x+i, y)));
				putrgba(t->dst, Pt(x+i, y), f);
			}
			if(zw){
				if(z16){
					zp[2*i] = zf[i];
					zp[2*i+1] = zf[i]>>8;
				}else if(zkeep != 0)
					putle(zp+4*i, zf[i] | zp[4*i]);
				else
					putle(zp+4*i, zf[i]);
			}
		}
		if(dp != nil)
			dp += (dfmt == Fnum16 ? 8 : 4)*n;
		if(zp != nil)
			zp += (z16 ? 2 : 4)*n;
	}
}

/* top or left edge of a clockwise (y down) triangle */
static int
topleft(Vertex *a, Vertex *b)
{
	return b->xy.y < a->xy.y || (b->xy.y == a->xy.y && b->xy.x > a->xy.x);
}

/* the edge function of a→b at (px, py), 28.4; > 0 inside */
static vlong
edge(Vertex *a, Vertex *b, vlong px, vlong py)
{
	vlong e;

	/* in steps: 8c runs out of registers on the whole */
	e = ((vlong)b->xy.x - a->xy.x)*(py - a->xy.y);
	e -= ((vlong)b->xy.y - a->xy.y)*(px - a->xy.x);
	return e;
}

static vlong
min3(vlong a, vlong b, vlong c)
{
	if(b < a)
		a = b;
	return c < a ? c : a;
}

static vlong
max3(vlong a, vlong b, vlong c)
{
	if(b > a)
		a = b;
	return c > a ? c : a;
}

/*
 * r = g = b: with a the same at all three vertices, the colour is
 * stepped as one channel; a ratio of equal values is that value.
 */
static int
gray(u32int c)
{
	return (c>>24) == (c>>16 & 0xFF) && (c>>24) == (c>>8 & 0xFF);
}

/*
 * Whether the affine u, v of a triangle are within ¼ texel of the
 * perspective ones, as m2.md §5.5 allows. At λ inside, they differ
 * by Σλ·(u_i - c)·(q_i/Σλq - 1) for any c: at most Δu/2 · Δq/min q.
 * Small triangles, the most of a mesh, usually are.
 */
static uvlong
spread(vlong a, vlong b, vlong c)
{
	return max3(a, b, c) - min3(a, b, c);
}

static int
nearaffine(Vertex *v, Point *uv)
{
	uvlong lim;

	/* Δu·Δq ≤ min q·Frac/2, divided so that it cannot overflow; Δq > 0 */
	lim = (uvlong)min3(v[0].q, v[1].q, v[2].q) * (Frac/2) / spread(v[0].q, v[1].q, v[2].q);
	return spread(uv[0].x, uv[1].x, uv[2].x) <= lim
		&& spread(uv[0].y, uv[1].y, uv[2].y) <= lim;
}

/* uv interpolated as ratios ru and ru+1 */
static void
setuv(Tri *t, Point *uv, int ru)
{
	vlong f[3], q;
	int i, k;

	for(k=0; k<2; k++){
		for(i=0; i<3; i++){
			/* affine: u = Σe·u/A, exactly */
			q = t->persp ? t->t[i]->q : 1;
			f[i] = q * (k ? uv[i].y : uv[i].x);
		}
		setratio(t, ru+k, f, 0, t->area);
	}
}

/* what levelat needs, and the level itself if u, v change evenly */
static void
setmip(Tri *t, Tex *tx)
{
	double q, w[3];
	int i, k;

	memset(tx->gu, 0, sizeof tx->gu);
	memset(tx->gv, 0, sizeof tx->gv);
	memset(tx->gd, 0, sizeof tx->gd);
	for(i=0; i<3; i++){
		q = t->persp ? t->t[i]->q : 1;
		w[0] = q*t->e[i];
		w[1] = q*t->ex[i];
		w[2] = q*t->ey[i];
		for(k=0; k<3; k++){
			tx->gu[k] += w[k]*tx->uv[i].x;
			tx->gv[k] += w[k]*tx->uv[i].y;
			tx->gd[k] += w[k];
		}
	}
	if(!t->persp)
		tx->gd[1] = tx->gd[2] = 0;	/* what Σex is, but for rounding */
	setlevel(tx, levelat(tx, 0, 0));
}

/* what a pixel part needs: pass is what t[i] passes on, at n[i] times 4*npass */
static void
setpass(Tri *t, u32int *pass, int *n)
{
	u32int *v[3], *e;
	vlong f[3];
	uvlong q, m;
	int i, k;

	for(i=0; i<3; i++)
		v[i] = pass + (uintptr)n[i]*4*t->npass;
	e = t->lerp;
	for(i=0; i<4*t->npass; i++, e+=3){
		if((t->in[i/4] & 1<<i%4) == 0)
			continue;
		e[0] = v[0][i];
		e[1] = _flsub(v[1][i], v[0][i]);
		e[2] = _flsub(v[2][i], v[0][i]);
	}
	/*
	 * Within the triangle a weight is less than 2^32 with perspective,
	 * else 1. The rest of a block is a pixel outside at most, where it
	 * is as much larger as a pixel is wider than the triangle.
	 */
	t->wsh = 31;
	if(t->persp){
		m = 0;
		for(i=0; i<3; i++)
			m |= mag(t->ex[i]) | mag(t->ey[i]);
		t->wsh = 27 - nbits(m/t->area);
		if(t->wsh < 0)
			t->wsh = 0;
	}
	for(k=1; k<4; k++){
		if(k == 3 && !t->persp)
			break;
		for(i=0; i<3; i++){
			q = t->persp ? t->t[i]->q : 1;
			f[i] = k == i || k == 3 ? q<<t->wsh : 0;
		}
		setratio(t, k == 1 ? Rs : k == 2 ? Rt : Rd, f, 0, t->area);
	}
}

/*
 * One triangle, clipped to clipr (§5); uv2 is its second u, v, and pass
 * what it passes on to a pixel part, or nil.
 */
static void
tri1(Tri *t, Vertex *v, Point *uv2, u32int *pass, Rectangle clipr)
{
	Tex *tx;
	Vertex *a, *b;
	Bound *bd;
	Ratio *r;
	vlong o, x0, x1, y0, y1, y, lo, hi, k, f[3];
	uvlong m;
	int i, j, need, front, cull, n[3];

	o = edge(&v[0], &v[1], v[2].xy.x, v[2].xy.y);
	if(o == 0)
		return;
	front = (t->mode&Gcw) ? o > 0 : o < 0;
	cull = t->mode&Cullmask;
	if((cull == Noback && !front) || (cull == Nofront && front))
		return;

	t->front = front;

	/* pixels whose centres lie in the bounding box, clipped */
	x0 = -fdiv(-(min3(v[0].xy.x, v[1].xy.x, v[2].xy.x) - 8), 16);
	x1 = fdiv(max3(v[0].xy.x, v[1].xy.x, v[2].xy.x) - 8, 16) + 1;
	y0 = -fdiv(-(min3(v[0].xy.y, v[1].xy.y, v[2].xy.y) - 8), 16);
	y1 = fdiv(max3(v[0].xy.y, v[1].xy.y, v[2].xy.y) - 8, 16) + 1;
	if(x0 < clipr.min.x) x0 = clipr.min.x;
	if(y0 < clipr.min.y) y0 = clipr.min.y;
	if(x1 > clipr.max.x) x1 = clipr.max.x;
	if(y1 > clipr.max.y) y1 = clipr.max.y;
	if(x0 >= x1 || y0 >= y1)
		return;

	n[0] = 0;
	n[1] = o > 0 ? 1 : 2;
	n[2] = o > 0 ? 2 : 1;
	for(i=0; i<3; i++)
		t->t[i] = &v[n[i]];
	t->area = o > 0 ? o : -o;
	t->x0 = x0;
	t->y0 = y0;
	t->x = x0;
	for(i=0; i<3; i++){
		a = t->t[(i+1)%3];
		b = t->t[(i+2)%3];
		t->e[i] = edge(a, b, 16*x0+8, 16*y0+8);
		t->ex[i] = -16*((vlong)b->xy.y - a->xy.y);
		t->ey[i] = 16*((vlong)b->xy.x - a->xy.x);
	}
	m = 0;
	for(i=0; i<3; i++)
		m |= mag(t->e[i]) | mag(t->ex[i]) | mag(t->ey[i]);
	t->ebits = nbits(m);
	for(i=0; i<3; i++)
		setbound(t, i, topleft(t->t[(i+1)%3], t->t[(i+2)%3]));

	t->nact = 0;
	if(t->zb != nil)
		setround(t, Rz, t->t[0]->z, t->t[1]->z, t->t[2]->z);
	t->flat = t->regs != nil || v[0].c == v[1].c && v[1].c == v[2].c;
	t->c = v[0].c;
	t->gray = !t->flat && gray(v[0].c) && gray(v[1].c) && gray(v[2].c)
		&& (v[0].c & 0xFF) == (v[1].c & 0xFF) && (v[1].c & 0xFF) == (v[2].c & 0xFF);
	if(t->gray)
		setround(t, Rr, t->t[0]->c>>24, t->t[1]->c>>24, t->t[2]->c>>24);
	else if(!t->flat)
		for(i=0; i<4; i++)
			setround(t, Rr+i, t->t[0]->c>>(24-8*i) & 0xFF,
				t->t[1]->c>>(24-8*i) & 0xFF, t->t[2]->c>>(24-8*i) & 0xFF);
	t->persp = !(v[0].q == v[1].q && v[1].q == v[2].q);
	t->one = 1;
	need = 0;
	for(tx=t->tex; tx<t->tex+t->ntex; tx++){
		for(i=0; i<3; i++)
			tx->uv[i] = tx->ru == Ru2 ? uv2[n[i]] : v[n[i]].uv;
		tx->one = eqpt(tx->uv[0], tx->uv[1]) && eqpt(tx->uv[1], tx->uv[2]);
		if(tx->mip != nil)
			setlevel(tx, 0);
		if(tx->one)
			tx->s = sample(tx, tx->uv[0].x, tx->uv[0].y, nil);
		else{
			t->one = 0;
			if(t->persp && !nearaffine(v, tx->uv))
				need = 1;
		}
	}
	if(!memtriexact && !need && t->regs == nil)
		t->persp = 0;
	if(t->regs != nil)
		setpass(t, pass, n);
	else if(t->one)
		t->s = combine(t, t->tex[0].s, t->tex[1].s, t->tex[2].s);
	else{
		/* Pyuv's sources share one u, v */
		for(j=0; j<t->ntex; j++){
			tx = &t->tex[j];
			if(!tx->one && (j == 0 || tx->ru != t->tex[0].ru))
				setuv(t, tx->uv, tx->ru);
			if(!tx->one && tx->mip != nil)
				setmip(t, tx);
		}
		if(t->persp){
			for(i=0; i<3; i++)
				f[i] = (vlong)t->t[i]->q << 31;
			setratio(t, Rd, f, 0, t->area);
		}
	}

	for(y=y0; y<y1; y++){
		lo = x0;
		hi = x1;
		for(i=0; i<3; i++){
			bd = &t->b[i];
			k = bd->k.q;
			switch(bd->kind){
			case Bstart:
				if(k >= x1-x0)
					lo = x1;
				else if(k > 0 && x0+k > lo)
					lo = x0+k;
				break;
			case Bend:
				if(k < 0)
					hi = x0;
				else if(k < hi-x0-1)
					hi = x0+k+1;
				break;
			case Bflat:
				if(bd->e < 0)
					hi = x0;
				break;
			}
		}
		if(lo < hi){
			moveto(t, lo);
			span(t, y, lo, hi);
		}
		for(i=0; i<3; i++){
			bd = &t->b[i];
			if(bd->kind == Bflat)
				bd->e += bd->ey;
			else
				step(&bd->k, bd->qy, bd->ky, bd->den);
		}
		for(i=0; i<t->nact; i++){
			r = &t->r[t->act[i]];
			step(&r->v, r->qy, r->ky, r->den);
		}
	}
}

/*
 * The area being drawn (§4.2): the pixels whose centres lie in the
 * bounding box of all n vertices, clipped to dst->r and dst->clipr.
 */
int
memtriarea(Memimage *dst, Vertex *v, int n, Rectangle *rp)
{
	vlong x0, y0, x1, y1;
	Rectangle r;
	int i;

	if(n <= 0)
		return 0;
	x0 = x1 = v[0].xy.x;
	y0 = y1 = v[0].xy.y;
	for(i=1; i<n; i++){
		if(v[i].xy.x < x0) x0 = v[i].xy.x;
		if(v[i].xy.x > x1) x1 = v[i].xy.x;
		if(v[i].xy.y < y0) y0 = v[i].xy.y;
		if(v[i].xy.y > y1) y1 = v[i].xy.y;
	}
	r = Rect(-fdiv(-(x0-8), 16), -fdiv(-(y0-8), 16), fdiv(x1-8, 16)+1, fdiv(y1-8, 16)+1);
	if(Dx(r) <= 0 || Dy(r) <= 0)
		return 0;
	if(!rectclip(&r, dst->r) || !rectclip(&r, dst->clipr))
		return 0;
	*rp = r;
	return 1;
}

/* par->r, what of dst par's triangles can touch; 0 if nothing */
int
memtrisarea(Memtriparam *par)
{
	if(par->verts == nil)
		return memtriarea(par->dst, par->v, par->n, &par->r);
	par->r = par->dst->r;
	return rectclip(&par->r, par->dst->clipr);
}

/*
 * Whether a triangle of par may read par's source i, 0 or 1, past an
 * edge where 0 lies (§5.3): for the back ends whose texture unit has
 * not that 0, as with no alpha in the texels it answers alpha 1.
 * u over a triangle is within its vertices'; where it goes along one
 * axis of dst only, as in a scaled rectangle, it is taken at the
 * pixels' centres, which a smooth rectangle needs not to be past.
 * A smaller level's texels are wider, and a smooth one is past sooner.
 */
int
_memtripast(Memtriparam *par, int i)
{
	double u[3], x[3], y[3], lo, hi, a, b, d, dx, dy, t;
	Memimage *s;
	Memmips *mip;
	Vertex *v;
	Point uv;
	ulong how;
	int k, n, axis, exact;

	s = i == 0 ? par->src : par->more[i-1].i;
	how = i == 0 ? par->mode : par->more[i-1].how;
	mip = i == 0 ? par->mip : par->more[i-1].mip;
	if(s->flags & Frepl)
		return 0;
	for(axis=0; axis<2; axis++){
		if(how & (axis == 0 ? Gclampu : Gclampv))
			continue;
		uv = i == 0 ? par->sp : par->more[i-1].sp;
		lo = axis == 0 ? s->r.min.x - uv.x : s->r.min.y - uv.y;
		hi = axis == 0 ? s->r.max.x - uv.x : s->r.max.y - uv.y;
		if((how & Gsmooth) && mip != nil)
			return 1;
		if(how & Gsmooth){
			lo += 0.5 - 1/1024.0;
			hi -= 0.5 - 1/1024.0;
		}
		for(n=0; n+3<=par->n; n+=3){
			v = par->v+n;
			for(k=0; k<3; k++){
				uv = i == 0 ? v[k].uv : par->uv2[n+k];
				u[k] = (axis == 0 ? uv.x : uv.y)/65536.0;
				x[k] = v[k].xy.x/16.0;
				y[k] = v[k].xy.y/16.0;
			}
			d = (x[1]-x[0])*(y[2]-y[0]) - (x[2]-x[0])*(y[1]-y[0]);
			if(d == 0)
				continue;
			dx = ((u[1]-u[0])*(y[2]-y[0]) - (u[2]-u[0])*(y[1]-y[0]))/d;
			dy = ((u[2]-u[0])*(x[1]-x[0]) - (u[1]-u[0])*(x[2]-x[0]))/d;
			exact = v[0].q == v[1].q && v[0].q == v[2].q && (dx == 0 || dy == 0);
			a = b = u[0];
			if(exact && (dx != 0 || dy != 0)){
				if(dx == 0){
					memmove(x, y, sizeof x);
					dx = dy;
				}
				a = b = x[0];
				for(k=1; k<3; k++){
					if(x[k] < a) a = x[k];
					if(x[k] > b) b = x[k];
				}
				/* the first and the last centre */
				a = -fdiv(-(vlong)(a*16-8), 16) + 0.5;
				b = fdiv((vlong)(b*16-8), 16) + 0.5;
				if(a > b)
					continue;
				a = u[0] + (a - x[0])*dx;
				b = u[0] + (b - x[0])*dx;
			}
			if(!exact)
				for(k=1; k<3; k++){
					if(u[k] < a) a = u[k];
					if(u[k] > b) b = u[k];
				}
			if(a > b){
				t = a;
				a = b;
				b = t;
			}
			if(a < lo || b > hi || exact && b == hi && !(how & Gsmooth))
				return 1;
		}
	}
	return 0;
}

static void
syncsources(Memtriparam *par)
{
	int i;

	if(par->src != nil)
		memsync(par->src, par->src->r, Mread);
	if(par->mip != nil)
		memsync(par->mip->i, par->mip->i->r, Mread);
	for(i=0; i<par->nmore; i++){
		memsync(par->more[i].i, par->more[i].i->r, Mread);
		if(par->more[i].mip != nil)
			memsync(par->more[i].mip->i, par->more[i].mip->i->r, Mread);
	}
}

/* bring the CPU's copies up to date before _memtridraw (memsync) */
void
memtrisync(Memtriparam *par, Rectangle clipr, Point zoff)
{
	memsync(par->dst, clipr, Mwrite);
	if(par->zbuf != nil)
		memsync(par->zbuf, rectaddpt(clipr, zoff), Mwrite);
	syncsources(par);
}

/* how to read texels of s from sp on, as far as far */
static void
settex(Tex *t, Memimage *s, Memmips *mip, Point sp, ulong how, int fmt, int far)
{
	Rectangle reach, k;
	vlong x, y;

	t->src = s;
	t->sp = sp;
	t->how = how & (Gsmooth|Gclampu|Gclampv);
	t->sfmt = fmt;
	t->mip = mip;
	if(mip != nil){
		x = (vlong)sp.x - s->r.min.x;
		y = (vlong)sp.y - s->r.min.y;
		/* any sp repeats, but a clamped axis needs the true place */
		if((s->flags & Frepl) && (how & Gclampu) == 0)
			x = wrap(x, Dx(s->r));
		if((s->flags & Frepl) && (how & Gclampv) == 0)
			y = wrap(y, Dy(s->r));
		/* u, v reach 2^15 texels, so farther is all the same */
		t->mu = clamp(x, -(1<<17), (1<<17) + Dx(s->r)) << 16;
		t->mv = clamp(y, -(1<<17), (1<<17) + Dy(s->r)) << 16;
		t->sfmt = pixfmt(mip->i);
		t->sfast = t->sall = 1;
		t->sstride = mip->i->width*sizeof(u32int);
		setlevel(t, 0);
		return;
	}
	/* every texel u, v can reach from sp */
	reach = Rect(sp.x-far-1, sp.y-far-1, sp.x+far+1, sp.y+far+1);
	t->sall = rectinrect(reach, s->clipr);
	if(fmt == Fnum16 || fmt == Fnum32){	/* numaddr's */
		t->sbase = byteaddr(s, s->r.min);
		t->sstride = s->width*sizeof(u32int);
		t->sw = Dx(s->r);
		t->sh = Dy(s->r);
		t->sx = sp.x - s->r.min.x;
		t->sy = sp.y - s->r.min.y;
		t->smask = (s->flags&Frepl) && pow2(t->sw) && pow2(t->sh);
		t->swrap = (s->flags&Frepl) && !t->smask;
		return;
	}
	t->smask = t->sall && (s->flags&Frepl) && t->sfmt != Fgen && t->sfmt != Fdepth && pow2(Dx(s->r)) && pow2(Dy(s->r));
	t->sfast = t->sfmt != Fgen && t->sfmt != Fdepth && (t->smask || !(s->flags&Frepl));
	/* an edge that goes on is src->r's: k below must be all of it */
	if((t->how&(Gclampu|Gclampv)) && !rectinrect(s->r, s->clipr))
		t->sfast = 0;
	if(t->sfast){
		k = s->r;
		if(!t->smask && !rectclip(&k, s->clipr))
			k = Rect(s->r.min.x, s->r.min.y, s->r.min.x, s->r.min.y);
		t->sbase = byteaddr(s, k.min);
		t->sstride = s->width*sizeof(u32int);
		t->sw = Dx(k);
		t->sh = Dy(k);
		t->sx = sp.x - k.min.x;
		t->sy = sp.y - k.min.y;
	}
}

/*
 * The sources: a client's program reads all as they are; with a
 * built-in one some are more than an image.
 */
static void
setsources(Tri *t, Memtriparam *par)
{
	Memtrisrc *s;
	Memimage *y;
	Tex *tx;
	int i, far;

	far = par->code != nil ? Progreach : Reach;
	if(par->src != nil)
		settex(&t->tex[0], par->src, par->mip, par->sp, par->mode,
			t->prog == Pyuv ? Fplane : pixfmt(par->src), far);
	t->tex[0].ru = Ru;
	t->tex[0].rv = Rv;
	for(i=0; i<par->nmore; i++){
		s = &par->more[i];
		settex(&t->tex[1+i], s->i, s->mip, s->sp, s->how, t->prog == Pyuv ? Fplane : pixfmt(s->i), far);
	}
	if(par->code != nil){
		t->ntex = 0;
		t->block = par->code->block;
		for(i=0; i<1+par->nmore; i++)
			t->block |= t->tex[i].mip != nil;
		return;
	}
	t->ntex = 1+par->nmore;
	switch(t->prog){
	case Pmul:
		t->tex[1].ru = Ru2;
		t->tex[1].rv = Rv2;
		break;
	case Pyuv:
		y = par->src;
		for(i=1; i<3; i++){
			tx = &t->tex[i];
			tx->ru = Ru;
			tx->rv = Rv;
			tx->halfu = Dx(tx->src->r) != Dx(y->r);
			tx->halfv = Dy(tx->src->r) != Dy(y->r);
			tx->ou = ((vlong)tx->src->r.min.x - tx->sp.x) << 16;
			tx->ov = ((vlong)tx->src->r.min.y - tx->sp.y) << 16;
		}
		for(i=0; i<3; i++)
			matrixrow(par->arg + 4*i, t->m[i], &t->msh[i]);
		break;
	}
}

static void
freetri(Tri *t)
{
	if(t == nil)
		return;
	free(t->tex);
	free(t->buf);
	free(t->regs);
	free(t->lerp);
	free(t->num);
	free(t);
}

static Tri*
alloctri(Memtriparam *par)
{
	Tri *t;
	int i, n, num;

	t = mallocz(sizeof *t, 1);
	if(t == nil)
		return nil;
	t->buf = malloc(sizeof *t->buf);
	n = 1+par->nmore;
	t->tex = mallocz((n < Ntex ? Ntex : n)*sizeof(Tex), 1);
	num = par->dst->chan == ABGR64 || par->src != nil && isfloatchan(par->src->chan);
	for(i=0; i<par->nmore; i++)
		num |= isfloatchan(par->more[i].i->chan);
	if(num)
		t->num = malloc(sizeof *t->num);
	if(t->buf == nil || t->tex == nil || num && t->num == nil){
		freetri(t);
		return nil;
	}
	return t;
}

/* par's sources for the vertex part of its program, or nil */
void*
_progsources(Memtriparam *par)
{
	Tri *t;

	t = alloctri(par);
	if(t == nil)
		return nil;
	memtrimips(par);
	syncsources(par);
	setsources(t, par);
	memset(t->run, 1, sizeof t->run);
	return t;
}

void
_progsourcesfree(void *t)
{
	freetri(t);
}

/*
 * Draw par's triangles into par->dst, clipped to clipr; the depth
 * of dst pixel p is at p+zoff in par->zbuf. memltriangles calls
 * this, through memtridraw, with the screen or a layer's backing
 * store as dst.
 */
void
_memtridraw(Memtriparam *par, Rectangle clipr, Point zoff)
{
	Tri *t;
	ulong fcr;
	int i;

	if(par->src != nil && par->src->flags&Fbuf && par->code == nil
	|| par->dst->flags&Fbuf && (par->dst->chan != ABGR64 || par->code == nil))
		return;
	if(par->zbuf != nil && !(par->zbuf->flags&Fbuf))
		return;
	t = alloctri(par);
	if(t == nil)
		return;
	if(par->code != nil){
		t->regs = _progregs(par->code, 1, par->arg);
		t->in = par->code->in;
		t->npass = par->code->npass;
		t->lerp = malloc((3*4*t->npass+1)*sizeof(u32int));
		if(t->regs == nil || t->lerp == nil){
			freetri(t);
			return;
		}
		t->regs->tex = _progtex;
		t->regs->aux = t;
	}
	t->dst = par->dst;
	t->zb = par->zbuf;
	t->zoff = zoff;
	t->mode = par->mode;
	if(par->mode & Gstencil)
		t->stencil = par->stencil;
	t->op = par->op;
	t->dfmt = pixfmt(t->dst);
	t->prog = par->prog;
	setsources(t, par);
	fcr = 0;
	if(t->regs != nil)
		fcr = _progenter();
	for(i=0; i+3<=par->n; i+=3)
		tri1(t, &par->v[i], par->uv2 != nil ? &par->uv2[i] : nil,
			t->regs != nil ? par->pass+(uintptr)i*4*t->npass : nil, clipr);
	if(t->regs != nil)
		_progleave(fcr);
	freetri(t);
}

/* par's triangles into par->dst, an image, not a layer (memltris) */
void
memtris(Memtriparam *par)
{
	Point zoff;

	if(memtrisarea(par) == 0)
		return;
	if(hwtriangles(par))
		return;
	zoff = ZP;
	if(par->zbuf != nil)
		zoff = subpt(par->zbuf->r.min, par->dst->r.min);
	memtridraw(par, par->r, zoff);
}

/*
 * Triangles ('T') into dst, an image, not a layer (memltriangles).
 * The depth of dst pixel p is at p - dst->r.min + zbuf->r.min (§2.2).
 */
void
memtriangles(Memimage *dst, Memimage *zbuf, Memimage *src, Point sp, Vertex *v, int n, ulong mode, int op)
{
	Memtriparam par;

	memset(&par, 0, sizeof par);
	par.dst = dst;
	par.zbuf = zbuf;
	par.src = src;
	par.sp = sp;
	par.v = v;
	par.n = n;
	par.mode = mode;
	par.op = op;
	memtris(&par);
}
