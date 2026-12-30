#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "flt.h"
#include "prog.h"

/* a program's lg2 and ex2, of up to W numbers, in steps that _progop does */

static void
fill(u32int *d, u32int v, int n)
{
	for(; n>0; n--)
		*d++ = v;
}

/* d = c[0]·x^(nc-1) + ... + c[nc-1] */
static void
horner(u32int *d, u32int *x, u32int *c, int nc, int n)
{
	u32int k[W];
	int i;

	fill(d, c[0], n);
	for(i=1; i<nc; i++){
		fill(k, c[i], n);
		_progop(Omad, d, d, x, k, n);
	}
}

/*
 * log₂ a: a is m·2^e with m from √½ to √2, and log₂ m a polynomial in
 * m-1, wrong by less than 2⁻²³
 */
void
_proglg2(u32int *d, u32int *a, int n)
{
	static u32int c[] = {
		0x3E006FD4, 0xBE57561F, 0x3E5E9537, 0xBE743EEA, 0x3E934801,
		0xBEB8B071, 0x3EF63B77, 0xBF38AA35, 0x3FB8AA3A,
	};
	u32int m[W], p[W], x[W];
	vlong e[W];
	int i;

	memmove(x, a, n*sizeof *a);
	for(i=0; i<n; i++){
		e[i] = (int)(x[i] - 0x3F3504F3) >> 23;
		m[i] = x[i] - ((u32int)e[i]<<23);
	}
	fill(p, 0xBF800000, n);	/* -1 */
	_progop(Oadd, m, m, p, nil, n);
	horner(p, m, c, nelem(c), n);
	_progfloat(d, e, n);
	_progop(Omad, d, p, m, d, n);
	for(i=0; i<n; i++)
		if(NOTNUM(x[i]) || x[i]>>31 && x[i]<<1>>24 != 0)
			d[i] = 0x7FC00000;	/* not a number */
		else if(x[i]<<1>>24 == 0)
			d[i] = 0xFF800000;	/* -∞ */
		else if(x[i] == 0x7F800000)
			d[i] = x[i];
}

/* 2^a: 2^k, k the whole number nearest to a, times a polynomial in a-k */
void
_progex2(u32int *d, u32int *a, int n)
{
	static u32int c[] = {
		0x3920E997, 0x3AAFA2B6, 0x3C1D96DE, 0x3D63576A,
		0x3E75FDED, 0x3F317218, 0x3F800000,
	};
	u32int k[W], r[W], x[W];
	vlong e[W];
	int i;

	memmove(x, a, n*sizeof *a);
	fill(k, 0x3F000000, n);	/* ½ */
	_progop(Oadd, k, x, k, nil, n);
	_progop(Oflr, k, k, nil, nil, n);
	_progfix(e, k, 0, n);
	_progop(Osign, k, k, nil, nil, n);
	_progop(Oadd, r, x, k, nil, n);
	horner(d, r, c, nelem(c), n);
	for(i=0; i<n; i++)
		if(NOTNUM(x[i]))
			d[i] = 0x7FC00000;
		else if((int)x[i] >= 0x43000000)	/* 128 */
			d[i] = 0x7F800000;	/* ∞ */
		else if(x[i] > 0xC2FC0000)	/* below -126 */
			d[i] = 0;
		else
			d[i] += (u32int)e[i]<<23;
}
