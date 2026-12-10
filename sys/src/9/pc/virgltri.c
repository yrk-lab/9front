/*
 * Triangles ('T') through virgl: each call uploads the area of dst,
 * of the depth buffer and src, draws, and reads dst and depth back.
 * Only src the GPU's sampler can read (§5.3) goes this way; the rest
 * stays with memdraw.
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
#include "virgl.h"

enum {
	Ntex = 16,
	Vfloats = 12,	/* pos 4, c 4, uv 2, base 2 */
	Maxv = 4096,	/* vertices a draw */
	Maxcmd = 64*1024,	/* dwords */
	Vmax = 8192,	/* viewport, a power of two */
	Maxpoly = 9,
	Maxgv = 4*Maxpoly,
};

typedef struct Tex Tex;
typedef struct Map Map;
typedef struct Pt2 Pt2;

struct Tex
{
	int	res;
	int	fmt, bind, w, h, bpp;
	int	surf;
	int	view;
	int	viewna;	/* view's alpha is one */
	ulong	used;
	int	busy;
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
};

struct Pt2
{
	double	x, y;
};

static struct {
	int	init;	/* 1 ready, -1 failed */
	int	handle;
	int	vs, fs, fskill, curfs, ve, rs;
	int	blend[16][2];
	int	dsa[2][8][2];
	int	samp[2][2];
	int	vbuf;
	Tex	tex[Ntex];
	ulong	tick;
	u32int	*cmd;
	int	ncmd;
	int	over;
	float	*gv;
	int	ngv;
} vg;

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

static int
mkshader(int type, char *s)
{
	int h, n, i, j;
	u32int w;

	n = strlen(s)+1;
	h = ++vg.handle;
	cmd0(VCcreate, VOshader, 5 + (n+3)/4);
	cmd(h);
	cmd(type);
	cmd(n);	/* the whole length; no continuation */
	cmd(1024);	/* tokens */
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
mkrasterizer(void)
{
	int h;

	h = ++vg.handle;
	cmd0(VCcreate, VOrasterizer, 9);
	cmd(h);
	/* clip_halfz, scissor, half pixel centres; depth clamped; no cull (done here) */
	cmd(1<<2 | 1<<14 | 1<<29);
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

static int
mkdsa(int on, int func, int write)
{
	int h;

	h = ++vg.handle;
	cmd0(VCcreate, VOdsa, 5);
	cmd(h);
	cmd(on ? 1 | write<<1 | func<<2 : 0);
	cmd(0);
	cmd(0);
	cmd(0);
	return h;
}

static int
mksampler(int repl, int smooth)
{
	int h, wrap, f;

	wrap = repl ? 0 : 3;	/* REPEAT, CLAMP_TO_BORDER */
	f = smooth ? 1 : 0;
	h = ++vg.handle;
	cmd0(VCcreate, VOsampler, 9);
	cmd(h);
	cmd(wrap | wrap<<3 | wrap<<6 | f<<9 | 2<<11 | f<<13);	/* no mipmaps */
	cmd(0);
	cmd(0);
	cmd(0);
	cmd(0); cmd(0); cmd(0); cmd(0);	/* border: transparent */
	return h;
}

static int
vginit(void)
{
	vg.cmd = malloc(Maxcmd*sizeof(u32int));
	vg.ngv = 1024;
	vg.gv = malloc(vg.ngv*Vfloats*sizeof(float));
	if(vg.cmd == nil || vg.gv == nil)
		return -1;
	vg.vbuf = vgnewres(VTbuffer, VFr8, VBvertex, Maxv*Vfloats*sizeof(float), 1, 1);
	if(vg.vbuf <= 0)
		return -1;
	vg.vs = mkshader(VSvertex, vstext);
	vg.fs = mkshader(VSfragment, fstext);
	vg.fskill = mkshader(VSfragment, fskilltext);
	vg.curfs = vg.fs;
	vg.ve = mkvelems();
	vg.rs = mkrasterizer();
	cmd0(VCbindshader, 0, 2);
	cmd(vg.vs);
	cmd(VSvertex);
	cmd0(VCbindshader, 0, 2);
	cmd(vg.fs);
	cmd(VSfragment);
	bind(VOvelems, vg.ve);
	bind(VOrasterizer, vg.rs);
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

static int
depthfmt(ulong chan, int *bpp)
{
	switch(chan){
	case Z16:	*bpp = 2; return VFz16;
	case Z24X8:	*bpp = 4; return VFs8z24;
	case ZAUTO:	*bpp = 4; return VFs8z24;	/* the hardware's 24 bits (§2.2) */
	}
	return 0;
}

static void
freetex(Tex *t)
{
	if(t->surf)
		destroy(VOsurface, t->surf);
	if(t->view)
		destroy(VOsview, t->view);
	submit();
	vgfreeres(t->res);
	memset(t, 0, sizeof *t);
}

/* a texture of fmt at least w×h, not busy in this call */
static Tex*
gettex(int fmt, int bind, int w, int h, int bpp)
{
	Tex *t, *old;
	int i;

	old = nil;
	for(i=0; i<Ntex; i++){
		t = &vg.tex[i];
		if(t->res && !t->busy && t->fmt == fmt && t->bind == bind && t->w == w && t->h == h)
			goto found;
		if(t->res == 0 || t->busy)
			continue;
		if(old == nil || t->used < old->used)
			old = t;
	}
	for(i=0; i<Ntex; i++)
		if(vg.tex[i].res == 0)
			break;
	if(i == Ntex){
		if(old == nil)
			return nil;
		freetex(old);
		t = old;
	}else
		t = &vg.tex[i];
	t->res = vgnewres(VT2d, fmt, bind, w, h, bpp);
	if(t->res <= 0){
		t->res = 0;
		return nil;
	}
	t->fmt = fmt;
	t->bind = bind;
	t->w = w;
	t->h = h;
	t->bpp = bpp;
found:
	t->busy = 1;
	t->used = ++vg.tick;
	return t;
}

static int
surface(Tex *t)
{
	if(t->surf == 0){
		t->surf = ++vg.handle;
		cmd0(VCcreate, VOsurface, 5);
		cmd(t->surf);
		cmd(t->res);
		cmd(t->fmt);
		cmd(0);
		cmd(0);
	}
	return t->surf;
}

static int
view(Tex *t, int noalpha)
{
	if(t->view && t->viewna != noalpha){
		destroy(VOsview, t->view);
		t->view = 0;
	}
	if(t->view == 0){
		t->view = ++vg.handle;
		t->viewna = noalpha;
		cmd0(VCcreate, VOsview, 6);
		cmd(t->view);
		cmd(t->res);
		cmd(t->fmt);
		cmd(0);
		cmd(0);
		cmd(0 | 1<<3 | 2<<6 | (noalpha ? 5 : 3)<<9);
	}
	return t->view;
}

static int
rup(int n)
{
	return (n+63) & ~63;
}

/* r of m (r.min at the texture's origin) to t's CPU copy and the GPU */
static int
upload(Tex *t, Memimage *m, Rectangle r)
{
	uchar *s, *d;
	int y, n, ss, ds;

	s = byteaddr(m, r.min);
	d = vgmem(t->res);
	n = Dx(r)*t->bpp;
	ss = m->width*sizeof(u32int);
	ds = t->w*t->bpp;
	for(y=0; y<Dy(r); y++, s+=ss, d+=ds)
		memmove(d, s, n);
	return vgput(t->res, 0, 0, Dx(r), Dy(r));
}

static int
download(Tex *t, Memimage *m, Rectangle r)
{
	uchar *s, *d;
	int y, n, ss, ds;

	if(vgget(t->res, 0, 0, Dx(r), Dy(r)) < 0)
		return -1;
	s = vgmem(t->res);
	d = byteaddr(m, r.min);
	n = Dx(r)*t->bpp;
	ds = m->width*sizeof(u32int);
	ss = t->w*t->bpp;
	for(y=0; y<Dy(r); y++, s+=ss, d+=ds)
		memmove(d, s, n);
	return 0;
}

static void
emit(Map *m, float *g, double x, double y, double z, double c[4],
	double q, double u, double v, int bu, int bv)
{
	double w;
	int i;

	/* x, y: 28.4 from the texture's origin; q in (0, 1] */
	w = 1/q;
	g[0] = ((x/16 - m->vx)*2/m->v - 1)*w;
	g[1] = ((y/16 - m->vy)*2/m->v - 1)*w;
	if(m->z16)
		g[2] = (double)(uvlong)(z/65536)/65535*w;
	else
		g[2] = z/4294967296.0*w;
	g[3] = w;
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

/* one triangle into g; returns the number of vertices */
static int
tri(Map *m, Vertex *v, ulong mode, float *g)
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
	front = (mode&Tcw) ? o > 0 : o < 0;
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
		for(k=0; k<4; k++)
			dc[k] = lc[k];
		emit(m, g+(3*n+j)*Vfloats, a[j].x, a[j].y, lz, dc, lq, lu/lq, lv/lq, eu, ev);
	}
	/* a fan; the polygon's vertices were put after the 3(n-2) used */
	k = 0;
	for(j=1; j+1<n; j++){
		memmove(g+(k++)*Vfloats, g+(3*n)*Vfloats, Vfloats*sizeof(float));
		memmove(g+(k++)*Vfloats, g+(3*n+j)*Vfloats, Vfloats*sizeof(float));
		memmove(g+(k++)*Vfloats, g+(3*n+j+1)*Vfloats, Vfloats*sizeof(float));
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

static void
unbusy(void)
{
	int i;

	for(i=0; i<Ntex; i++)
		vg.tex[i].busy = 0;
}

/*
 * par's triangles into par->dst, clipped to r; the depth of dst
 * pixel p is at p+zoff in par->zbuf. Returns 0 to leave it to memdraw.
 */
int
virgltri(Memtriparam *p, Rectangle r, Point zoff)
{
	Memimage *dst, *zb, *src;
	Tex *ct, *zt, *st;
	Map m;
	float *g;
	int i, n, k, cf, sf, zf, alpha, salpha, zbpp, smooth, zfunc, zw, nb;

	dst = p->dst;
	zb = p->zbuf;
	src = p->src;
	if((src->flags|dst->flags)&Fbuf || (zb != nil && !(zb->flags&Fbuf)))
		return 0;
	if(vg.init == 0)
		vg.init = vginit();
	if(vg.init < 0)
		return 0;
	if((cf = colorfmt(dst->chan, &alpha)) == 0 || (sf = colorfmt(src->chan, &salpha)) == 0)
		return 0;
	if(src->data == dst->data)
		return 0;	/* read while drawn: memdraw's order */
	zf = zbpp = 0;
	if(zb != nil && (zf = depthfmt(zb->chan, &zbpp)) == 0)
		return 0;
	if(!rectclip(&r, p->r))
		return 1;
	if(Dx(r) + 4 > Vmax || Dy(r) + 4 > Vmax || Dx(src->r) > Vmax || Dy(src->r) > Vmax)
		return 0;
	/* the sampler's path alone (§5.3) */
	m.repl = (src->flags&Frepl) != 0;
	if(m.repl){
		if(!rectinrect(reach(p), src->clipr))
			return 0;
	}else if(!salpha || !rectinrect(src->r, src->clipr))
		return 0;

	m.ox = 16*(vlong)r.min.x;
	m.oy = 16*(vlong)r.min.y;
	m.clip = Rect(-1, -1, Dx(r)+1, Dy(r)+1);
	m.v = Vmax;
	m.vx = (m.clip.min.x + m.clip.max.x)/2 - m.v/2;
	m.vy = (m.clip.min.y + m.clip.max.y)/2 - m.v/2;
	m.z16 = zf == VFz16;
	m.bx = p->sp.x - src->r.min.x;
	m.by = p->sp.y - src->r.min.y;
	m.tw = Dx(src->r);
	m.th = Dy(src->r);
	if(vg.ngv < (p->n/3)*Maxgv){
		g = malloc((p->n/3)*Maxgv*Vfloats*sizeof(float));
		if(g == nil)
			return 0;
		free(vg.gv);
		vg.gv = g;
		vg.ngv = (p->n/3)*Maxgv;
	}
	n = 0;
	for(i=0; i+3<=p->n; i+=3)
		n += tri(&m, &p->v[i], p->mode, vg.gv + n*Vfloats);
	if(n == 0)
		return 1;

	ct = gettex(cf, VBrender|VBsampler, rup(Dx(r)), rup(Dy(r)), 4);
	zt = nil;
	if(zb != nil)
		zt = gettex(zf, VBdepth, rup(Dx(r)), rup(Dy(r)), zbpp);
	st = gettex(sf, VBsampler, Dx(src->r), Dy(src->r), 4);
	if(ct == nil || st == nil || (zb != nil && zt == nil)){
		unbusy();
		return 0;
	}
	if(upload(ct, dst, r) < 0
	|| (zt != nil && upload(zt, zb, rectaddpt(r, zoff)) < 0)
	|| upload(st, src, src->r) < 0){
		unbusy();
		return 0;
	}

	smooth = (p->mode&Tsmooth) != 0;
	zfunc = p->mode&Zfuncmask;
	zw = (p->mode&Zwrite) != 0 && zt != nil;
	if(vg.blend[p->op&15][alpha] == 0)
		vg.blend[p->op&15][alpha] = mkblend(p->op, alpha);
	if(vg.dsa[zt != nil][zfunc][zw] == 0)
		vg.dsa[zt != nil][zfunc][zw] = mkdsa(zt != nil, zfunc, zw);
	if(vg.samp[m.repl][smooth] == 0)
		vg.samp[m.repl][smooth] = mksampler(m.repl, smooth);
	surface(ct);
	if(zt != nil)
		surface(zt);
	view(st, !salpha);

	k = p->op == SoverD ? vg.fskill : vg.fs;
	if(k != vg.curfs){
		cmd0(VCbindshader, 0, 2);
		cmd(k);
		cmd(VSfragment);
		vg.curfs = k;
	}
	cmd0(VCframebuffer, 0, 3);
	cmd(1);
	cmd(zt != nil ? zt->surf : 0);
	cmd(ct->surf);
	cmd0(VCviewport, 0, 7);
	cmd(0);
	cmd(fu(m.v/2));
	cmd(fu(m.v/2));
	cmd(fu(1.0));
	cmd(fu(m.vx + m.v/2));
	cmd(fu(m.vy + m.v/2));
	cmd(fu(0.0));
	cmd0(VCscissor, 0, 3);
	cmd(0);
	cmd(0);
	cmd(Dx(r) | Dy(r)<<16);
	bind(VOblend, vg.blend[p->op&15][alpha]);
	bind(VOdsa, vg.dsa[zt != nil][zfunc][zw]);
	cmd0(VCsamplerviews, 0, 3);
	cmd(VSfragment);
	cmd(0);
	cmd(st->view);
	cmd0(VCsamplerstates, 0, 3);
	cmd(VSfragment);
	cmd(0);
	cmd(vg.samp[m.repl][smooth]);
	cmd0(VCconstbuf, 0, 2+4);
	cmd(VSfragment);
	cmd(0);
	cmd(fu(1.0/m.tw));
	cmd(fu(1.0/m.th));
	cmd(fu(-0.5));
	cmd(0);

	for(i=0; i<n; i+=k){
		k = n-i;
		if(k > Maxv)
			k = Maxv;
		nb = k*Vfloats*sizeof(float);
		room(12 + nb/4 + 4 + 13);
		cmd0(VCinlinewrite, 0, 11 + nb/4);
		cmd(vg.vbuf);
		cmd(0);	/* level */
		cmd(0);	/* usage */
		cmd(0);	/* stride */
		cmd(0);	/* layer stride */
		cmd(0); cmd(0); cmd(0);	/* x, y, z */
		cmd(nb); cmd(1); cmd(1);	/* w, h, d */
		g = vg.gv + i*Vfloats;
		for(k=0; k<nb/4; k++)
			cmd(fu(g[k]));
		k = nb/(Vfloats*sizeof(float));
		cmd0(VCvertexbuffers, 0, 3);
		cmd(Vfloats*sizeof(float));
		cmd(0);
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
	if(submit() < 0){
		unbusy();
		return 0;
	}
	if(download(ct, dst, r) < 0 || (zw && download(zt, zb, rectaddpt(r, zoff)) < 0)){
		unbusy();
		return 0;	/* memdraw draws it again, over what came back */
	}
	unbusy();
	return 1;
}

extern int (*gputri)(Memtriparam*, Rectangle, Point);

void
virgltrilink(void)
{
	gputri = virgltri;
}
