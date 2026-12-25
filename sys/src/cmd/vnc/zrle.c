#include "vnc.h"
#include "vncv.h"
#include <flate.h>

/*
 * ZRLE: tiles of palette and run-length coded pixels.
 * all rectangles share one zlib stream, which ends each of them
 * with a flush.  inflate doesn't return before the stream ends,
 * so it runs in its own proc, which takes turns with ours:
 * it runs until it asks for input past the end of the rectangle.
 */

enum {
	TileDim	= 64,
	Npal	= 128,
};

static	Vnc	*zv;
static	long	nzin;		/* input left in this rectangle */
static	uchar	*zbuf;		/* output */
static	uchar	*ezbuf;
static	uchar	*zp;
static	uchar	*zrp;		/* first output byte not yet used */

static	int	cpixb;		/* bytes in a pixel on the wire */
static	int	cpixoff;	/* where they go in a Color */

static int
zget(void*)
{
	while(nzin == 0){
		rendezvous(&zbuf, nil);	/* finished this one */
		rendezvous(&nzin, nil);	/* wait for the next */
	}
	nzin--;
	return Bgetc(&zv->in);
}

static int
zwrite(void*, void *a, int n)
{
	if(n > ezbuf - zp)
		return -1;
	memmove(zp, a, n);
	zp += n;
	return n;
}

static void
zproc(Vnc*)
{
	int e;

	e = inflatezlib(nil, zwrite, nil, zget);
	sysfatal("bad zrle data from server: %s", e == FlateOk ? "stream ended" : flateerr(e));
}

static void
inflaterect(Vnc *v, long n, long max)
{
	static int started;

	if(n == 0)
		sysfatal("bad zrle data from server: empty");
	if(max > ezbuf - zbuf){
		free(zbuf);
		zbuf = malloc(max);
		if(zbuf == nil)
			sysfatal("malloc: %r");
		ezbuf = zbuf + max;
	}
	zp = zrp = zbuf;
	zv = v;
	nzin = n;
	if(started)
		rendezvous(&nzin, nil);
	else{
		started = 1;
		if(inflateinit() != FlateOk)
			sysfatal("inflateinit failed");
		startproc(zproc, v);
	}
	rendezvous(&zbuf, nil);
}

static uchar*
zbytes(int n)
{
	uchar *p;

	p = zrp;
	if(n > zp - p)
		sysfatal("bad zrle data from server: short");
	zrp += n;
	return p;
}

static Color
zcolor(void)
{
	Color c;

	c = 0;
	memmove((uchar*)&c + cpixoff, zbytes(cpixb), cpixb);
	if(cvtpixels)
		(*cvtpixels)((uchar*)&c, (uchar*)&c, 1);
	return c;
}

static int
zrunlen(void)
{
	int c, n;

	n = 1;
	do{
		c = *zbytes(1);
		n += c;
	}while(c == 255 && n < TileDim*TileDim);
	return n;
}

static void
rawtile(Rectangle r)
{
	int x, y;
	uchar *d;
	Color c;

	for(y = r.min.y; y < r.max.y; y++){
		d = fbaddr(Pt(r.min.x, y));
		for(x = r.min.x; x < r.max.x; x++){
			c = zcolor();
			(*pixcp)(d, (uchar*)&c);
			d += pixb;
		}
	}
}

static void
packedtile(Rectangle r, Color *pal, int npal)
{
	int x, y, b, bits, i;
	uchar *d, *s;

	bits = npal > 4 ? 4 : npal > 2 ? 2 : 1;
	for(y = r.min.y; y < r.max.y; y++){
		d = fbaddr(Pt(r.min.x, y));
		s = zbytes((Dx(r)*bits + 7)/8);
		b = 8;
		for(x = r.min.x; x < r.max.x; x++){
			b -= bits;
			i = (*s >> b) & ((1<<bits)-1);
			if(i >= npal)
				sysfatal("bad zrle data from server: colour %d of %d", i, npal);
			(*pixcp)(d, (uchar*)&pal[i]);
			d += pixb;
			if(b == 0){
				b = 8;
				s++;
			}
		}
	}
}

static void
rletile(Rectangle r, Color *pal, int npal)
{
	int x, y, i, n;
	uchar *d;
	Color c;

	n = 0;
	c = 0;
	for(y = r.min.y; y < r.max.y; y++){
		d = fbaddr(Pt(r.min.x, y));
		for(x = r.min.x; x < r.max.x; x++){
			if(n == 0){
				if(npal == 0){
					c = zcolor();
					n = zrunlen();
				}else{
					i = *zbytes(1);
					n = 1;
					if(i & 0x80){
						i &= 0x7f;
						n = zrunlen();
					}
					if(i >= npal)
						sysfatal("bad zrle data from server: colour %d of %d", i, npal);
					c = pal[i];
				}
			}
			(*pixcp)(d, (uchar*)&c);
			d += pixb;
			n--;
		}
	}
}

void
dozrle(Vnc *v, Rectangle r)
{
	int i, n, npal;
	long ntile;
	Color pal[Npal];
	Rectangle t;

	/* 32-bit pixels with an unused byte at one end go without it */
	cpixb = vpixb;
	cpixoff = 0;
	if(v->bpp == 32 && v->depth <= 24){
		cpixb = 3;
		if(v->red.shift >= 8 && v->green.shift >= 8 && v->blue.shift >= 8)
			cpixoff = 1;
	}

	/* the worst each tile can take is a run length for every pixel */
	ntile = ((Dx(r)+TileDim-1)/TileDim) * ((Dy(r)+TileDim-1)/TileDim);
	n = vncrdlong(v);
	inflaterect(v, n, ntile*(1 + Npal*cpixb) + Dx(r)*Dy(r)*(cpixb+1));

	for(t.min.y = r.min.y; t.min.y < r.max.y; t.min.y += TileDim)
	for(t.min.x = r.min.x; t.min.x < r.max.x; t.min.x += TileDim){
		t.max = addpt(t.min, Pt(TileDim, TileDim));
		rectclip(&t, r);
		n = *zbytes(1);
		npal = n & 0x7f;
		for(i = 0; i < npal; i++)
			pal[i] = zcolor();
		if(n == 0)
			rawtile(t);
		else if(n == 1)
			fillrect(t, (uchar*)&pal[0]);
		else if(n <= 16)
			packedtile(t, pal, npal);
		else if(n == 128 || n >= 130)
			rletile(t, pal, npal);
		else
			sysfatal("bad zrle data from server: tile type %d", n);
	}
}
