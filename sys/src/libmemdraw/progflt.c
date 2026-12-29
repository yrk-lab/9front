#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "flt.h"
#include "prog.h"

/*
 * The arithmetic of programs with the machine's own float32, for
 * those whose kernel may use it in a system call; progsoft.c is for
 * the others. The results are the same, but for numbers too small for
 * a normal float32.
 */

/* a kernel stops at 1/0 or an overflow, if not told otherwise */
ulong
_progenter(void)
{
	ulong fcr;

	fcr = getfcr();
	setfcr(fcr & ~(FPINEX|FPUNFL|FPOVFL|FPZDIV|FPINVAL));
	return fcr;
}

void
_progleave(ulong fcr)
{
	setfcr(fcr);
}

void
_progop(int op, u32int *dw, u32int *aw, u32int *bw, u32int *cw, int n)
{
	float *d, *a, *b, *c, *e;

	d = (float*)dw;
	a = (float*)aw;
	b = (float*)bw;
	c = (float*)cw;
	e = d+n;
	switch(op){
	case Omov:
		memmove(dw, aw, n*sizeof(float));
		break;
	case Oadd:
		for(; d<e; d++, a++, b++)
			*d = *a + *b;
		break;
	case Omul:
		for(; d<e; d++, a++, b++)
			*d = *a * *b;
		break;
	case Omad:
		for(; d<e; d++, a++, b++, c++)
			*d = *a * *b + *c;
		break;
	/* the compiler's < holds for what is not a number on some machines */
	case Omin:
		for(; n>0; n--, aw++, bw++)
			*dw++ = NOTNUM(*bw) || _flless(*aw, *bw) ? *aw : *bw;
		break;
	case Omax:
		for(; n>0; n--, aw++, bw++)
			*dw++ = NOTNUM(*bw) || _flless(*bw, *aw) ? *aw : *bw;
		break;
	case Ocmp:
		for(; n>0; n--, aw++, bw++, cw++)
			*dw++ = _flless(*aw, 0) ? *bw : *cw;
		break;
	case Orcp:
		for(; d<e; d++, a++)
			*d = 1/(*a);
		break;
	case Oflr:
		for(; n>0; n--)
			*dw++ = _flflr(*aw++);
		break;
	case Ofrc:
		for(; n>0; n--, aw++)
			*dw++ = _flsub(*aw, _flflr(*aw));
		break;
	case Orsq:
		for(; n>0; n--)
			*dw++ = _flrsq(*aw++);
		break;
	case Olg2:
		for(; n>0; n--)
			*dw++ = _fllg2(*aw++);
		break;
	case Oex2:
		for(; n>0; n--)
			*dw++ = _flex2(*aw++);
		break;
	}
}

/* a/b */
void
_progdiv(u32int *dw, u32int *aw, u32int *bw, int n)
{
	float *d, *a, *b, *e;

	d = (float*)dw;
	a = (float*)aw;
	b = (float*)bw;
	for(e=d+n; d<e; d++, a++, b++)
		*d = *a / *b;
}

/* a·2^shift to nearest, halves up, as _flfix */
void
_progfix(vlong *d, u32int *a, int shift, int n)
{
	double x, scale;
	vlong v;

	scale = (vlong)1<<shift;
	for(; n>0; n--, a++){
		if((*a>>23 & 0xFF) >= 127+28){	/* large, infinite or not a number */
			*d++ = _flfix(*a, shift);
			continue;
		}
		x = *(float*)a * scale + 0.5;
		v = x;
		if(v > x)
			v--;
		*d++ = v;
	}
}

void
_progfloat(u32int *dw, vlong *a, int n)
{
	float *d;

	d = (float*)dw;
	for(; n>0; n--)
		*d++ = *a++;
}

/* v[0] + v[1]·s + v[2]·t */
void
_proglerp(u32int *dw, u32int *vw, u32int *sw, u32int *tw, int n)
{
	float *d, *s, *t, *e, v0, v1, v2;

	d = (float*)dw;
	s = (float*)sw;
	t = (float*)tw;
	v0 = ((float*)vw)[0];
	v1 = ((float*)vw)[1];
	v2 = ((float*)vw)[2];
	for(e=d+n; d<e; d++, s++, t++)
		*d = v0 + v1 * *s + v2 * *t;
}

/* a channel in 8.16, 0 to 255, as 0 to 1 */
void
_progunit(u32int *dw, u32int *a, int n)
{
	float *d, one;

	d = (float*)dw;
	one = 255<<16;
	for(; n>0; n--)
		*d++ = (int)*a++ / one;
}

/* a depth of so many bits as 0 to 1 */
void
_progdepth(u32int *dw, u32int *a, int bits, int n)
{
	float *d;
	double one;

	d = (float*)dw;
	one = (1LL<<bits) - 1;
	for(; n>0; n--)
		*d++ = (vlong)*a++ / one;
}
