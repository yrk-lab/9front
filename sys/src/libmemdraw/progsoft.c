#include <u.h>
#include <libc.h>
#include "flt.h"
#include "prog.h"

/*
 * The arithmetic of programs with integers, for machines whose kernel
 * can't use the FPU. See progflt.c.
 */

ulong
_progenter(void)
{
	return 0;
}

void
_progleave(ulong)
{
}

void
_progop(int op, u32int *d, u32int *a, u32int *b, u32int *c, int n)
{
	int i;

	for(i=0; i<n; i++)
		switch(op){
		case Omov:
			d[i] = a[i];
			break;
		case Oadd:
			d[i] = _fladd(a[i], b[i]);
			break;
		case Omul:
			d[i] = _flmul(a[i], b[i]);
			break;
		case Omad:
			d[i] = _fladd(_flmul(a[i], b[i]), c[i]);
			break;
		case Omin:
			d[i] = _flless(b[i], a[i]) ? b[i] : a[i];
			break;
		case Omax:
			d[i] = _flless(a[i], b[i]) ? b[i] : a[i];
			break;
		case Ocmp:
			d[i] = _flless(a[i], 0) ? b[i] : c[i];
			break;
		case Orcp:
			d[i] = _fldiv(Fone, a[i]);
			break;
		case Oflr:
			d[i] = _flflr(a[i]);
			break;
		case Ofrc:
			d[i] = _flsub(a[i], _flflr(a[i]));
			break;
		case Orsq:
			d[i] = _flrsq(a[i]);
			break;
		case Olg2:
			d[i] = _fllg2(a[i]);
			break;
		case Oex2:
			d[i] = _flex2(a[i]);
			break;
		}
}

void
_progdiv(u32int *d, u32int *a, u32int *b, int n)
{
	for(; n>0; n--)
		*d++ = _fldiv(*a++, *b++);
}

void
_progfix(vlong *d, u32int *a, int shift, int n)
{
	for(; n>0; n--)
		*d++ = _flfix(*a++, shift);
}
