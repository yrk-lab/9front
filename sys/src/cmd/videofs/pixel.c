/*
 * What most of the time goes into, in C. pixel-amd64.s has the same
 * with SSE2. A width is 4, 8 or 16, and 2 too for chroma; the SSE2
 * functions read up to 16 bytes from any pixel's place they need.
 */
#include <u.h>
#include <libc.h>
#include <avc.h>
#include <h264.h>
#include "dec.h"

/* add 4x4 coefficients to the pixels, and clear them */
void
idct4(uchar *p, int w, short *c)
{
	int i, a, b, e, f, x, t[16], *o;

	o = t;
	for(i = 0; i < 4; i++){
		a = c[0] + c[2];
		b = c[0] - c[2];
		e = (c[1]>>1) - c[3];
		f = c[1] + (c[3]>>1);
		o[0] = a+f;
		o[4] = b+e;
		o[8] = b-e;
		o[12] = a-f;
		c[0] = c[1] = c[2] = c[3] = 0;
		c += 4;
		o++;
	}
	/* t is turned: columns are its rows */
	o = t;
	for(i = 0; i < 4; i++){
		a = o[0] + o[2] + 32;
		b = o[0] - o[2] + 32;
		e = (o[1]>>1) - o[3];
		f = o[1] + (o[3]>>1);
		x = p[0] + (a+f>>6);
		p[0] = clip(x);
		x = p[w] + (b+e>>6);
		p[w] = clip(x);
		x = p[2*w] + (b-e>>6);
		p[2*w] = clip(x);
		x = p[3*w] + (a-f>>6);
		p[3*w] = clip(x);
		o += 4;
		p++;
	}
}

/* 8x8 */
void
idct8(uchar *p, int w, short *c)
{
	int i, t[64], *o, x;
	int a0, a1, a2, a3, a4, a5, a6, a7, b0, b1, b2, b3, b4, b5, b6, b7;

	o = t;
	for(i = 0; i < 8; i++){
		a0 = c[0] + c[4];
		a2 = c[0] - c[4];
		a4 = (c[2]>>1) - c[6];
		a6 = c[2] + (c[6]>>1);
		b0 = a0 + a6;
		b2 = a2 + a4;
		b4 = a2 - a4;
		b6 = a0 - a6;
		a1 = -c[3] + c[5] - c[7] - (c[7]>>1);
		a3 = c[1] + c[7] - c[3] - (c[3]>>1);
		a5 = -c[1] + c[7] + c[5] + (c[5]>>1);
		a7 = c[3] + c[5] + c[1] + (c[1]>>1);
		b1 = a1 + (a7>>2);
		b7 = a7 - (a1>>2);
		b3 = a3 + (a5>>2);
		b5 = (a3>>2) - a5;
		o[0] = b0+b7;
		o[56] = b0-b7;
		o[8] = b2+b5;
		o[48] = b2-b5;
		o[16] = b4+b3;
		o[40] = b4-b3;
		o[24] = b6+b1;
		o[32] = b6-b1;
		o++;
		c += 8;
	}
	memset(c-64, 0, 64*sizeof c[0]);
	o = t;
	for(i = 0; i < 8; i++){
		a0 = o[0] + o[4] + 32;
		a2 = o[0] - o[4] + 32;
		a4 = (o[2]>>1) - o[6];
		a6 = o[2] + (o[6]>>1);
		b0 = a0 + a6;
		b2 = a2 + a4;
		b4 = a2 - a4;
		b6 = a0 - a6;
		a1 = -o[3] + o[5] - o[7] - (o[7]>>1);
		a3 = o[1] + o[7] - o[3] - (o[3]>>1);
		a5 = -o[1] + o[7] + o[5] + (o[5]>>1);
		a7 = o[3] + o[5] + o[1] + (o[1]>>1);
		b1 = a1 + (a7>>2);
		b7 = a7 - (a1>>2);
		b3 = a3 + (a5>>2);
		b5 = (a3>>2) - a5;
#define	P(y, v)	x = p[(y)*w] + ((v)>>6); p[(y)*w] = clip(x)
		P(0, b0+b7);
		P(7, b0-b7);
		P(1, b2+b5);
		P(6, b2-b5);
		P(2, b4+b3);
		P(5, b4-b3);
		P(3, b6+b1);
		P(4, b6-b1);
#undef	P
		o += 8;
		p++;
	}
}

/* the 6-tap filter, step apart; an int, as bytes are unsigned in Plan 9's sums */
#define	T6(p, s)	((int)((p)[-2*(s)] - 5*(p)[-(s)] + 20*(p)[0] + 20*(p)[s] - 5*(p)[2*(s)] + (p)[3*(s)]))

/* the pixels half way to the next, which is step from each */
void
half(uchar *d, int dw, uchar *s, int sw, int w, int h, int step)
{
	int x, v;

	for(; h > 0; h--){
		for(x = 0; x < w; x++){
			v = T6(s+x, step) + 16 >> 5;
			d[x] = clip(v);
		}
		d += dw;
		s += sw;
	}
}

/* half way both ways: the rows first, to q, 16 to a row, h+5 from two above */
void
sixrows(short *q, uchar *s, int sw, int w, int h)
{
	int x;

	for(; h > 0; h--){
		for(x = 0; x < w; x++)
			q[x] = T6(s+x, 1);
		q += 16;
		s += sw;
	}
}

void
sixcols(uchar *d, int dw, short *q, int w, int h)
{
	int x, v;

	q += 2*16;
	for(; h > 0; h--){
		for(x = 0; x < w; x++){
			v = T6(q+x, 16) + 512 >> 10;
			d[x] = clip(v);
		}
		d += dw;
		q += 16;
	}
}

void
copy(uchar *d, int dw, uchar *s, int sw, int w, int h)
{
	for(; h > 0; h--){
		memmove(d, s, w);
		d += dw;
		s += sw;
	}
}

/* d and s averaged in d */
void
average(uchar *d, int dw, uchar *s, int sw, int w, int h)
{
	int x;

	for(; h > 0; h--){
		for(x = 0; x < w; x++)
			d[x] = d[x]+s[x]+1 >> 1;
		d += dw;
		s += sw;
	}
}

/* chroma between pixels, in eighths */
void
blend(uchar *d, int dw, uchar *s, int sw, int fx, int fy, int w, int h)
{
	int x, a, b, c, e;

	a = (8-fx)*(8-fy);
	b = fx*(8-fy);
	c = (8-fx)*fy;
	e = fx*fy;
	for(; h > 0; h--){
		for(x = 0; x < w; x++)
			d[x] = a*s[x] + b*s[x+1] + c*s[sw+x] + e*s[sw+x+1] + 32 >> 6;
		d += dw;
		s += sw;
	}
}

/*
 * The filter across an edge: q's are step apart from p, the next pixel
 * along is next. tc is the most a quarter may change, -1 not at all.
 */
void
lumaedge(uchar *p, int step, int next, int alpha, int beta, schar *tc0)
{
	int i, p0, p1, p2, q0, q1, q2, v, tc, t, w;

	for(i = 0; i < 16; i++, p += next){
		t = tc0[i>>2];
		if(t < 0)
			continue;
		p0 = p[-step];
		q0 = p[0];
		v = p0-q0;
		if(v >= alpha || -v >= alpha)
			continue;
		p1 = p[-2*step];
		v = p1-p0;
		if(v >= beta || -v >= beta)
			continue;
		q1 = p[step];
		v = q1-q0;
		if(v >= beta || -v >= beta)
			continue;
		tc = t;
		p2 = p[-3*step];
		v = p2-p0;
		if(v < beta && -v < beta){
			tc++;
			w = p2 + (p0+q0+1>>1) - 2*p1 >> 1;
			p[-2*step] = p1 + (w > t ? t : w < -t ? -t : w);
		}
		q2 = p[2*step];
		v = q2-q0;
		if(v < beta && -v < beta){
			tc++;
			w = q2 + (p0+q0+1>>1) - 2*q1 >> 1;
			p[step] = q1 + (w > t ? t : w < -t ? -t : w);
		}
		v = (q0-p0)*4 + p1-q1 + 4 >> 3;
		v = v > tc ? tc : v < -tc ? -tc : v;
		p0 += v;
		q0 -= v;
		p[-step] = clip(p0);
		p[0] = clip(q0);
	}
}

void
chromaedge(uchar *p, int step, int next, int alpha, int beta, schar *tc0)
{
	int i, p0, p1, q0, q1, v, tc;

	for(i = 0; i < 8; i++, p += next){
		tc = tc0[i>>1]+1;
		if(tc == 0)
			continue;
		p0 = p[-step];
		q0 = p[0];
		v = p0-q0;
		if(v >= alpha || -v >= alpha)
			continue;
		p1 = p[-2*step];
		v = p1-p0;
		if(v >= beta || -v >= beta)
			continue;
		q1 = p[step];
		v = q1-q0;
		if(v >= beta || -v >= beta)
			continue;
		v = (q0-p0)*4 + p1-q1 + 4 >> 3;
		v = v > tc ? tc : v < -tc ? -tc : v;
		p0 += v;
		q0 -= v;
		p[-step] = clip(p0);
		p[0] = clip(q0);
	}
}
