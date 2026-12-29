#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "prog.h"

/*
 * Mipmaps of an image that 'G' reads with Gmip (draw3d protocol.md
 * §10.3): copies at 1/2, 1/4 and so on of its size, down to 1x1. They
 * are kept with its Memdata, and made again when wanted after the
 * image has changed.
 *
 * All are in one image, the full size first, as the texture units of
 * Intel's Gen3 to Gen6 want them: level 1 below level 0, level 2 to the
 * right of level 1, and each later one below the one before, on
 * multiples of 4 columns and 2 rows, or as many as the GPU's driver
 * says.
 */
int	memmiprows = 2;

enum
{
	Reach	= (1<<15)+1,	/* texels a 16.16 u, v goes from sp, and one for smooth */
};

static int
up(int n, int to)
{
	return (n + to-1) & ~(to-1);
}

/* the mean of four pixels, each byte rounded to nearest, halves up */
static u32int
mean(u32int a, u32int b, u32int c, u32int d)
{
	u32int lo, hi;

	lo = (a & 0xFF00FF) + (b & 0xFF00FF) + (c & 0xFF00FF) + (d & 0xFF00FF) + 0x020002;
	hi = (a>>8 & 0xFF00FF) + (b>>8 & 0xFF00FF) + (c>>8 & 0xFF00FF) + (d>>8 & 0xFF00FF) + 0x020002;
	return lo>>2 & 0xFF00FF | (hi>>2 & 0xFF00FF) << 8;
}

/* level d from the one before it, s; -1 if there is no memory */
static int
halve(Memimage *m, Rectangle d, Rectangle s)
{
	u32int *p, *q, *o;
	int x, y, w, dx, dy;

	if(m->chan == ABGR64)
		return _halvenum(m, d, s);

	w = Dx(d);
	dx = Dx(s) > 1;
	dy = Dy(s) > 1;
	for(y=0; y<Dy(d); y++){
		p = (u32int*)byteaddr(m, Pt(s.min.x, s.min.y + 2*y));
		q = (u32int*)byteaddr(m, Pt(s.min.x, s.min.y + 2*y + dy));
		o = (u32int*)byteaddr(m, Pt(d.min.x, d.min.y + y));
		for(x=0; x<w; x++){
			o[x] = mean(p[0], p[dx], q[0], q[dx]);
			p += 2;
			q += 2;
		}
	}
	return 0;
}

/* where the levels of an image of r's size go; returns the whole */
static Rectangle
layout(Memmips *m, Rectangle r)
{
	Rectangle all;
	Point p;
	int k, w, h;

	w = Dx(r);
	h = Dy(r);
	p = ZP;
	all = Rect(0, 0, w, h);
	for(k=0;; k++){
		m->level[k] = Rect(p.x, p.y, p.x+w, p.y+h);
		combinerect(&all, m->level[k]);
		if(w == 1 && h == 1 || k == nelem(m->level)-1)
			break;
		if(k == 1)
			p.x += up(w, 4);
		else
			p.y += up(h, memmiprows);
		if(w > 1)
			w /= 2;
		if(h > 1)
			h /= 2;
	}
	m->n = k;
	return all;
}

void
_memfreemips(Memdata *md)
{
	Memmips *m;

	if((m = md->mips) == nil)
		return;
	md->mips = nil;
	freememimage(m->i);
	free(m);
}

/* the up to date levels of all of i, or nil if there is no memory */
static Memmips*
mips(Memimage *i)
{
	Memmips *m;
	Rectangle r;
	ulong chan;
	int k;

	chan = i->chan == ABGR64 ? ABGR64 : i->flags & Falpha ? RGBA32 : XRGB32;
	m = i->data->mips;
	if(m != nil && (!eqrect(m->r, i->r) || m->i->chan != chan || m->rows != memmiprows)){
		_memfreemips(i->data);
		m = nil;
	}
	if(m != nil && !m->old)
		return m;
	if(m == nil){
		m = malloc(sizeof *m);
		if(m == nil)
			return nil;
		r = layout(m, i->r);
		m->r = i->r;
		m->rows = memmiprows;
		m->i = allocmemimage(r, chan);
		if(m->i == nil){
			free(m);
			return nil;
		}
		/* what lies between them is opaque, for who asks of the whole */
		memfillcolor(m->i, DWhite);
		i->data->mips = m;
	}
	if(chan == ABGR64)
		membufcopy(m->i, m->level[0], i, i->r.min);
	else
		memimagedraw(m->i, m->level[0], i, i->r.min, nil, ZP, S);
	memsync(m->i, m->i->r, Mwrite);
	for(k=1; k<=m->n; k++)
		if(halve(m->i, m->level[k], m->level[k-1]) < 0)
			return nil;
	m->old = 0;
	return m;
}

/*
 * The levels s is to be read from, or nil if as it is. A clipr that
 * cuts what may be reached leaves only the image itself.
 */
static Memmips*
levels(Memimage *s, Point sp, ulong how)
{
	Rectangle r;

	if((how & Gmip) == 0 || s == nil || s->flags & Fbuf && s->chan != ABGR64)
		return nil;
	if(Dx(s->r) == 1 && Dy(s->r) == 1)
		return nil;
	r = s->r;
	if(s->flags & Frepl)
		r = Rect(sp.x-Reach, sp.y-Reach, sp.x+Reach, sp.y+Reach);
	if(!rectinrect(r, s->clipr))
		return nil;
	return mips(s);
}

/* those of all of par's sources */
void
memtrimips(Memtriparam *par)
{
	Memtrisrc *s;
	int i;

	par->mip = levels(par->src, par->sp, par->mode);
	for(i=0; i<par->nmore; i++){
		s = &par->more[i];
		s->mip = levels(s->i, s->sp, s->how);
	}
}
