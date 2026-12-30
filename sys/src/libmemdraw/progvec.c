#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "flt.h"
#include "prog.h"

/* progamd64.s's _progop, for machines without such a file; see progflt.c */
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
	case Osign:
		for(; n>0; n--)
			*dw++ = *aw++ ^ 1U<<31;
		break;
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
	}
}
