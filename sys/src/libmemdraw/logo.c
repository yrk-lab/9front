#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/*
 * a logo from its outlines, as /lib/riva/logo has them: text,
 *	# a comment
 *	logo w h
 *	poly [stroke s]
 *	x y
 *	...
 * in design units, a pixel at Logodpi; each poly is a closed outline,
 * all of them filled together even-odd, and one with a stroke is
 * stroked too, s wide with round joins, as a bold face is from a
 * lighter one.  memlogo draws it at dx dots an inch across and dy
 * down, the same but for a screen whose pixels are not square,
 * Sub times as fine in each direction in black and white, and gives
 * each pixel the share of its Sub×Sub that is inked: a GREY8 mask,
 * 0 to 255.
 */

enum
{
	Logodpi	= 125,
	Sub	= 4,
	Npoly	= 64,
};

typedef struct Poly Poly;
struct Poly
{
	int	n;
	int	stroke;	/* tenths of a unit */
	Point	*p;	/* tenths of a unit */
};

/* a number with at most one place after the point, in tenths */
static char*
tenths(char *s, char *e, int *v)
{
	int neg, n;

	while(s < e && (*s == ' ' || *s == '\t'))
		s++;
	neg = 0;
	if(s < e && *s == '-'){
		neg = 1;
		s++;
	}
	if(s >= e || *s < '0' || *s > '9')
		return nil;
	n = 0;
	while(s < e && *s >= '0' && *s <= '9')
		n = n*10 + *s++ - '0';
	n *= 10;
	if(s < e && *s == '.'){
		s++;
		if(s < e && *s >= '0' && *s <= '9')
			n += *s++ - '0';
		while(s < e && *s >= '0' && *s <= '9')
			s++;
	}
	*v = neg? -n : n;
	return s;
}

static int
word(char *s, char *e, char *w)
{
	int n;

	n = strlen(w);
	return e-s >= n && memcmp(s, w, n) == 0;
}

/* tenths of a unit to pixels Sub times as fine, at dpi */
static int
fine(int v, int dpi)
{
	return ((vlong)v*dpi*Sub + 5*Logodpi) / (10*Logodpi);
}

static Point
finept(Point p, int dx, int dy)
{
	return Pt(fine(p.x, dx), fine(p.y, dy));
}

Memimage*
memlogo(char *s, int n, int dx, int dy)
{
	Poly poly[Npoly], *pl;
	Memimage *big, *m;
	Point *pts;
	uchar *b, *o;
	char *e, *l, *t;
	int w, h, x, y, i, j, k, np, c, bpl, ok;

	if(dx <= 0 || dy <= 0)
		dx = dy = Logodpi;
	e = s+n;
	w = h = -1;
	np = 0;
	pl = nil;
	ok = 0;
	big = m = nil;
	pts = nil;
	b = o = nil;
	memset(poly, 0, sizeof poly);
	for(; s < e; s = l+1){
		for(l = s; l < e && *l != '\n'; l++)
			;
		while(s < l && (*s == ' ' || *s == '\t'))
			s++;
		if(s == l || *s == '#')
			continue;
		if(word(s, l, "logo ")){
			if((t = tenths(s+5, l, &w)) == nil || tenths(t, l, &h) == nil)
				goto Out;
			continue;
		}
		if(word(s, l, "poly")){
			if(np >= Npoly)
				goto Out;
			pl = &poly[np++];
			pl->stroke = 0;
			for(t = s+4; t < l && (*t == ' ' || *t == '\t'); t++)
				;
			if(word(t, l, "stroke ") && tenths(t+7, l, &pl->stroke) == nil)
				goto Out;
			continue;
		}
		if(pl == nil)
			goto Out;
		if((pl->n & 63) == 0){
			pl->p = realloc(pl->p, (pl->n+64)*sizeof(Point));
			if(pl->p == nil)
				goto Out;
		}
		if((t = tenths(s, l, &pl->p[pl->n].x)) == nil || tenths(t, l, &pl->p[pl->n].y) == nil)
			goto Out;
		pl->n++;
	}
	if(w <= 0 || h <= 0 || np == 0)
		goto Out;

	/* the outlines in black and white, Sub times as fine */
	w = (fine(w, dx) + Sub-1) / Sub;
	h = (fine(h, dy) + Sub-1) / Sub;
	big = allocmemimage(Rect(0, 0, w*Sub, h*Sub), GREY1);
	m = allocmemimage(Rect(0, 0, w, h), GREY8);
	if(big == nil || m == nil)
		goto Out;
	memfillcolor(big, DBlack);
	/*
	 * one polygon of them all, even-odd: each outline from and
	 * back to the first's first point, the way there and back
	 * cancelling
	 */
	n = 0;
	for(i=0; i<np; i++)
		n += poly[i].n + 2;
	pts = malloc(n*sizeof(Point));
	if(pts == nil)
		goto Out;
	k = 0;
	for(i=0; i<np; i++){
		if(poly[i].n == 0)
			continue;
		c = k;
		for(j=0; j<poly[i].n; j++)
			pts[k++] = finept(poly[i].p[j], dx, dy);
		pts[k++] = pts[c];
		pts[k++] = pts[0];
	}
	memfillpoly(big, pts, k, 1, memwhite, ZP, SoverD);
	for(i=0; i<np; i++){
		/* a line of radius c is 2c+1 wide; round, as near as it can be */
		c = (fine(poly[i].stroke, dx < dy? dx : dy)-1)/2;
		if(c <= 0)
			continue;
		for(j=0; j<poly[i].n; j++){
			k = (j+1) % poly[i].n;
			memimageline(big, finept(poly[i].p[j], dx, dy), finept(poly[i].p[k], dx, dy),
				Enddisc, Enddisc, c, memwhite, ZP, SoverD);
		}
	}

	/* each pixel the share of its Sub×Sub inked */
	bpl = (w*Sub + 7) / 8;
	b = malloc(bpl*h*Sub);
	o = malloc(w*h);
	if(b == nil || o == nil)
		goto Out;
	unloadmemimage(big, big->r, b, bpl*h*Sub);
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			c = 0;
			for(j=0; j<Sub; j++)
				for(i=0; i<Sub; i++){
					k = x*Sub + i;
					c += b[(y*Sub+j)*bpl + k/8] >> (7 - k%8) & 1;
				}
			o[y*w + x] = (c*255 + Sub*Sub/2) / (Sub*Sub);
		}
	loadmemimage(m, m->r, o, w*h);
	ok = 1;
Out:
	for(i=0; i<Npoly; i++)
		free(poly[i].p);
	free(pts);
	free(b);
	free(o);
	freememimage(big);
	if(!ok){
		freememimage(m);
		return nil;
	}
	return m;
}
