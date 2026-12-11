/*
 * At the first 'T': check virgl's coverage and depth test against
 * memdraw and time both (a frame: clears on the CPU, then triangles),
 * and use virgl only if it draws the same and is faster.
 * *virgl=0 or *virgl=1 in plan9.ini locks the choice.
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

enum {
	Tile = 32,
	Ntile = 8,	/* a side */
	Side = Tile*Ntile,
	Nt = 3*Ntile*Ntile,
	Ntime = 2000,	/* triangles in the timed scene */
	Ndepth = 32,	/* triangles in the depth test */
	Tside = 512,
};

int	virgltri(Memtriparam*, Rectangle, Point);
extern int (*gputri)(Memtriparam*, Rectangle, Point);

static ulong seed = 2463534242UL;

static ulong
rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

static vlong
area(Vertex *a, Vertex *b, Vertex *c)
{
	return ((vlong)b->xy.x - a->xy.x)*((vlong)c->xy.y - a->xy.y)
		- ((vlong)b->xy.y - a->xy.y)*((vlong)c->xy.x - a->xy.x);
}

/* a vertex on a pixel centre or between two, in tile t */
static void
halfpix(Vertex *v, int t)
{
	memset(v, 0, sizeof *v);
	v->xy.x = 16*((t%Ntile)*Tile + 2) + 8*(rnd()%57);
	v->xy.y = 16*((t/Ntile)*Tile + 2) + 8*(rnd()%57);
	v->q = ~0;
	v->c = ~0;
}

/* draw on the GPU (gpu) or with memdraw; 0 if the GPU refused */
static int
tridraw(int gpu, Memimage *dst, Memimage *zb, Memimage *src, Vertex *v, int n, ulong mode)
{
	Memtriparam p;
	Point zoff;

	p.dst = dst;
	p.zbuf = zb;
	p.src = src;
	p.sp = ZP;
	p.v = v;
	p.n = n;
	p.mode = mode;
	p.op = SoverD;
	if(memtriarea(dst, v, n, &p.r) == 0)
		return 1;
	zoff = ZP;
	if(zb != nil)
		zoff = subpt(zb->r.min, dst->r.min);
	if(gpu)
		return virgltri(&p, p.r, zoff);
	memtridraw(&p, p.r, zoff);	/* gputri is nil here */
	return 1;
}

static int
covered(Memimage *m, int x, int y)
{
	return *(u32int*)byteaddr(m, Pt(x, y)) != 0;
}

/*
 * Pairs of triangles sharing an edge, vertices on half pixels:
 * the GPU must cover each pixel as often as memdraw, except that a
 * centre on an edge may go to the other triangle of the pair
 * (§5.5). Returns gaps or double hits, and counts the ties.
 */
static int
coverage(Memimage *src, int *ntie)
{
	static Vertex t1[Nt], t2[Nt];
	Memimage *m[4];
	Vertex *v;
	int i, k, x, y, gn, rn, bad;

	for(i=0; i<Ntile*Ntile; i++){
		v = &t1[3*i];
		do
			for(k=0; k<3; k++)
				halfpix(&v[k], i);
		while(area(&v[0], &v[1], &v[2]) == 0);
		t2[3*i] = v[1];
		t2[3*i+1] = v[0];
		do
			halfpix(&t2[3*i+2], i);
		while(area(&v[0], &v[1], &t2[3*i+2]) == 0
			|| (area(&v[0], &v[1], &t2[3*i+2]) > 0) == (area(&v[0], &v[1], &v[2]) > 0));
	}
	bad = -1;
	for(i=0; i<4; i++)
		m[i] = allocmemimage(Rect(0, 0, Side, Side), XRGB32);
	if(m[0] == nil || m[1] == nil || m[2] == nil || m[3] == nil)
		goto out;
	for(i=0; i<4; i++)
		memfillcolor(m[i], DBlack);
	if(!tridraw(1, m[0], nil, src, t1, Nt, 0) || !tridraw(1, m[1], nil, src, t2, Nt, 0))
		goto out;
	tridraw(0, m[2], nil, src, t1, Nt, 0);
	tridraw(0, m[3], nil, src, t2, Nt, 0);
	for(i=0; i<2; i++)
		memsync(m[i], m[i]->r, Mread);
	bad = 0;
	*ntie = 0;
	for(y=0; y<Side; y++)
	for(x=0; x<Side; x++){
		gn = covered(m[0], x, y) + covered(m[1], x, y);
		rn = covered(m[2], x, y) + covered(m[3], x, y);
		if(gn > 1 || gn != rn && gn == 0)
			bad++;
		else if(gn != rn || covered(m[0], x, y) != covered(m[2], x, y))
			(*ntie)++;
	}
out:
	for(i=0; i<4; i++)
		if(m[i] != nil)
			freememimage(m[i]);
	return bad;
}

/*
 * Overlapping triangles, each of one colour and one depth, every
 * depth different and far apart: with each depth format the GPU
 * must keep the same faces as memdraw. Returns the format that
 * fails, or nil.
 */
static char*
depth(Memimage *src)
{
	static ulong fmt[] = {Z16, Z24X8, ZAUTO};
	static char *name[] = {
		"depth in Z16 differs from memdraw",
		"depth in Z24X8 differs from memdraw",
		"depth in ZAUTO differs from memdraw",
	};
	static Vertex tv[3*Ndepth];
	Memimage *m[2], *z[2];
	Vertex *v;
	char *bad;
	int i, k, f, n, lev[Ndepth];
	u32int c;

	for(i=0; i<Ndepth; i++)
		lev[i] = i;
	for(i=Ndepth-1; i>0; i--){
		k = rnd()%(i+1);
		f = lev[i];
		lev[i] = lev[k];
		lev[k] = f;
	}
	for(i=0; i<Ndepth; i++){
		v = &tv[3*i];
		c = rnd() | 0xFF;	/* opaque */
		for(k=0; k<3; k++){
			memset(&v[k], 0, sizeof v[k]);
			v[k].xy.x = 16*(rnd()%Side);
			v[k].xy.y = 16*(rnd()%Side);
			v[k].z = (u32int)(2*lev[i]+1) << 26;
			v[k].q = ~0;
			v[k].c = c;
		}
	}
	bad = "no memory";
	m[0] = m[1] = z[0] = z[1] = nil;
	for(i=0; i<2; i++)
		m[i] = allocmemimage(Rect(0, 0, Side, Side), XRGB32);
	if(m[0] == nil || m[1] == nil)
		goto out;
	for(f=0; f<nelem(fmt); f++){
		for(i=0; i<2; i++){
			z[i] = allocmemimage(Rect(0, 0, Side, Side), fmt[f]);
			if(z[i] == nil)
				goto out;
			memfillcolor(m[i], DBlack);
			memsync(z[i], z[i]->r, Mover);
			memset(byteaddr(z[i], z[i]->r.min), 0xFF, Dy(z[i]->r)*z[i]->width*sizeof(u32int));
		}
		bad = name[f];
		if(!tridraw(1, m[0], z[0], src, tv, 3*Ndepth, Zbuf))
			goto out;
		tridraw(0, m[1], z[1], src, tv, 3*Ndepth, Zbuf);
		memsync(m[0], m[0]->r, Mread);
		n = 0;
		for(i=0; i<Side*Side; i++)
			if(*(u32int*)byteaddr(m[0], Pt(i%Side, i/Side)) != *(u32int*)byteaddr(m[1], Pt(i%Side, i/Side)))
				n++;
		if(n > Side*Side/1000)
			goto out;
		for(i=0; i<2; i++){
			freememimage(z[i]);
			z[i] = nil;
		}
	}
	bad = nil;
out:
	for(i=0; i<2; i++){
		if(m[i] != nil)
			freememimage(m[i]);
		if(z[i] != nil)
			freememimage(z[i]);
	}
	return bad;
}

/*
 * Microseconds for a frame, the best of 3: clear colour and depth
 * on the CPU, draw a textured, depth-tested scene, and wait for it
 * (reading the last pixel back waits for the host to finish drawing).
 */
static long
timed(int gpu, Memimage *dst, Memimage *zb, Memimage *src, Vertex *v)
{
	uvlong t0, t, best;
	int i;

	best = ~0ULL;
	for(i=0; i<3; i++){
		t0 = fastticks(nil);
		memfillcolor(dst, DBlack);
		memsync(zb, zb->r, Mover);
		memset(byteaddr(zb, zb->r.min), 0xFF, Dy(zb->r)*zb->width*sizeof(u32int));
		if(!tridraw(gpu, dst, zb, src, v, 3*Ntime, Zbuf|Tsmooth))
			return -1;
		memsync(dst, Rect(Tside-1, Tside-1, Tside, Tside), Mread);
		t = fastticks(nil) - t0;
		if(t < best)
			best = t;
	}
	return fastticks2us(best);
}

static int
check(void)
{
	static Vertex tv[3*Ntime];
	Memimage *src, *tsrc, *dst, *zb;
	Vertex *v;
	char *s, *zbad;
	int i, k, x, y, bad, ntie, lock;
	long g, c;

	lock = -1;
	if((s = getconf("*virgl")) != nil)
		lock = atoi(s) != 0;
	if(lock == 0){
		print("virgl: off (*virgl=0)\n");
		return 0;
	}
	src = allocmemimage(Rect(0, 0, 1, 1), RGBA32);
	tsrc = allocmemimage(Rect(0, 0, 64, 64), ARGB32);
	dst = allocmemimage(Rect(0, 0, Tside, Tside), XRGB32);
	zb = allocmemimage(Rect(0, 0, Tside, Tside), Z16);
	bad = -1;
	g = c = -1;
	ntie = 0;
	if(src == nil || tsrc == nil || dst == nil || zb == nil)
		goto out;
	src->flags |= Frepl;
	src->clipr = Rect(-0x3FFFFFFF, -0x3FFFFFFF, 0x3FFFFFFF, 0x3FFFFFFF);
	memfillcolor(src, DWhite);
	for(i=0; i<64*64; i++)
		*(u32int*)byteaddr(tsrc, Pt(i%64, i/64)) = rnd() | 0xFF000000;
	bad = coverage(src, &ntie);
	if(bad != 0)
		goto out;
	if((zbad = depth(src)) != nil){
		bad = -2;
		goto out;
	}
	/* teapot-sized triangles, up to 32 pixels across */
	for(i=0; i<Ntime; i++){
		v = &tv[3*i];
		x = rnd()%(Tside-32);
		y = rnd()%(Tside-32);
		for(k=0; k<3; k++){
			memset(&v[k], 0, sizeof v[k]);
			v[k].xy.x = 16*x + rnd()%(16*32);
			v[k].xy.y = 16*y + rnd()%(16*32);
			v[k].z = rnd();
			v[k].q = ~0 - (rnd()&0xFFFFFF);
			v[k].uv = Pt((rnd()%64)<<16, (rnd()%64)<<16);
			v[k].c = ~0;
		}
	}
	g = timed(1, dst, zb, tsrc, tv);
	c = timed(0, dst, zb, tsrc, tv);
out:
	if(src != nil)
		freememimage(src);
	if(tsrc != nil)
		freememimage(tsrc);
	if(dst != nil)
		freememimage(dst);
	if(zb != nil)
		freememimage(zb);
	if(bad != 0){
		if(bad == -2)
			print("virgl: off: %s\n", zbad);
		else
			print("virgl: off: %s\n", bad < 0 ? "not available" : "coverage has gaps");
		return 0;
	}
	k = lock == 1 || g >= 0 && g < c;
	print("virgl: coverage %s, a test frame %ldµs, memdraw %ldµs: %s%s\n",
		ntie ? "exactly one" : "exact", g, c, k ? "on" : "off",
		lock == 1 ? " (*virgl=1)" : "");
	return k;
}

static int
virglgo(Memtriparam *p, Rectangle r, Point zoff)
{
	static int on = -1;

	if(on < 0){
		gputri = nil;	/* memdraw draws the comparison */
		on = check();
		gputri = virglgo;
	}
	if(!on)
		return 0;
	return virgltri(p, r, zoff);
}

void
virglchecklink(void)
{
	gputri = virglgo;
}
