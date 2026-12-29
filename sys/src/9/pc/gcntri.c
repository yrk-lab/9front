/*
 * Triangles ('G') on AMD's GCN 1, and the images it keeps in the card's
 * memory: memsync brings back what memdraw touches. Colour is linear, in
 * rows; depth is in the chip's 8x8 tiles. The engine draws in fixed
 * pixels of 1/16, as memdraw; q goes to it as 1/w.
 *
 * What the CPU gives the card for a call (vertices, descriptors) goes
 * in slots, Nslot in turn, that it fills while the card reads the others.
 * A job is all that was put in the ring between two fences.
 *
 * gcn.c is the engine below this, gcnpc.c the machine's side.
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
#include "gcn.h"
#include "gcnshaders.h"

extern int gpuleft(char*);

enum {
	Nslot	= 16,
	Slotsz	= 1024*1024,
	Tabsz	= 256,		/* a call's descriptors and constants, before its vertices */
	Ptabsz	= 2048,		/* and a program's: */
	Maxsrc	= 16,
	Maxpass	= Maxpassed,
	Vtabsz	= 64 + Maxuni*4,	/* and its vertex part's, but for all the args */
	Vmid	= 2048,		/* that draws the pixels from -Vscale to Vscale around it */
	Vscale	= 4096,
	Far	= 1<<24,	/* where a program's u, v end */
	Nkern	= 64,		/* shaders kept */
	Kernsz	= 32*1024,	/* one's room; a longer one takes several */
	Maxkern	= 32,		/* so many at most, */
	Maxvkern	= 8,	/* and a vertex part's, which leaves its call's pixel part where it is */
	Codesz	= 64*1024 + Nkern*Kernsz,
	Passvs	= 32*1024,	/* the vertex shaders that pass 0, 1... fours on, */
	Passvssz	= 512,	/* so far apart */
	Vfloats	= 12,		/* x y z q, r g b a, u v, the second u v */
	Vsize	= Vfloats*4,
	Margin	= 2000,		/* pixels round what is drawn, past which triangles are clipped */
	Maxsnap	= 500,		/* the most a clipped vertex moves along its edge */
	Maxclip	= 9,
	Maxside	= 8192,		/* an image's width or height */
	Drawroom	= 1024,	/* words in the ring for a call */
	Hang	= 2000,		/* ms */
	Align	= 4096,		/* of images in card memory */

	/* an image's kind */
	Krows	= 0,
	Kmips,			/* the levels of a Memmips */
	Kdepth,
	Kbytes,			/* a buffer's rows, one after another */

	/* a shader: where the colour is from, and to drop 0 or not */
	Sflat	= 0,
	Stex,
	Smul,
	Syuv,
	Skill	= 4,
	Nshader	= 8,
};

/*
 * The shader of a part of a program (gcnprog.c), at Kernsz times its
 * place. One that takes more has the places after it too, whose first
 * says so.
 */
typedef struct Kern Kern;
struct Kern
{
	u32int	*w;	/* the words of the fields and instructions it is of; nil: none */
	int	nw;
	int	part;	/* 0 vertex, 1 pixel */
	int	npass, nsrc, narg, nkonst;
	Progscalar	*s;
	int	nv;	/* vector registers */
	int	kil;
	int	placed;	/* it is in card memory: how many places it takes */
	Kern	*first;	/* the shader this place is part of, or nil */
	u32int	seq;	/* the last job that uses it */
	ulong	used;
};

typedef struct Img Img;
struct Img
{
	Img	*next;		/* by a */
	Memdata	*md;
	uvlong	a;		/* in card memory */
	ulong	size;
	int	kind;
	int	bpp;		/* bytes */
	int	pitch;		/* bytes; a level's is its own */
	Rectangle	r;
	int	zero, width;	/* of the Memimage it was made for */
	int	left;		/* pixels before r.min.x, to line depth up with colour */
	int	h;		/* rows of depth, a multiple of 8 */
	ulong	stencil;	/* where from a a Z24S8's stencil is, in tiles too; or 0 */
	Memmips	*mips;
	Rectangle	cpu;	/* memdraw's copy is newer here */
	Rectangle	gpu;	/* the card's is newer here; the two don't meet */
	ulong	drew;		/* the call that drew on it last (gt.op) */
	u32int	seq;		/* the last job that uses it */
	u32int	upseq;		/* and the last that reads memdraw's copy */
	ulong	used;
	int	inuse;		/* by the call being made */
};

static struct {
	uvlong	slots, code;	/* in card memory, where the CPU reaches it */
	uvlong	lo, hi;		/* images */
	ulong	shoff[Nshader];
	Img	*img;
	int	set;		/* the state no call changes is in the chip */
	int	open;		/* the ring has more than the last fence */
	uvlong	kicked;		/* when the open job last went to the engine */
	int	slot;
	ulong	fill;		/* bytes of the slot used */
	u32int	slotseq[Nslot];
	ulong	op;		/* counts calls */
	ulong	synced;		/* the last one whose pixels are in memory */
	int	copied;		/* copies since: the caches may be old */
	u32int	upseq;
	u32int	flushseq;	/* the last to write the screen */
	ulong	tick;
	float	*gv;
	int	ngv;		/* floats */
	Kern	kern[Nkern];
} gt;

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

static float
uf(u32int u)
{
	union {
		float	f;
		u32int	u;
	} x;

	x.u = u;
	return x.f;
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

/* the job that what is put in the ring now is of */
static u32int
thisjob(void)
{
	return gc.seq+1 != 0 ? gc.seq+1 : 1;
}

static void
endjob(void)
{
	if(!gt.open)
		return;
	gt.open = 0;
	gcfence();
	gckick();
}

/* the engine stopped: gcnpc.c starts it again, or leaves it off */
static void
hang(char *why)
{
	if(++gc.seq == 0)	/* the job that was being put in the ring */
		gc.seq = 1;
	gcnhang(why);
	gt.set = 0;
	gt.open = 0;
	gt.synced = gt.op;
	gt.copied = 1;
}

static int
waitjob(u32int s)
{
	if((int)(gcseq() - s) >= 0)
		return 0;
	if(!gc.on)
		return -1;
	endjob();
	if(gcwait(s, Hang) == 0)
		return 0;
	hang("a job did not end");
	return -1;
}

static int
room(int n)
{
	uvlong t;

	if(gcroom(n) < 0){
		hang("the ring does not drain");
		return -1;
	}
	if(gt.open){	/* a pause in a job is no busy time: it begins again */
		t = fastticks(nil);
		if((vlong)(t - gt.kicked) > (vlong)us2fastticks(10000)){
			gt.kicked = t;
			gcbegin();
		}
	}
	return 0;
}

static void
openjob(void)
{
	if(gt.open)
		return;
	gt.open = 1;
	gt.kicked = fastticks(nil);
	gcbegin();
}

static void
use(Img *v)
{
	openjob();
	v->seq = thisjob();
}

/* before what reads pixels drawn or copied by what is in the ring already */
static void
sync(void)
{
	gcsync();
	gt.synced = gt.op;
	gt.copied = 0;
}

/* n bytes of the slot being filled: an offset in card memory, or 0 */
static uvlong
slotroom(ulong n)
{
	uvlong a;

	if(gt.fill + n > Slotsz){
		endjob();
		gt.slotseq[gt.slot] = gc.seq;
		gt.slot = (gt.slot+1) % Nslot;
		gt.fill = 0;
		if(waitjob(gt.slotseq[gt.slot]) < 0)
			return 0;
	}
	a = gt.slots + gt.slot*Slotsz + gt.fill;
	gt.fill += n+255 & ~255;
	return a;
}

/*
 * Where the chip looks for level k of m, as addrlib lays a linear image
 * with levels out on SI: the width is made a power of two and then
 * halved, the height halved first; rows are multiples of 64 bytes, a
 * level of 64 pixels.
 */
static ulong
levelplace(Memmips *m, int k, int *pitch)
{
	ulong a;
	int i, w, h, n, bpp, step;

	bpp = m->i->depth/8;
	step = 64/bpp;
	a = 0;
	for(i = 0;; i++){
		for(w = 1; w < Dx(m->level[0]); w <<= 1)
			;
		for(h = 1; h < Dy(m->level[0])>>i; h <<= 1)
			;
		w = w>>i > 0 ? w>>i : 1;
		n = w+step-1 & ~(step-1);
		while(n*h & 63)
			n += step;
		*pitch = n*bpp;
		if(i == k)
			return a;
		a += n*h*bpp;
	}
}

/* pixel x, y of depth, in pixels from its corner on the card */
static ulong
ztile(Img *v, int x, int y)
{
	ulong t;

	t = (y>>3)*(v->pitch/v->bpp>>3) + (x>>3);
	return t<<6 | x&1 | (y&1)<<1 | (x&2)<<1 | (y&2)<<2 | (x&4)<<2 | (y&4)<<3;
}

/* all of v's depth, to the card or back; its Z24 is the top of memdraw's, and a stencil below */
static int
zxfer(Img *v, int up)
{
	uchar *t, *p, *q;
	int x, y, r;
	ulong o;

	t = malloc(v->size);
	if(t == nil)
		return -1;
	r = 0;
	if(up)
		memset(t, 0, v->size);
	else{
		r = gcdown(v->a, v->size, t, v->size, v->size, 1);
		use(v);
		if(r == 0)
			r = waitjob(v->seq);
	}
	for(y = 0; r == 0 && y < Dy(v->r); y++){
		p = v->md->bdata + v->zero + (v->r.min.y+y)*(vlong)v->width*sizeof(ulong) + v->r.min.x*v->bpp;
		for(x = 0; x < Dx(v->r); x++, p += v->bpp){
			o = ztile(v, v->left+x, y);
			q = t + o*v->bpp;
			if(v->bpp == 2){
				if(up)
					*(u16int*)q = *(u16int*)p;
				else
					*(u16int*)p = *(u16int*)q;
			}else if(up)
				*(u32int*)q = *(u32int*)p>>8;
			else
				*(u32int*)p = *(u32int*)q<<8;
			if(v->stencil != 0){
				if(up)
					t[v->stencil+o] = p[0];
				else
					p[0] = t[v->stencil+o];
			}
		}
	}
	if(up){
		r = gcup(v->a, v->size, t, v->size, v->size, 1);
		use(v);
		if(waitjob(v->seq) < 0)
			r = -1;
	}
	free(t);
	return r;
}

/* r of v to the card, or back and waited for */
static int
xfer(Img *v, Rectangle r, int up)
{
	uchar *p;
	uvlong c;
	Rectangle l;
	int k, n, pitch;

	if(!gc.on)
		return -1;
	if(empty(r = meet(r, v->r)))
		return 0;
	if(room(Drawroom) < 0)
		return -1;
	openjob();
	if(gt.synced != gt.op)
		sync();
	n = 0;
	switch(v->kind){
	case Kdepth:
		n = zxfer(v, up);
		break;
	case Kmips:
		if(!up)
			break;	/* never drawn on */
		for(k = 0; k <= v->mips->n && n == 0; k++){
			l = v->mips->level[k];
			c = v->a + levelplace(v->mips, k, &pitch);
			p = v->md->bdata + v->zero + l.min.y*(vlong)v->width*sizeof(ulong) + l.min.x*v->bpp;
			n = gcup(c, pitch, p, v->width*sizeof(ulong), Dx(l)*v->bpp, Dy(l));
		}
		break;
	default:
		c = v->a + (r.min.y-v->r.min.y)*(vlong)v->pitch + (r.min.x-v->r.min.x)*v->bpp;
		p = v->md->bdata + v->zero + r.min.y*(vlong)v->width*sizeof(ulong) + r.min.x*v->bpp;
		if(up)
			n = gcup(c, v->pitch, p, v->width*sizeof(ulong), Dx(r)*v->bpp, Dy(r));
		else
			n = gcdown(c, v->pitch, p, v->width*sizeof(ulong), Dx(r)*v->bpp, Dy(r));
		break;
	}
	if(n < 0){
		hang("a copy");
		return -1;
	}
	use(v);
	if(up){
		gt.copied = 1;
		v->upseq = gt.upseq = v->seq;
	}else if(waitjob(v->seq) < 0)
		return -1;
	return 0;
}

/* what the CPU changed, to the card, before it reads or draws on v */
static int
gpuuse(Img *v)
{
	if(!empty(v->cpu)){
		if(xfer(v, v->cpu, 1) < 0)
			return -1;
		v->cpu = ZR;
	}
	return 0;
}

static void
dropimg(Img *v)
{
	Img **l;

	waitjob(v->upseq);
	for(l = &gt.img; *l != v; l = &(*l)->next)
		;
	*l = v->next;
	v->md->hw = nil;
	free(v);
}

/* memdraw's copy made whole, and v dropped; the card may still use its place */
static void
evict(Img *v)
{
	xfer(v, v->gpu, 0);
	dropimg(v);
}

/* the place in card memory for n bytes, after *l; other images may have to go */
static uvlong
place(ulong n, Img ***l)
{
	Img *v, *old, **p;
	uvlong a;

	for(;;){
		a = gt.lo;
		old = nil;
		for(p = &gt.img; (v = *p) != nil; p = &v->next){
			if(v->a >= a+n)
				break;
			a = v->a + v->size;
			if(!v->inuse && (old == nil || v->used < old->used))
				old = v;
		}
		if(a+n <= gt.hi){
			*l = p;
			return a;
		}
		for(; v != nil; v = v->next)
			if(!v->inuse && (old == nil || v->used < old->used))
				old = v;
		if(old == nil)
			return 0;
		evict(old);
	}
}

/* m on the card, made if need be; left is depth's, mm the levels that m is */
static Img*
getimg(Memimage *m, int kind, int left, Memmips *mm)
{
	Img *v, **l;
	uvlong a;
	int w, k;

	v = m->data->hw;
	if(v != nil){
		if(v->kind == kind && v->zero == m->zero && v->width == m->width
		&& v->left == left && v->bpp == m->depth/8
		&& (kind == Krows ? rectinrect(m->r, v->r) : eqrect(m->r, v->r)))
			goto found;
		if(v->inuse){	/* the call has it already, laid out in another way */
			gpuleft("src");
			return nil;
		}
		evict(v);
	}
	v = mallocz(sizeof *v, 1);
	if(v == nil)
		return nil;
	v->bpp = m->depth/8;
	v->r = m->r;
	v->left = left;
	switch(kind){
	case Kdepth:
		w = left+Dx(m->r)+63 & ~63;
		v->h = Dy(m->r)+7 & ~7;
		v->pitch = w*v->bpp;
		v->size = v->pitch*v->h;
		if(m->chan == Z24S8){
			v->stencil = v->size;
			v->size += w*v->h;
		}
		break;
	case Kbytes:
		v->pitch = Dx(m->r)*v->bpp;
		v->size = v->pitch*Dy(m->r);
		break;
	case Kmips:
		v->mips = mm;
		v->size = levelplace(mm, mm->n, &k);
		v->size += k*64;	/* more than its last */
		levelplace(mm, 0, &v->pitch);
		break;
	default:
		k = v->bpp > 4 ? 64*v->bpp : 256;	/* 64 pixels, to draw on it */
		v->pitch = Dx(m->r)*v->bpp+k-1 & ~(k-1);
		v->size = v->pitch*(Dy(m->r)+7 & ~7);
		break;
	}
	v->size = v->size+Align-1 & ~(Align-1);
	a = place(v->size, &l);
	if(a == 0){
		free(v);
		return nil;
	}
	v->a = a;
	v->next = *l;
	*l = v;
	v->kind = kind;
	v->md = m->data;
	v->zero = m->zero;
	v->width = m->width;
	v->cpu = m->r;
	m->data->hw = v;
found:
	v->inuse = 1;
	v->used = ++gt.tick;
	return v;
}

static void
unuse(void)
{
	Img *v;

	for(v = gt.img; v != nil; v = v->next)
		v->inuse = 0;
}

/* the call drew on r of v */
static void
gpudrew(Img *v, Rectangle r)
{
	v->gpu = join(v->gpu, meet(r, v->r));
	v->drew = gt.op;
}

/* memsynchook: memdraw is about to touch r of m */
static void
gcnsync(Memimage *m, Rectangle r, int mode)
{
	Img *v;

	if(m == nil){		/* the image pool may move blocks */
		waitjob(gt.upseq);
		return;
	}
	v = m->data->hw;
	if(mode == Mwait){
		waitjob(v->seq);
		return;
	}
	if(m->zero != v->zero || m->width != v->width)
		r = v->r;	/* another view of the bytes */
	if(empty(r = meet(r, v->r)))
		return;
	if(!empty(meet(r, v->gpu))){
		if(mode != Mover || !rectinrect(v->gpu, r))
			xfer(v, v->gpu, 0);
		v->gpu = ZR;
	}
	if(mode == Mread)
		return;
	/* the two areas must not meet */
	if(!empty(meet(join(v->cpu, r), v->gpu)))
		gpuuse(v);
	waitjob(v->upseq);
	v->cpu = join(v->cpu, r);
}

/* memfreehook */
static int
gcnfreed(Memdata *md)
{
	dropimg(md->hw);
	return 0;
}

/* a source's place in the texture unit */
typedef struct Mtex Mtex;
struct Mtex
{
	int	wrapu, wrapv;	/* replicated, and not clamped */
	int	nearest;
	int	mixed;		/* of the planes read by its u, v, some are nearest, some not */
	int	bx, by;		/* sp - src->r.min */
	int	tw, th;
	double	itw, ith;	/* 1/tw, 1/th */
};

typedef struct Map Map;
struct Map
{
	Point	o;		/* the target's origin, in dst */
	int	tex;		/* textures, 0 to 2 */
	Mtex	t[2];		/* the second for a second u, v (Pmul) */
	int	zbits;		/* 16, 24, or 0 */
	int	flat;		/* c the same at the vertices: kept exact */
	double	zs, zb;		/* depth as z·zs + zb (emit) */
	ulong	srgba;		/* a plain colour, when !tex */
	Rectangle	clip;	/* r and Margin round it, from o */
	int	prog;		/* a program's pixel part draws it */
	int	npass;		/* its passed-on values, in fours */
	int	nf;		/* floats in a vertex */
};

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
vertex(Map *m, float *g, double x, double y, double z, double q)
{
	g[0] = x*(1.0/16);
	g[1] = y*(1.0/16);
	g[2] = z*m->zs + m->zb;		/* the depth mapping, set in drawcall */
	g[3] = q;
}

static void
emit(Map *m, float *g, double x, double y, double z, double c[4], double q, double *u, double *v)
{
	double k;
	int i;

	vertex(m, g, x, y, z, q);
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
 * float keeps the fractions near it. A u or v that is the same all over
 * the triangle is read at its texel's centre: on an edge, as a client
 * picks a colour from a palette, the sampler's rounding could take the
 * next.
 * If mixed it only goes off the edge, by what a smooth plane won't show.
 */
static void
texels(Mtex *t, Point *uv, double *u, double *v)
{
	vlong eu, ev;
	int i, bu, bv, oneu, onev;

	bu = uv[0].x >> 16;
	bv = uv[0].y >> 16;
	eu = bu + t->bx;
	ev = bv + t->by;
	oneu = (t->nearest || t->mixed) && uv[0].x == uv[1].x && uv[0].x == uv[2].x;
	onev = (t->nearest || t->mixed) && uv[0].y == uv[1].y && uv[0].y == uv[2].y;
	if(t->wrapu)
		eu = (eu % t->tw + t->tw) % t->tw;
	if(t->wrapv)
		ev = (ev % t->th + t->th) % t->th;
	for(i = 0; i < 3; i++){
		u[i] = eu + ((vlong)uv[i].x - ((vlong)bu<<16)) / 65536.0;
		v[i] = ev + ((vlong)uv[i].y - ((vlong)bv<<16)) / 65536.0;
		if(oneu)
			u[i] = t->mixed ? u[i] + 1/256.0 : eu + 0.5;
		if(onev)
			v[i] = t->mixed ? v[i] + 1/256.0 : ev + 0.5;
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
				vertex(m, g+i*m->nf, x[i], y[i], v[i].z, q[i]);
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
			vertex(m, g+(3*n+j)*m->nf, a[j].x, a[j].y, lz, lq);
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

typedef struct Call Call;
struct Call
{
	Map	m;
	uvlong	ca;		/* the target, a card address: pixel 0, 0 of its frame */
	int	cpitch;		/* in pixels */
	ulong	cchan;
	Img	*z;
	Stencil	*stencil;	/* the test of z's, or nil */
	int	shader;
	int	op;
	ulong	mode;
	int	opaque;		/* every fragment's alpha 1: SoverD is S */
	int	zonly;		/* no colour (Drawop D) */
	Rectangle	dr;	/* what may be drawn on, in the target's frame */
	int	nt;		/* textures */
	struct {
		uvlong	a;	/* a card address */
		ulong	chan;
		int	w, h, pitch;	/* pixels */
		int	how, lod;
		int	wrapu, wrapv;
	} t[Maxsrc];
	Kern	*kern;		/* a program's, and its uniforms */
	u32int	uni[Maxuni];
	Kern	*vert;		/* its vertex part's, if the card runs that, and that one's */
	u32int	vuni[Maxuni];
	float	place[3];	/* what moves the position, and 1/Vscale */
	uvlong	va, ia;		/* the vertices and the indices, card addresses; ia 0: none */
	ulong	nv;
	Memprogtris	*vt;
	float	k[14];		/* Pyuv's: what each colour takes of y, u, v and 1; u, v by those of y */
};

static void
ctx(ulong r, u32int v)
{
	gcemit(PKT(Psetctx, 2));
	gcemit((r-CTX)/4);
	gcemit(v);
}

static void
sh(ulong r, u32int v)
{
	gcemit(PKT(Psetsh, 2));
	gcemit((r-SH)/4);
	gcemit(v);
}

/* what no call changes */
static void
common(void)
{
	static u32int fixed[] = {
		0x28240, 1U<<31,	/* PA_SC_GENERIC_SCISSOR_TL, _BR */
		0x28244, 16384<<16 | 16384,
		0x28204, 1U<<31,	/* PA_SC_WINDOW_SCISSOR_TL, _BR */
		0x28208, 16384<<16 | 16384,
		0x28030, 0,		/* PA_SC_SCREEN_SCISSOR_TL, _BR */
		0x28034, 16384<<16 | 16384,
		0x28350, 0x2a00126a,	/* PA_SC_RASTER_CONFIG: Tahiti, all its back ends */
		0x28400, ~0,		/* VGT_MAX_VTX_INDX, MIN, INDX_OFFSET */
		0x28404, 0,
		0x28408, 0,
		0x28aa0, 1,		/* VGT_INSTANCE_STEP_RATE_0 */
		0x28aa8, 127,		/* IA_MULTI_VGT_PARAM */
		0x28b54, 0,		/* VGT_SHADER_STAGES_EN: vertices and pixels */
		0x28a40, 0,		/* VGT_GS_MODE */
		0x28a84, 0,		/* VGT_PRIMITIVEID_EN */
		0x28ab4, 0,		/* VGT_REUSE_OFF */
		0x28a6c, 2,		/* VGT_GS_OUT_PRIM_TYPE: triangles */
		0x286e8, 0,		/* SPI_TMPRING_SIZE */
		0x28be4, 0<<3 | 2<<1 | 1,	/* PA_SU_VTX_CNTL: 1/16, centres at half */
		0x2881c, 0,		/* PA_CL_VS_OUT_CNTL */
		0x28230, 0xaaaaaaaa,	/* PA_SC_EDGERULE: top and left */
		0x28234, 0,		/* PA_SU_HARDWARE_SCREEN_OFFSET */
		0x28be8, 0x3f800000,	/* guard band */
		0x28bec, 0x3f800000,
		0x28bf0, 0x3f800000,
		0x28bf4, 0x3f800000,
		0x2820c, 0xffff,	/* PA_SC_CLIPRECT_RULE */
		0x28a48, 2,		/* PA_SC_MODE_CNTL_0 */
		0x28a4c, 0x760201bc,	/* PA_SC_MODE_CNTL_1 */
		0x28be0, 0,		/* PA_SC_AA_CONFIG */
		0x28c38, ~0,		/* PA_SC_AA_MASK */
		0x28c3c, ~0,
		0x282d0, 0,		/* PA_SC_VPORT_ZMIN_0, ZMAX_0 */
		0x282d4, 0x3f800000,
		0x28804, 0x130000,	/* DB_EQAA */
		0x28b70, 0x18700,	/* DB_ALPHA_TO_MASK */
		0x28000, 1<<6 | 1<<5,	/* DB_RENDER_CONTROL: nothing compressed */
		0x2800c, 0,		/* DB_RENDER_OVERRIDE */
		0x28010, 0,
		0x28004, 0,		/* DB_COUNT_CONTROL */
		0x28008, 0,		/* DB_DEPTH_VIEW */
		0x28abc, 0,		/* DB_HTILE_SURFACE */
		0x28044, 0,		/* DB_STENCIL_INFO */
		0x286e0, 0,		/* SPI_BARYC_CNTL */
		0x2870c, 4,		/* SPI_SHADER_POS_FORMAT */
		0x28710, 0,		/* SPI_SHADER_Z_FORMAT */
		0x28714, 4,		/* SPI_SHADER_COL_FORMAT: 4 half floats */
		0x2823c, 0xf,		/* CB_SHADER_MASK */
		0x28808, 0xcc0010,	/* CB_COLOR_CONTROL: copy */
	};
	int i;

	gcemit(PKT(Pctxcontrol, 2));
	gcemit(1U<<31);
	gcemit(1U<<31);
	gcemit(PKT(Pclearstate, 1));
	gcemit(0);
	for(i = 0; i < nelem(fixed); i += 2)
		ctx(fixed[i], fixed[i+1]);
	for(i = 1; i < 8; i++)
		ctx(0x28c70+i*0x3c, 0);	/* CB_COLOR1_INFO on: none */
	for(i = 0; i < Maxpass; i++)
		ctx(0x28644+4*i, i);	/* SPI_PS_INPUT_CNTL_0 and on */
	gcemit(PKT(Psetconf, 2));
	gcemit((VgtPrimtype-CONF)/4);
	gcemit(4);
	gcemit(PKT(Pninst, 1));
	gcemit(1);
	gt.set = 1;
}

/* where R G B A are in the bytes of chan, 0 for the first; a[3] < 0: no alpha */
static int
byteorder(ulong chan, int *o)
{
	static struct {
		ulong	chan;
		int	o[4];
	} t[] = {
		XRGB32,	2, 1, 0, -1,
		ARGB32,	2, 1, 0, 3,
		XBGR32,	0, 1, 2, -1,
		ABGR32,	0, 1, 2, 3,
		RGBA32,	3, 2, 1, 0,
		GREY8,	0, 0, 0, -1,
		ABGR64,	0, 1, 2, 3,
		ABGR128,	0, 1, 2, 3,
	};
	int i;

	for(i = 0; i < nelem(t); i++)
		if(t[i].chan == chan){
			memmove(o, t[i].o, sizeof t[i].o);
			return 1;
		}
	return 0;
}

/* the descriptors of texture i of c: 8 words, and the sampler's 4 */
static void
texture(u32int *p, Call *c, int i)
{
	enum { Float = 7<<6 };
	int o[4], j, smooth, how, fmt, tiles;

	fmt = 10;			/* four bytes */
	tiles = 8;			/* linear */
	byteorder(c->t[i].chan, o);
	switch(c->t[i].chan){
	case Z16:			/* depth: that, 0, 0 and 1 */
	case Z24X8:
	case Z24S8:
	case ZAUTO:
		fmt = c->t[i].chan == Z16 ? 2 : 20;	/* 16 bits, 24 below 8 */
		tiles = 4;
		o[0] = 0;
		o[1] = o[2] = -2;
		o[3] = -1;
		break;
	case GREY8:
		fmt = 1;
		break;
	case ABGR64:
		fmt = Float | 12;
		break;
	case ABGR128:
		fmt = Float | 14;
		break;
	}
	how = c->t[i].how;
	smooth = (how & Gsmooth) != 0;
	p[0] = c->t[i].a>>8;
	p[1] = c->t[i].a>>40 & 0xff | fmt<<20;
	p[2] = 4<<28 | (c->t[i].h-1)<<14 | c->t[i].w-1;
	p[3] = 9<<28 | tiles<<20;		/* 2D */
	if(c->t[i].lod != 0)
		p[3] |= 1<<25 | c->t[i].lod<<16;	/* sides padded, see levelplace */
	for(j = 0; j < 4; j++)
		p[3] |= (o[j] < 0 ? 2+o[j] : 4+o[j])<<3*j;
	p[4] = (c->t[i].pitch-1)<<13;
	p[5] = p[6] = p[7] = 0;
	/* 0 wrap, 2 the edge goes on, 6 the border's colour: 0 (§5.3) */
	p[8] = (how & Gclampu ? 2 : c->t[i].wrapu ? 0 : 6)
		| (how & Gclampv ? 2 : c->t[i].wrapv ? 0 : 6)<<3
		| (!smooth)<<27;	/* nearest: u, v cut off, not rounded to 1/256 first */
	p[9] = (c->t[i].lod<<8)<<12;	/* max level */
	p[10] = 0x64000000 | (smooth ? 5<<20 : 0);	/* the nearest level */
	p[11] = 0;
}

/* CB_BLEND0_CONTROL for op on a target with or without alpha */
static u32int
blend(int op, int alpha)
{
	enum { Zero, One, Sc, Isc, Sa, Isa, Da, Ida, Dc };
	static uchar f[Ndrawop][2] = {
		[Clear]		Zero, Zero,
		[DoutS]		Zero, Isa,
		[SoutD]		Ida, Zero,
		[SxorD]		Ida, Isa,
		[DinS]		Zero, Sa,
		[D]		Zero, One,
		[DatopS]	Ida, Sa,
		[DoverS]	Ida, One,
		[SinD]		Da, Zero,
		[SatopD]	Da, Isa,
		[S]		One, Zero,
		[SoverD]	One, Isa,
		[SmulD]		Dc, Isa,
		[SscreenD]	One, Isc,
	};
	int s, d;

	s = f[op][0];
	d = f[op][1];
	if(!alpha && (s == Da || s == Ida))
		s = s == Da ? One : Zero;	/* alpha is 255 */
	if(s == One && d == Zero)
		return 0;
	return 1<<30 | d<<8 | s;
}

/* what comes of a side's test: draw's actions, as the chip numbers them */
static u32int
stencilops(Stencilside *t)
{
	static uchar f[Nstencilop] = {
		[Stkeep]	0,
		[Stzero]	1,
		[Streplace]	3,	/* by what it is tested against */
		[Stinc]		5,
		[Stdec]		6,
		[Stinvert]	7,
		[Stincwrap]	8,
		[Stdecwrap]	9,
	};

	return f[t->zfail]<<8 | f[t->pass]<<4 | f[t->fail];
}

/* DB_STENCIL_CONTROL and the values for the front and the back; returns its part of DB_DEPTH_CONTROL */
static u32int
stencil(Stencil *st)
{
	u32int v;

	v = 1<<24 | st->wmask<<16 | st->rmask<<8 | st->ref;	/* 1 is what is added */
	ctx(0x2842c, stencilops(&st->back)<<12 | stencilops(&st->front));
	ctx(0x28430, v);
	ctx(0x28434, v);
	return st->back.func<<20 | st->front.func<<8 | 1<<7 | 1<<0;
}

/* where kn is, a card address */
static uvlong
kernplace(Kern *kn)
{
	return gc.base + gt.code + 64*1024 + (kn - gt.kern)*Kernsz;
}

/*
 * n places in a row, free from now on: of those whose shaders were
 * last used the longest ago.
 */
static Kern*
kernroom(int n)
{
	Kern *kn, *o, *f;
	ulong t, oldest;
	int i, j;

	o = gt.kern;
	oldest = ~0;
	for(kn = gt.kern; kn <= gt.kern+Nkern-n; kn++){
		t = 0;
		for(i = 0; i < n; i++)
			if((f = kn[i].first) != nil && f->used > t)
				t = f->used;
		if(t < oldest){
			oldest = t;
			o = kn;
		}
	}
	for(i = 0; i < n; i++){
		if((f = o[i].first) == nil)
			continue;
		waitjob(f->seq);
		free(f->w);
		free(f->s);
		for(j = f->placed; --j >= 0;)
			memset(&f[j], 0, sizeof f[j]);
	}
	return o;
}

/* the shader for a part of p, in card memory, or nil */
static Kern*
getkern(Memprog *p, int part)
{
	Kern *kn;
	Progscalar *s;
	u32int *k, *w, *h;
	int n, nh, nk, max, nv, kil, i;

	/* what it is of: a vertex part's fields or a pixel part's constants, and the instructions */
	h = part == 0 ? p->field : p->konst;
	nh = part == 0 ? p->n[Hfield] : 4*p->n[Hconst];
	nk = Pins*(part == 0 ? p->nvert : p->npix);
	for(kn = gt.kern; kn < gt.kern+Nkern; kn++)
		if(kn->placed && kn->part == part && kn->nw == nh+nk
		&& kn->npass == p->npass && kn->nsrc == p->nsrc
		&& kn->narg == p->narg && kn->nkonst == p->n[Hconst]
		&& memcmp(kn->w, h, nh*sizeof(u32int)) == 0
		&& memcmp(kn->w+nh, p->ins[part], nk*sizeof(u32int)) == 0){
			kn->used = ++gt.tick;
			return kn;
		}
	k = nil;
	n = kil = 0;
	w = malloc((nh+nk)*sizeof(u32int));
	s = part == 0 ? _progvscalar(p, Maxuni, Maxuni) : _progscalar(p, 0, Maxuni, Nfast);
	if(s != nil && w != nil){
		max = 16*s->n + 1024;	/* words */
		i = part == 0 ? Maxvkern : Maxkern;
		if(max > (i*Kernsz-256)/4)
			max = (i*Kernsz-256)/4;
		if((k = malloc(max*sizeof(u32int))) != nil)
			if(part == 0)
				n = gcnvprog(p, s, k, max, &nv);
			else
				n = gcnprog(s, k, max, &nv, &kil);
	}
	if(n == 0){
		free(s);
		free(k);
		free(w);
		return nil;
	}
	i = (n*sizeof(u32int) + 256 + Kernsz-1)/Kernsz;
	kn = kernroom(i);
	kn->placed = i;
	while(--i >= 0)
		kn[i].first = kn;
	gcvwrite(kernplace(kn)-gc.base, k, n*sizeof(u32int));
	gt.copied = 1;		/* the card may know what was there before */
	free(k);
	kn->s = s;
	kn->nv = nv;
	kn->kil = kil;
	kn->part = part;
	kn->nw = nh+nk;
	kn->w = w;
	memmove(w, h, nh*sizeof(u32int));
	memmove(w+nh, p->ins[part], nk*sizeof(u32int));
	kn->npass = p->npass;
	kn->nsrc = p->nsrc;
	kn->narg = p->narg;
	kn->nkonst = p->n[Hconst];
	kn->used = ++gt.tick;
	return kn;
}

/* what c's vertex part takes, into t: Vtabsz bytes, which are at a on the card, before the args */
static void
verttable(u32int *t, Call *c, uvlong a)
{
	enum { Words = 7<<12 | 4<<15 | 7<<9 | 6<<6 | 5<<3 | 4 };

	t[0] = c->va;
	t[1] = c->vt->p->vsize<<16 | c->va>>32 & 0xffff;
	t[2] = c->nv;
	t[3] = Words;
	a += Vtabsz;
	t[4] = a;
	t[5] = 16<<16 | a>>32 & 0xffff;
	t[6] = c->vt->p->narg/4;
	t[7] = Words;
	memmove(t+8, c->place, sizeof c->place);
	t[11] = 0;
	memmove(t+16, c->vuni, sizeof c->vuni);
}

/*
 * The n vertices at g, or those c->vt names, drawn as c says: 0, or -1
 * if the engine stopped.
 */
static int
drawv(Call *c, float *g, int n)
{
	static u32int tab[(Ptabsz+Vtabsz)/4];
	uvlong a, v;
	int i, o[4], kill, face, tabsz, vsize, rest, np;
	Kern *kn, *vk;

	kn = c->kern;
	tabsz = kn != nil ? Ptabsz : Tabsz;
	vsize = c->m.nf*sizeof(float);
	vk = c->vert;
	if(vk != nil){		/* its args are where the vertices would be */
		g = (float*)c->vt->arg;
		rest = c->vt->p->narg*sizeof(float);
		tabsz += Vtabsz;
	}else
		rest = n*vsize;
	if((a = slotroom(tabsz + rest)) == 0 || room(Drawroom) < 0)
		return -1;
	memset(tab, 0, tabsz);
	for(i = 0; i < c->nt; i++)
		texture(tab+Gdesc*i, c, i);
	if(kn != nil)
		memmove(tab+Gdesc*Maxsrc, c->uni, sizeof c->uni);
	else
		for(i = 0; i < nelem(c->k); i++)
			tab[36+i] = fu(c->k[i]);
	if(vk != nil)
		verttable(tab + Ptabsz/4, c, gc.base + a+Ptabsz);
	gcvwrite(a, tab, tabsz);
	if(rest > 0)
		gcvwrite(a+tabsz, g, rest);

	openjob();
	if(!gt.set)
		common();
	a += gc.base;
	ctx(0x28250, 1U<<31 | c->dr.min.y<<16 | c->dr.min.x);	/* PA_SC_VPORT_SCISSOR_0_TL, _BR */
	ctx(0x28254, c->dr.max.y<<16 | c->dr.max.x);
	if(c->zonly){
		ctx(0x28c70, 0);
		ctx(0x28238, 0);		/* CB_TARGET_MASK */
		ctx(0x28780, 0);
	}else{
		byteorder(c->cchan, o);
		ctx(0x28c60, c->ca>>8);		/* CB_COLOR0_BASE */
		ctx(0x28c64, c->cpitch/8-1);	/* _PITCH, _SLICE, _VIEW */
		ctx(0x28c68, c->cpitch*(Maxside/64)-1);
		ctx(0x28c6c, 0);
		if(c->cchan == ABGR64)
			ctx(0x28c70, 0x60730);	/* _INFO: 16:16:16:16, float, 0 times any is 0 */
		else	/* 8:8:8:8, unorm, clamped; the bytes R first, B, or A */
			ctx(0x28c70, 0x28028 | (o[0] == 0 ? 0 : o[0] == 2 ? 1 : 2)<<11);
		ctx(0x28c74, 8<<5 | 8);		/* _ATTRIB: linear */
		ctx(0x28c7c, c->ca>>8);		/* _CMASK, _FMASK: unused */
		ctx(0x28c80, 0);
		ctx(0x28c84, c->ca>>8);
		ctx(0x28c88, c->cpitch*(Maxside/64)-1);
		ctx(0x28238, 0xf);
		ctx(0x28780, c->op == SoverD && c->opaque ? 0 : blend(c->op, o[3] >= 0));
	}
	/* the discard rule (§4): only depth can tell; a program says itself what it drops */
	kill = c->op == SoverD && !c->opaque && c->z != nil && (c->mode & Zwrite || c->stencil != nil);
	if(kn != nil)
		kill = kn->kil;
	if(c->z != nil){
		i = c->z->pitch/c->z->bpp;
		ctx(0x2803c, 1);		/* DB_DEPTH_INFO */
		ctx(0x28040, 1U<<31 | 4<<20 | (c->z->bpp == 2 ? 1 : 2));	/* DB_Z_INFO: 16 or 24 bits, 1D tiles */
		v = gc.base + c->z->a;
		ctx(0x28048, v>>8);		/* where it is read, and written; and its stencil */
		ctx(0x28050, v>>8);
		v += c->z->stencil;
		ctx(0x2804c, v>>8);
		ctx(0x28054, v>>8);
		ctx(0x28044, c->z->stencil != 0 ? 4<<20 | 1 : 0);	/* DB_STENCIL_INFO: 8 bits, tiles alike */
		ctx(0x28058, (c->z->h/8-1)<<11 | i/8-1);
		ctx(0x2805c, i*c->z->h/64-1);
		/* DB_DEPTH_CONTROL: Zless 1, Zequal 2, Zgreater 4 are the chip's too */
		i = (c->mode & Zfuncmask)<<4 | ((c->mode & Zwrite) != 0)<<2 | 1<<1;
		if(c->stencil != nil)
			i |= stencil(c->stencil);
		ctx(0x28800, i);
	}else{
		ctx(0x28040, 0);
		ctx(0x28044, 0);
		ctx(0x28800, 0);
	}
	ctx(0x2880c, kill<<6 | 1<<4);	/* DB_SHADER_CONTROL: test before the shader, and write after a kill */

	/* PA_CL_CLIP_CNTL, PA_SU_SC_MODE_CNTL, PA_CL_VTE_CNTL */
	face = 2<<8 | 2<<5 | ((c->mode & Gcw) != 0)<<2;		/* which side is the front */
	if(vk != nil){
		ctx(0x28810, 1<<24 | 1<<19);	/* clipped, z from 0 */
		i = c->mode & Cullmask;
		ctx(0x28814, face | (i == Noback)<<1 | (i == Nofront)<<0);
		ctx(0x28818, 1<<10 | 0x3f);	/* divided by w, and moved: */
		ctx(0x2843c, fu(Vscale));	/* PA_CL_VPORT_XSCALE, _XOFFSET, _YSCALE... */
		ctx(0x28440, fu(Vmid));
		ctx(0x28444, fu(Vscale));
		ctx(0x28448, fu(Vmid));
		ctx(0x2844c, fu(4294967296.0*c->m.zs));
		ctx(0x28450, fu(c->m.zb));
	}else{
		ctx(0x28810, 1<<24 | 1<<16);	/* not clipped, */
		ctx(0x28814, face);
		ctx(0x28818, 3<<8);		/* x y z as they are, w is 1/w */
	}

	/*
	 * SPI_VS_OUT_CONFIG and SPI_PS_IN_CONTROL: the parameters passed on.
	 * SPI_PS_INPUT_ENA, _ADDR: centres in perspective, and linear for c.
	 */
	np = kn != nil ? c->m.npass : 2;
	ctx(0x286c4, (np > 0 ? np-1 : 0)<<1);
	ctx(0x286d8, np);
	ctx(0x286cc, 1<<1 | (kn == nil)<<5);
	ctx(0x286d0, 1<<1 | (kn == nil)<<5);

	v = gc.base + gt.code;
	i = 16;
	if(kn != nil){
		v += Passvs + np*Passvssz;
		i = 4 + 4*(1+np);
	}
	if(vk != nil){
		v = kernplace(vk);
		i = vk->nv+3 & ~3;
	}
	sh(0xb120, v>>8);		/* SPI_SHADER_PGM_LO_VS, _HI, _RSRC1, _RSRC2 */
	sh(0xb124, v>>40);
	sh(0xb128, 1<<21 | 0xc0<<12 | (vk != nil ? 11 : 0)<<6 | i/4-1);	/* i vector, 8 or 96 scalar registers */
	sh(0xb12c, (vk != nil ? 5 : 4)<<1);	/* words of ours */
	if(vk != nil){
		v = a + Ptabsz;
		sh(0xb130, v);
		sh(0xb134, v>>32);
		sh(0xb138, v+64);
		sh(0xb13c, v+64>>32);
		sh(0xb140, c->ia != 0 ? c->vt->base : c->vt->base + c->vt->first);
	}else{
		v = a + tabsz;
		sh(0xb130, v);		/* the vertex buffer */
		sh(0xb134, vsize<<16 | v>>32 & 0xffff);
		sh(0xb138, n);
		sh(0xb13c, 7<<12 | 4<<15 | 7<<9 | 6<<6 | 5<<3 | 4);
	}
	v = gc.base + gt.code + gt.shoff[c->shader + (kill ? Skill : 0)];
	if(kn != nil)
		v = kernplace(kn);
	sh(0xb020, v>>8);		/* SPI_SHADER_PGM_LO_PS, _HI, _RSRC1, _RSRC2 */
	sh(0xb024, v>>40);
	if(kn != nil)
		sh(0xb028, 1<<21 | 0xc0<<12 | 11<<6 | (kn->nv+3)/4-1);	/* 96 scalar */
	else
		sh(0xb028, 1<<21 | 0xc0<<12 | 8<<6 | 5);	/* 24 vector, 72 scalar */
	sh(0xb02c, (kn != nil ? 4 : 2)<<1);
	sh(0xb030, a);
	sh(0xb034, a>>32);
	if(kn != nil){
		v = a + Gdesc*Maxsrc*4;
		sh(0xb038, v);
		sh(0xb03c, v>>32);
	}
	if(vk != nil && c->ia != 0){
		v = c->ia + 2*(uvlong)c->vt->first;
		gcemit(PKT(Pindextype, 1));
		gcemit(0);			/* of 16 bits */
		gcemit(PKT(Pdrawindex, 5));
		gcemit(n);
		gcemit(v);
		gcemit(v>>32);
		gcemit(n);
		gcemit(0);
	}else{
		gcemit(PKT(Pdrawauto, 2));
		gcemit(n);
		gcemit(2);
	}
	return 0;
}

/* the images c uses, brought up to date, before the first draw of a call */
static int
bring(Img **v, int n)
{
	int i, stale;

	for(i = 0; i < n; i++)
		if(v[i] != nil && gpuuse(v[i]) < 0)
			return -1;
	if(room(Drawroom) < 0)
		return -1;
	/* v[0] and v[1] are drawn on, the rest read: what was drawn there must be in memory */
	stale = gt.copied;
	for(i = 2; i < n; i++)
		if(v[i] != nil && (long)(v[i]->drew - gt.synced) > 0)
			stale = 1;
	if(stale){
		openjob();
		sync();
	}
	gt.op++;
	for(i = 0; i < n; i++)
		if(v[i] != nil)
			use(v[i]);
	return 0;
}

/* a call of p->n vertices whose images are v, the target's and depth's first */
static int
drawcall(Call *c, Memtriparam *p, Img **v, int nv)
{
	float *g;
	int i, k, n, max;

	c->m.nf = c->kern != nil ? 4 + 4*c->m.npass : Vfloats;
	i = (p->n/3)*3*(Maxclip-2)*c->m.nf;
	if(gt.ngv < i){
		g = malloc((i + 4*Maxclip*c->m.nf)*sizeof(float));
		if(g == nil)
			return -1;
		free(gt.gv);
		gt.gv = g;
		gt.ngv = i;
	}
	/*
	 * Depth with the biased mapping (draw3d arith/t420 §3.2): for 16
	 * bits (z·2⁻¹⁶ − ½)/(2¹⁶ − 1), so that the hardware's rounding of
	 * f·(2¹⁶ − 1) is z>>16, memdraw's truncation; 24 bits alike.
	 */
	c->m.zs = c->m.zb = 0;
	if(c->z != nil && c->z->bpp == 2){
		c->m.zs = 1.0/65536/65535;
		c->m.zb = -0.5/65535;
	}else if(c->z != nil){
		c->m.zs = 1.0/256/16777215;
		c->m.zb = -0.5/16777215;
	}
	if(c->vert != nil){
		if(bring(v, nv) < 0 || drawv(c, nil, c->vt->n) < 0)
			return -1;
		c->vert->seq = c->kern->seq = thisjob();
		n = c->vt->n;
		goto done;
	}
	n = 0;
	for(i = 0; i+3 <= p->n; i += 3)
		n += tri(&c->m, &p->v[i], p->uv2 != nil ? &p->uv2[i] : nil,
			p->code != nil ? p->pass + i*4*p->code->npass : nil, p->mode, gt.gv + n*c->m.nf);
	if(n == 0)
		return 0;
	if(bring(v, nv) < 0)
		return -1;
	for(i = 0; i < n; i += k){
		k = n - i;
		max = (Slotsz-Ptabsz)/(c->m.nf*sizeof(float))/3*3;
		if(k > max)
			k = max;
		if(drawv(c, gt.gv + i*c->m.nf, k) < 0)
			return -1;
		/* a new slot is a new job */
		use(v[0]);
		if(c->kern != nil)
			c->kern->seq = thisjob();
	}
done:
	for(i = c->vert == nil; i < nv; i++)
		if(v[i] != nil)
			use(v[i]);
	gckick();
	gt.kicked = fastticks(nil);
	return n;
}

static int	start(void);

static int
isdepth(Memimage *m)
{
	return m->flags & Fbuf && !isfloatchan(m->chan);
}

/*
 * c's sources and shader for p's program. A texture without alpha
 * answers alpha 1 past an edge, not 0; around a depth buffer w is 1.
 */
static int
setcode(Call *c, Memtriparam *p, Memimage **im, Memmips **mip)
{
	float s[Maxsrc][4];
	Memimage *m;
	int i;

	for(i = 0; i < c->nt; i++){
		m = im[i];
		if((c->t[i].how & (Gclampu|Gclampv)) != (Gclampu|Gclampv)
		&& ((m->flags & Frepl) == 0 && (m->flags & (Falpha|Fbuf)) == 0
			|| (m->flags & Frepl) != 0 && mip[i] == nil && !rectinrect(Rect(-Far, -Far, Far, Far), m->clipr)))
			return gpuleft("src");
		if(mip[i] == nil && !rectinrect(m->r, m->clipr))
			return gpuleft("src");
		s[i][0] = -m->r.min.x;
		s[i][1] = -m->r.min.y;
		s[i][2] = 1.0/Dx(m->r);
		s[i][3] = 1.0/Dy(m->r);
		c->t[i].wrapu = (m->flags & Frepl) != 0 && !(c->t[i].how & Gclampu);
		c->t[i].wrapv = (m->flags & Frepl) != 0 && !(c->t[i].how & Gclampv);
	}
	if((c->kern = getkern(p->code, 1)) == nil)
		return gpuleft("program");
	for(i = 0; i < c->kern->s->nuni; i++)
		c->uni[i] = _progunival(p->code, c->kern->s, i, s, p->arg);
	c->m.prog = 1;
	c->m.npass = p->code->npass;
	return 1;
}

/* and the shader for the vertex part of p's */
static int
setvert(Call *c, Memtriparam *p)
{
	Memprogtris *t;
	uvlong n;
	int i;

	t = p->verts;
	if(t->p->vtex)
		return gpuleft("program");
	n = (uvlong)t->nv*t->p->vsize;
	if(t->vb == nil || t->i != nil && t->ib == nil || n >= 1<<30 || t->n > 1<<30
	|| t->p->vsize >= 1<<14 || Ptabsz + Vtabsz + t->p->narg*4 > Slotsz)
		return gpuleft("size");
	for(i = 0; i < t->p->n[Hfield]; i++)
		if((t->p->field[i] & 0xFFFF) + 16 > 1<<12)	/* what a load can reach */
			return gpuleft("program");
	if((c->vert = getkern(t->p, 0)) == nil)
		return gpuleft("program");
	c->vt = t;
	c->nv = t->nv;
	for(i = 0; i < c->vert->s->nuni; i++)
		c->vuni[i] = _progunival(t->p, c->vert->s, i, nil, t->arg);
	return 1;
}

/*
 * p's triangles into p->dst, clipped to r; the depth of dst pixel q
 * is at q+zoff in p->zbuf. 0 leaves the call to memdraw.
 */
int
gcntri(Memtriparam *p, Rectangle r, Point zoff)
{
	static Call c;
	Memimage *dst, *zb, *src, *im[Maxsrc];
	Memmips *mm, *mip[Maxsrc];
	Memprog *code;
	Img *v[4+Maxsrc], *t;
	Rectangle b;
	int i, n, plain, nim, left, kind, o[4];

	dst = p->dst;
	zb = p->zbuf;
	src = p->src;
	code = p->code;
	if(p->verts != nil && code == nil)
		return gpuleft("program");
	if(src != nil && code == nil && src->flags&Fbuf || zb != nil && !(zb->flags&Fbuf))
		return gpuleft("dst");
	if(dst->depth != 32 && dst->chan != ABGR64 || !byteorder(dst->chan, o))
		return gpuleft("dst");
	if(p->op < 0 || p->op >= Ndrawop)
		return gpuleft("drawop");
	im[0] = src;
	mip[0] = p->mip;
	nim = code != nil ? code->nsrc : 1+p->nmore;
	if(nim > Maxsrc || code != nil && code->npass > Maxpass)
		return gpuleft("program");
	for(i = 1; i < nim; i++){
		im[i] = p->more[i-1].i;
		mip[i] = p->more[i-1].mip;
	}
	for(i = 0; i < nim; i++)
		if(im[i]->data == dst->data)
			return gpuleft("dst");	/* read while drawn: memdraw's order */
	if(!rectclip(&r, p->r) || !rectclip(&r, dst->r))
		return 1;
	if(Dx(dst->r) > Maxside || Dy(dst->r) > Maxside)
		return gpuleft("size");
	memset(&c, 0, sizeof c);
	c.op = p->op;
	c.mode = p->mode;
	c.zonly = p->op == D;
	c.cchan = dst->chan;

	/* the source: a plain colour, or a texture the sampler can read (§5.3) */
	plain = code == nil && p->prog == 0 && (src->flags & (Frepl|Fsimple)) == (Frepl|Fsimple);
	c.t[0].how = p->mode;
	if(code != nil){
		for(i = 1; i < nim; i++)
			c.t[i].how = p->more[i-1].how;
	}else if(!settex(&c.m.t[0], src, p->sp, p->mode & (Gsmooth|Gclampu|Gclampv), reach(p, 0, p->sp)))
		return gpuleft("src");
	if(plain){
		memsync(src, src->r, Mread);
		c.m.srgba = _imgtorgba(src, _pixelbits(src, src->r.min));
		if(c.m.srgba == 0 && p->op == SoverD)
			return 1;	/* every fragment 0, discarded */
		c.shader = Sflat;
		nim = 0;
	}else if(code == nil){
		c.m.tex = 1;
		c.shader = Stex;
	}
	switch(p->prog){
	case Pmul:
		c.m.tex = 2;
		c.shader = Smul;
		c.t[1].how = p->more[0].how;
		if(!settex(&c.m.t[1], im[1], p->more[0].sp, p->more[0].how, reach(p, 1, p->more[0].sp)))
			return gpuleft("src");
		break;
	case Pyuv:
		/* one u, v for all three, 0 to 1 over the luma plane */
		c.shader = Syuv;
		c.t[1].how = p->more[0].how;
		c.t[2].how = p->more[1].how;
		n = ((p->mode&Gsmooth) != 0) + ((p->more[0].how&Gsmooth) != 0)
			+ ((p->more[1].how&Gsmooth) != 0);
		c.m.t[0].mixed = n == 1 || n == 2;
		for(i = 0; i < 3; i++)
			if((im[i]->flags & Frepl) != 0 || !rectinrect(im[i]->r, im[i]->clipr))
				return gpuleft("src");
		for(i = 0; i < 12; i++){
			if((p->arg[i]>>23 & 0xFF) > 127+20)
				return gpuleft("program");	/* floats would not do */
			c.k[i] = uf(p->arg[i])*(i%4 == 3 ? 1.0/255 : 1);
		}
		c.k[12] = c.k[13] = 1;
		if(Dx(im[1]->r) != Dx(src->r))
			c.k[12] = Dx(src->r)*0.5/Dx(im[1]->r);
		if(Dy(im[1]->r) != Dy(src->r))
			c.k[13] = Dy(src->r)*0.5/Dy(im[1]->r);
		break;
	}
	c.nt = nim;
	for(i = 0; i < nim; i++){
		if(!isdepth(im[i]) && !byteorder(im[i]->chan, o))
			return gpuleft("src");
		if(Dx(im[i]->r) > Maxside || Dy(im[i]->r) > Maxside)
			return gpuleft("size");
		/* past an edge, a texture without alpha answers alpha 1, not 0 */
		if(code == nil && p->prog != Pyuv && (p->op != S || dst->chan != XRGB32 && dst->chan != XBGR32)
		&& !(im[i]->flags&Falpha) && _memtripast(p, i))
			return gpuleft("src");
	}
	if(!start())
		return gpuleft("engine");
	if(code != nil && !setcode(&c, p, im, mip) || p->verts != nil && !setvert(&c, p))
		return 0;
	gpuleft("memory");	/* unless it says otherwise */

	/* the images on the card */
	memset(v, 0, sizeof v);
	if((v[0] = getimg(dst, Krows, 0, nil)) == nil)
		goto no;
	c.m.o = v[0]->r.min;
	if(zb != nil){
		if(zb->chan != Z16 && zb->chan != Z24X8 && zb->chan != Z24S8 && zb->chan != ZAUTO
		|| Dx(zb->r) > Maxside-64 || Dy(zb->r) > Maxside){
			gpuleft("depth");
			goto no;
		}
		/*
		 * Depth and colour share a frame, and colour can only start
		 * on 64 pixels: so depth starts with as many as are missing.
		 */
		c.m.o = subpt(zb->r.min, zoff);
		left = c.m.o.x - v[0]->r.min.x & 63;
		c.m.o.x -= left;
		if((v[1] = getimg(zb, Kdepth, left, nil)) == nil)
			goto no;
		c.z = v[1];
		if(c.z->stencil != 0)
			c.stencil = p->stencil;
		b = rectsubpt(zb->r, zoff);
		if(!rectclip(&r, b)){
			unuse();
			return 1;
		}
	}
	c.cpitch = v[0]->pitch/v[0]->bpp;
	c.ca = gc.base + v[0]->a + (c.m.o.y - v[0]->r.min.y)*(vlong)v[0]->pitch
		+ (vlong)(c.m.o.x - v[0]->r.min.x)*v[0]->bpp;
	for(i = 0; i < nim; i++){
		mm = mip[i];
		kind = isdepth(im[i]) ? Kdepth : Krows;
		if(mm != nil)
			t = getimg(mm->i, Kmips, 0, mm);
		else
			t = getimg(im[i], kind, 0, nil);
		if(t == nil)
			goto no;
		if(mm == nil && !eqrect(t->r, im[i]->r)){
			/* part of what is kept: a texture starts where its image does */
			for(n = 0; n < 2+i; n++)
				if(t == v[n])
					goto no;
			evict(t);
			if((t = getimg(im[i], kind, 0, nil)) == nil)
				goto no;
		}
		v[2+i] = t;
		c.t[i].a = gc.base + t->a;
		c.t[i].chan = mm != nil ? mm->i->chan : im[i]->chan;
		c.t[i].w = Dx(im[i]->r);
		c.t[i].h = Dy(im[i]->r);
		c.t[i].pitch = t->pitch/t->bpp;
		c.t[i].lod = mm != nil ? mm->n : 0;
		if(code != nil)
			continue;
		c.t[i].wrapu = p->prog != Pyuv && c.m.t[i].wrapu;
		c.t[i].wrapv = p->prog != Pyuv && c.m.t[i].wrapv;
	}
	if(p->verts != nil){
		if((t = getimg(p->verts->vb, Kbytes, 0, nil)) == nil)
			goto no;
		v[2+nim] = t;
		c.va = gc.base + t->a;
		if(p->verts->i != nil){
			if((t = getimg(p->verts->ib, Kbytes, 0, nil)) == nil)
				goto no;
			v[3+nim] = t;
			c.ia = gc.base + t->a;
		}
		c.place[0] = p->o.x - c.m.o.x - Vmid;
		c.place[1] = p->o.y - c.m.o.y - Vmid;
		c.place[2] = 1.0/Vscale;
	}
	c.dr = rectsubpt(r, c.m.o);
	c.m.clip = insetrect(c.dr, -Margin);

	c.m.flat = 1;
	for(i = 0; i+3 <= p->n; i += 3)
		if(p->v[i].c != p->v[i+1].c || p->v[i].c != p->v[i+2].c){
			c.m.flat = 0;
			break;
		}
	/* an opaque source and opaque c: no blending, no read of dst */
	c.opaque = code == nil && plain && (c.m.srgba & 0xFF) == 0xFF || p->prog == Pyuv;
	for(i = 0; c.opaque && i < p->n; i++)
		if((p->v[i].c & 0xFF) != 0xFF)
			c.opaque = 0;

	n = drawcall(&c, p, v, nelem(v));
	if(n < 0)
		goto no;
	if(n > 0){
		gpudrew(v[0], r);
		if(v[1] != nil && (p->mode & Zwrite || c.stencil != nil))
			gpudrew(v[1], v[1]->r);
	}
	unuse();
	return 1;
no:
	unuse();
	return 0;
}

/* r of dst as two triangles, src's pixel at sp first */
static int
quad(Memimage *dst, Rectangle r, Memimage *src, Point sp, int op)
{
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };
	Memtriparam t;
	Vertex v[6];
	int i;

	memset(v, 0, sizeof v);
	for(i = 0; i < 6; i++){
		v[i].xy.x = (corner[i] & 1 ? r.max.x : r.min.x) << 4;
		v[i].xy.y = (corner[i] & 2 ? r.max.y : r.min.y) << 4;
		v[i].uv.x = (corner[i] & 1 ? Dx(r) : 0) << 16;
		v[i].uv.y = (corner[i] & 2 ? Dy(r) : 0) << 16;
		v[i].q = ~0;
		v[i].c = ~0;
	}
	memset(&t, 0, sizeof t);
	t.dst = dst;
	t.src = src;
	t.sp = sp;
	t.v = v;
	t.n = 6;
	t.op = op;
	t.r = r;
	t.mode = Zalways;
	return gcntri(&t, r, ZP);
}

/*
 * gpudraw: where the card has the newer pixels, or they are many, a
 * whole depth buffer cleared, a fill, and a copy from one image to
 * another. 0 leaves it to memdraw.
 */
int
gcndraw(Memdrawparam *par)
{
	Memimage *dst, *src;
	Img *d, *s;
	u32int v;

	if(!gc.on)
		return 0;
	dst = par->dst;
	src = par->src;
	d = dst->data->hw;
	s = src->data->hw;
	if(d == nil && s == nil)
		return 0;
	if((par->state & Fullmask) != Fullmask)
		return 0;
	if(d != nil && d->kind == Kdepth){
		if(par->op != S || !(par->state & Simplesrc) || src->chan != dst->chan
		|| dst->zero != d->zero || dst->width != d->width || !eqrect(par->r, d->r))
			return 0;
		v = par->sval;
		v = d->bpp == 2 ? v&0xFFFF | v<<16 : v>>8;
		if(room(Drawroom) < 0)
			return 0;
		if(gt.synced != gt.op)
			sync();
		gcfill(gc.base + d->a, v, d->pitch*d->h);
		if(d->stencil != 0)
			gcfill(gc.base + d->a + d->stencil, (par->sval & 0xFF)*0x01010101, d->pitch/d->bpp*d->h);
		gt.copied = 1;
		use(d);
		gckick();
		gt.kicked = fastticks(nil);
		d->cpu = ZR;
		d->gpu = d->r;
		return 1;
	}
	if((dst->flags|src->flags) & Fbuf || dst->depth != 32)
		return 0;
	if(par->op != S && par->op != SoverD)
		return 0;
	if(par->state & Simplesrc){
		if(d == nil || empty(meet(par->r, d->gpu)) && Dx(par->r)*Dy(par->r) < 256*256)
			return 0;
		if((src->flags & (Frepl|Fsimple)) != (Frepl|Fsimple))
			return 0;
		return quad(dst, par->r, src, src->r.min, par->op);
	}
	if((src->flags & Frepl) != 0 || src->depth != 32 || src->data == dst->data
	|| (s == nil || empty(meet(par->sr, s->gpu)))
	&& (d == nil || empty(meet(par->r, d->gpu)) || Dx(par->r)*Dy(par->r) < 64*64))
		return 0;
	return quad(dst, par->r, src, par->sr.min, par->op);
}

/*
 * r of the screen m, whose pixels are shown from card address a on,
 * pitch bytes a row: 1 if the card copied them there. Otherwise the CPU
 * may, once this returns.
 */
int
gcnflush(Memimage *m, Rectangle r, uvlong a, int pitch)
{
	static Call c;
	static Point uv[6];
	Memtriparam p;
	Vertex vx[6];
	Img *v[3];
	int i, x, y;

	if(!gc.on)
		return 0;
	v[2] = m->data->hw;
	r = meet(r, m->r);
	if(v[2] == nil || v[2]->kind != Krows || empty(meet(r, v[2]->gpu))
	|| m->zero != v[2]->zero || m->width != v[2]->width
	|| (a & 255) != 0 || (pitch & 255) != 0 || (v[2]->r.min.x|v[2]->r.min.y) != 0){
		waitjob(gt.flushseq);
		return 0;
	}
	memset(&c, 0, sizeof c);
	memset(&p, 0, sizeof p);
	memset(vx, 0, sizeof vx);
	for(i = 0; i < 6; i++){
		x = i == 1 || i == 4 || i == 5 ? r.max.x : r.min.x;
		y = i == 2 || i == 3 || i == 5 ? r.max.y : r.min.y;
		vx[i].xy = Pt(x<<4, y<<4);
		vx[i].uv = Pt(x<<16, y<<16);
		vx[i].q = ~0;
		vx[i].c = ~0;
	}
	p.v = vx;
	p.n = 6;
	p.mode = Zalways;
	c.op = S;
	c.mode = Zalways;
	c.shader = Stex;
	c.ca = a;
	c.cpitch = pitch/4;
	c.cchan = m->chan;
	c.dr = r;
	c.nt = 1;
	c.t[0].a = gc.base + v[2]->a;
	c.t[0].chan = m->chan;
	c.t[0].w = Dx(v[2]->r);
	c.t[0].h = Dy(v[2]->r);
	c.t[0].pitch = v[2]->pitch/4;
	c.m.tex = 1;
	c.m.flat = 1;
	c.m.clip = insetrect(r, -Margin);
	c.m.t[0].nearest = 1;
	c.m.t[0].tw = c.t[0].w;
	c.m.t[0].th = c.t[0].h;
	c.m.t[0].itw = 1.0/c.t[0].w;
	c.m.t[0].ith = 1.0/c.t[0].h;
	v[0] = v[2];	/* no target of ours: only its job is noted */
	v[1] = nil;
	if(drawcall(&c, &p, v, 3) < 0)
		return 0;
	gt.flushseq = thisjob();
	/* on the screen now, not when the next call comes */
	endjob();
	return 1;
}

/* every job done: before the CPU looks at what the card may still draw */
void
gcnidle(void)
{
	endjob();
	waitjob(gc.seq);
}

/* once the engine runs, gc.lo to gc.hi being free for it and images */
static int
start(void)
{
	static struct {
		u32int	*w;
		ulong	n;
	} code[Nshader] = {
		shpsflat, sizeof shpsflat,
		shpstex, sizeof shpstex,
		shpsmul, sizeof shpsmul,
		shpsyuv, sizeof shpsyuv,
		shpsflatk, sizeof shpsflatk,
		shpstexk, sizeof shpstexk,
		shpsmulk, sizeof shpsmulk,
		shpsyuvk, sizeof shpsyuvk,
	};
	u32int vs[Passvssz/4];
	ulong a;
	int i;

	if(!gc.on && !gcnon())
		return 0;
	if(gt.set)
		return 1;
	gt.code = gc.work;
	gt.slots = gc.work + Codesz;
	gt.lo = gt.slots + Nslot*Slotsz;
	gt.hi = gc.size;
	gcvwrite(gt.code, shvs, sizeof shvs);
	a = 256;
	for(i = 0; i < nelem(code); i++){
		gt.shoff[i] = a;
		gcvwrite(gt.code + a, code[i].w, code[i].n);
		a += code[i].n + 64+255 & ~255;	/* the chip reads ahead */
	}
	for(i = 0; i <= Maxpass; i++)
		gcvwrite(gt.code + Passvs + i*Passvssz, vs, gcnpassvs(i, vs)*sizeof(u32int));
	for(i = 0; i < Nkern; i++){
		free(gt.kern[i].w);
		free(gt.kern[i].s);
	}
	memset(gt.kern, 0, sizeof gt.kern);
	memsynchook = gcnsync;
	memfreehook = gcnfreed;
	return 1;
}
