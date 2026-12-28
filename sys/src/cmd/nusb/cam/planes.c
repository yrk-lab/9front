#include <u.h>
#include <libc.h>
#include "planes.h"

void
yuy2planes(uchar *s, Planes *o)
{
	uchar *p, *y, *u, *v;
	int i, j;

	o->cw = (o->w+1)/2;
	o->ch = o->h;
	o->full = 0;
	for(j = 0; j < o->h; j++){
		p = s + j*2*o->w;
		y = o->y + j*o->stride;
		u = o->u + j*o->stride;
		v = o->v + j*o->stride;
		for(i = 0; i < o->cw; i++){
			y[0] = p[0];
			y[1] = p[2];
			*u++ = p[1];
			*v++ = p[3];
			y += 2;
			p += 4;
		}
	}
}

/* v as a sample, 0 to 255 */
int
clamp(int v)
{
	if(v & ~0xFF)
		return v < 0 ? 0 : 0xFF;
	return v;
}

/* to the bytes of b8g8r8, by BT.601's matrix; returns how many */
int
planesrgb(Planes *o, uchar *d)
{
	uchar *y, *u, *v;
	int i, j, l, r, g, b, cb, cr, hs, vs, y0, ys, rv, gu, gv, bu;

	/* in units of 1/65536 */
	if(o->full){
		y0 = 0;
		ys = 65536;
		rv = 91881;
		gu = 22554;
		gv = 46802;
		bu = 116130;
	}else{
		y0 = 16;
		ys = 76309;
		rv = 104597;
		gu = 25675;
		gv = 53279;
		bu = 132201;
	}
	hs = o->cw != o->w;
	vs = o->ch != o->h;
	for(j = 0; j < o->h; j++){
		y = o->y + j*o->stride;
		u = o->u + (j>>vs)*o->stride;
		v = o->v + (j>>vs)*o->stride;
		r = g = b = 0;
		for(i = 0; i < o->w; i++){
			if(!hs || (i&1) == 0){
				cb = *u++ - 128;
				cr = *v++ - 128;
				r = rv*cr;
				g = gu*cb + gv*cr;
				b = bu*cb;
			}
			l = (*y++ - y0)*ys + 32768;
			d[0] = clamp(l+r >> 16);
			d[1] = clamp(l-g >> 16);
			d[2] = clamp(l+b >> 16);
			d += 3;
		}
	}
	return 3*o->w*o->h;
}

static uchar*
pack(uchar *d, uchar *p, int stride, int w, int h)
{
	for(; h > 0; h--){
		memmove(d, p, w);
		d += w;
		p += stride;
	}
	return d;
}

/* the planes one after another, with nothing between rows; returns the bytes */
int
planespack(Planes *o, uchar *d)
{
	uchar *s;

	s = d;
	d = pack(d, o->y, o->stride, o->w, o->h);
	d = pack(d, o->u, o->stride, o->cw, o->ch);
	d = pack(d, o->v, o->stride, o->cw, o->ch);
	return d-s;
}
