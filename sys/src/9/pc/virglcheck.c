/*
 * At the first 'T': check virgl's coverage against memdraw and time
 * both (a frame: clears on the CPU, then triangles), and use virgl
 * only if it has no gaps and is faster. At the first 'V' the same for
 * video, where the pixels must be memdraw's.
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
	Tside = 512,
};

int	virgltri(Memtriparam*, Rectangle, Point);
int	virglyuv(Memyuvparam*, Rectangle);
extern int (*gputri)(Memtriparam*, Rectangle, Point);
extern int (*gpuyuv)(Memyuvparam*, Rectangle);
extern int hwaccel;	/* devvga: echo hwaccel off >/dev/vgactl */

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

	memset(&p, 0, sizeof p);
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

/* *virgl: 0, 1, or -1 if it is not there */
static int
virglconf(void)
{
	char *s;

	if((s = getconf("*virgl")) == nil)
		return -1;
	return atoi(s) != 0;
}

static int
check(void)
{
	static Vertex tv[3*Ntime];
	Memimage *src, *tsrc, *dst, *zb;
	Vertex *v;
	int i, k, x, y, bad, ntie;
	long g, c;

	if(virglconf() == 0){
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
	if(bad < 0)
		return 0;	/* no virgl here: nothing to say */
	if(bad > 0){
		print("virgl: off: coverage has gaps\n");
		return 0;
	}
	k = virglconf() == 1 || g >= 0 && g < c;
	print("virgl: coverage %s, a test frame %ldµs, memdraw %ldµs: %s%s\n",
		ntie ? "exactly one" : "exact", g, c, k ? "on" : "off",
		virglconf() == 1 ? " (*virgl=1)" : "");
	return k;
}

/* microseconds for a frame of video, the best of 3, as timed; -1 if the GPU refused */
static long
timedyuv(int gpu, Memyuvparam *p)
{
	uvlong t0, t, best;
	int i;

	best = ~0ULL;
	for(i=0; i<3; i++){
		t0 = fastticks(nil);
		memsync(p->y, p->y->r, Mwrite);	/* a new picture */
		memsync(p->u, p->u->r, Mwrite);
		memsync(p->v, p->v->r, Mwrite);
		if(gpu){
			if(!virglyuv(p, p->r))
				return -1;
		}else
			memyuvdraw(p, p->r);	/* gpuyuv is nil here */
		memsync(p->dst, Rect(p->r.max.x-1, p->r.max.y-1, p->r.max.x, p->r.max.y), Mread);
		t = fastticks(nil) - t0;
		if(t < best)
			best = t;
	}
	return fastticks2us(best);
}

static int
checkyuv(void)
{
	Memimage *m[5];
	Memyuvparam p;
	long g[2], c[2];
	int i, k, x, y, bad;

	if(virglconf() == 0)
		return 0;
	k = 0;
	m[0] = allocmemimage(Rect(0, 0, 640, 360), GREY8);
	m[1] = allocmemimage(Rect(0, 0, 320, 180), GREY8);
	m[2] = allocmemimage(Rect(0, 0, 320, 180), GREY8);
	m[3] = allocmemimage(Rect(0, 0, 960, 540), XRGB32);
	m[4] = allocmemimage(Rect(0, 0, 960, 540), XRGB32);
	for(i=0; i<5; i++)
		if(m[i] == nil)
			goto out;
	for(i=0; i<3; i++)
		for(y=0; y<Dy(m[i]->r); y++)
			for(x=0; x<Dx(m[i]->r); x++)
				*byteaddr(m[i], Pt(x, y)) = rnd();
	p.y = m[0];
	p.u = m[1];
	p.v = m[2];
	p.r = m[3]->r;
	p.sr = Rect(0, 0, 640<<16, 360<<16);
	p.op = S;
	bad = 0;
	for(i=0; i<2; i++){
		p.flags = i ? Ysmooth : 0;
		p.dst = m[3];
		if((g[i] = timedyuv(1, &p)) < 0)
			goto out;	/* no virgl here: nothing to say */
		p.dst = m[4];
		c[i] = timedyuv(0, &p);
		memsync(m[3], m[3]->r, Mread);
		for(y=0; y<Dy(p.r); y++)
			for(x=0; x<Dx(p.r); x++)
				if((*(u32int*)byteaddr(m[3], Pt(x, y)) ^ *(u32int*)byteaddr(m[4], Pt(x, y))) & 0xFFFFFF)
					bad++;
	}
	k = bad == 0 && (virglconf() == 1 || g[0]+g[1] < c[0]+c[1]);
	print("virgl: video, %d pixels wrong, a test frame %ldµs, smooth %ldµs, memdraw %ldµs, %ldµs: %s\n",
		bad, g[0], g[1], c[0], c[1], k ? "on" : "off");
out:
	for(i=0; i<5; i++)
		if(m[i] != nil)
			freememimage(m[i]);
	return k;
}

static int
virglgo(Memtriparam *p, Rectangle r, Point zoff)
{
	static int on = -1;

	if(!hwaccel)	/* echo hwaccel off >/dev/vgactl */
		return 0;
	if(on < 0){
		gputri = nil;	/* memdraw draws the comparison */
		on = check();
		gputri = virglgo;
	}
	if(!on)
		return 0;
	return virgltri(p, r, zoff);
}

static int
virglyuvgo(Memyuvparam *p, Rectangle r)
{
	static int on = -1;
	int (*yuv)(Memyuvparam*, Rectangle);

	if(!hwaccel)
		return 0;
	if(on < 0){
		yuv = gpuyuv;
		gpuyuv = nil;
		on = checkyuv();
		gpuyuv = yuv;
	}
	return on && virglyuv(p, r);
}

void
virglchecklink(void)
{
	gputri = virglgo;
	gpuyuv = virglyuvgo;
}
