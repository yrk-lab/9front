#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "flt.h"
#include "prog.h"

/*
 * Images of floats, ABGR64 and ABGR128 (draw3d protocol.md §2.4), which
 * only programs draw. Numbers are the bits of float32s, and what is
 * worked out with them is between _progenter and _progleave.
 */

/* the pixel at a, i's: d[k][l] gets number k, red first */
void
_getnum(u32int (*d)[Nnum], int l, uchar *a, int depth)
{
	ushort h[4];
	u32int v[4];
	int k;

	if(depth == 128){
		memmove(v, a, sizeof v);
		for(k=0; k<4; k++)
			d[k][l] = v[k];
		return;
	}
	memmove(h, a, sizeof h);
	for(k=0; k<4; k++)
		d[k][l] = _flofhalf(h[k]);
}

static void
fill(u32int *d, u32int v, int n)
{
	for(; n>0; n--)
		*d++ = v;
}

/* d = 1-a */
static void
less1(Numbuf *b, u32int *d, u32int *a, int n)
{
	_progop(Omad, d, a, b->neg, b->one, n);
}

/* d = f·a, or 0 where f is, whatever a is */
static void
term(u32int *d, u32int *f, u32int *a, int n)
{
	int i;

	_progop(Omul, d, f, a, nil, n);
	for(i=0; i<n; i++)
		if(f[i]<<1 == 0)
			d[i] = 0;
}

/*
 * The n colours b->c on the pixels of ABGR64 at a, as they become, into
 * b->h: the formulas of bytes, but nothing is held to 1.
 */
void
_blendnum(Numbuf *b, int op, uchar *a, int n)
{
	u32int *sa, *da, *fs, *fd, *r;
	int i, k;

	if(op == D){
		memmove(b->h, a, 8*n);
		return;
	}
	fill(b->one, Fone, n);
	fill(b->neg, _flneg(Fone), n);
	if(op != S)
		for(i=0; i<n; i++)
			_getnum(b->d, i, a+8*i, 64);
	sa = b->c[3];
	da = b->d[3];
	fs = b->fs;
	fd = b->fd;
	fill(fs, 0, n);
	fill(fd, 0, n);
	switch(op){
	case DoutS:	less1(b, fd, sa, n); break;
	case SoutD:	less1(b, fs, da, n); break;
	case SxorD:	less1(b, fs, da, n); less1(b, fd, sa, n); break;
	case DinS:	memmove(fd, sa, n*sizeof *fd); break;
	case DatopS:	less1(b, fs, da, n); memmove(fd, sa, n*sizeof *fd); break;
	case DoverS:	less1(b, fs, da, n); fill(fd, Fone, n); break;
	case SinD:	memmove(fs, da, n*sizeof *fs); break;
	case SatopD:	memmove(fs, da, n*sizeof *fs); less1(b, fd, sa, n); break;
	case SoverD:	fill(fs, Fone, n); less1(b, fd, sa, n); break;
	case SmulD:	less1(b, fd, sa, n); break;
	case SscreenD:	fill(fs, Fone, n); break;
	}
	for(k=0; k<4; k++){
		r = b->t[0];
		if(op == S)
			r = b->c[k];
		else{
			if(op == SmulD)
				fs = b->d[k];
			else if(op == SscreenD)
				less1(b, fd, b->c[k], n);
			term(b->t[0], fs, b->c[k], n);
			term(b->t[1], fd, b->d[k], n);
			_progop(Oadd, r, b->t[0], b->t[1], nil, n);
		}
		for(i=0; i<n; i++)
			b->h[4*i+k] = _fltohalf(r[i]);
	}
}

/* d = p·(1-f) + q·f */
static void
lerp(Numbuf *b, u32int *d, u32int *p, u32int *q, u32int *f, u32int *g, int n)
{
	_progop(Omul, b->t[0], q, f, nil, n);
	_progop(Omad, d, p, g, b->t[0], n);
}

/*
 * What n pixels read between the texels b->x: 0 and 1 are beside each
 * other, 2 and 3 below; fx and fy in 65536ths.
 */
void
_lerpnum(Numbuf *b, u32int (*d)[W], vlong *fx, vlong *fy, int n)
{
	u32int *f[2];
	int i, k;

	fill(b->one, Fone, n);
	fill(b->neg, _flneg(Fone), n);
	fill(b->t[1], _flflt(1, -16), n);
	f[0] = b->fs;
	f[1] = b->fd;
	_progfloat(f[0], fx, n);
	_progfloat(f[1], fy, n);
	for(i=0; i<2; i++){
		_progop(Omul, f[i], f[i], b->t[1], nil, n);
		less1(b, b->t[2+i], f[i], n);
	}
	for(k=0; k<4; k++){
		lerp(b, b->x[0][k], b->x[0][k], b->x[1][k], f[0], b->t[2], n);
		lerp(b, b->x[2][k], b->x[2][k], b->x[3][k], f[0], b->t[2], n);
		lerp(b, d[k], b->x[0][k], b->x[2][k], f[1], b->t[3], n);
	}
}

/* level d of the ABGR64 image m from the one before it, s: plain means; -1 if there is no memory */
int
_halvenum(Memimage *m, Rectangle d, Rectangle s)
{
	Numbuf *b;
	uchar *p, *q, *a;
	ulong fcr;
	int x, y, i, k, n, dx, dy;

	b = malloc(sizeof *b);
	if(b == nil)
		return -1;
	fcr = _progenter();
	fill(b->one, _flflt(1, -2), Nnum);
	dx = Dx(s) > 1 ? 8 : 0;
	dy = Dy(s) > 1;
	for(y=0; y<Dy(d); y++)
		for(x=0; x<Dx(d); x+=n){
			n = Dx(d) - x;
			if(n > Nnum)
				n = Nnum;
			p = byteaddr(m, Pt(s.min.x + 2*x, s.min.y + 2*y));
			q = byteaddr(m, Pt(s.min.x + 2*x, s.min.y + 2*y + dy));
			for(i=0; i<n; i++){
				_getnum(b->x[0], i, p+16*i, 64);
				_getnum(b->x[1], i, p+16*i+dx, 64);
				_getnum(b->x[2], i, q+16*i, 64);
				_getnum(b->x[3], i, q+16*i+dx, 64);
			}
			for(k=0; k<4; k++){
				_progop(Oadd, b->t[0], b->x[0][k], b->x[1][k], nil, n);
				_progop(Oadd, b->t[1], b->x[2][k], b->x[3][k], nil, n);
				_progop(Oadd, b->t[0], b->t[0], b->t[1], nil, n);
				_progop(Omul, b->t[0], b->t[0], b->one, nil, n);
				for(i=0; i<n; i++)
					b->h[4*i+k] = _fltohalf(b->t[0][i]);
			}
			a = byteaddr(m, Pt(d.min.x + x, d.min.y + y));
			memmove(a, b->h, 8*n);
		}
	_progleave(fcr);
	free(b);
	return 0;
}

/* all of i in the colour c, whose bytes become 0 to 1 */
void
_fillnum(Memimage *i, ulong c)
{
	u32int v[4];
	ushort h[4];
	uchar *p, *s;
	int k, n, x, y;

	for(k=0; k<4; k++){
		v[k] = _fldiv(_flflt(c>>(24-8*k) & 0xFF, 0), _flflt(255, 0));
		h[k] = _fltohalf(v[k]);
	}
	n = i->depth/8;
	s = n == 16 ? (uchar*)v : (uchar*)h;
	for(y=i->r.min.y; y<i->r.max.y; y++){
		p = byteaddr(i, Pt(i->r.min.x, y));
		for(x=0; x<Dx(i->r); x++, p+=n)
			memmove(p, s, n);
	}
}
