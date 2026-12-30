#include <u.h>
#include <libc.h>
#include "flt.h"

/*
 * float32 arithmetic with integers only, for programs where the FPU
 * can't be used or trusted to be the same everywhere. A float is its
 * bits. Results are rounded to nearest, halves to even; _flrsq is two
 * such steps. A number too small for a normal float32 is 0, going in and
 * coming out.
 */

enum
{
	Fsign	= 1U<<31,
	Finf	= 0x7F800000,
	Fnan	= 0x7FC00000,
};

#define	EXP(a)	((int)((a)>>23 & 0xFF))
#define	MANT(a)	(((a) & 0x7FFFFF) | 0x800000)
#define	ISNAN(a)	(((a) & ~Fsign) > Finf)

/* ±m·2^e */
static u32int
pack(u32int s, uvlong m, int e)
{
	uvlong low;
	int n;

	if(m == 0)
		return s;
	for(n = 0; m>>(24+n) != 0; n++)
		;
	if(n > 0){
		low = m & (((uvlong)1<<n) - 1);
		m >>= n;
		if(low > (uvlong)1<<(n-1) || low == (uvlong)1<<(n-1) && (m&1))
			m++;
		if(m == 1<<24){
			m >>= 1;
			n++;
		}
	}else
		while(m < 1<<23){
			m <<= 1;
			n--;
		}
	e += n + 150;
	if(e >= 255)
		return s | Finf;
	if(e <= 0)
		return s;
	return s | (u32int)e<<23 | (u32int)m & 0x7FFFFF;
}

int
_flfinite(u32int a)
{
	return EXP(a) != 255;
}

u32int
_flneg(u32int a)
{
	return a ^ Fsign;
}

u32int
_fladd(u32int a, u32int b)
{
	uvlong ma, mb;
	u32int t;
	int d;

	if(ISNAN(a) || ISNAN(b))
		return Fnan;
	if((b & ~Fsign) > (a & ~Fsign)){
		t = a;
		a = b;
		b = t;
	}
	if(EXP(a) == 255){
		if(EXP(b) == 255 && a != b)
			return Fnan;
		return a;
	}
	if(EXP(b) == 0){
		if(EXP(a) == 0)
			return a & b & Fsign;
		return a;
	}
	d = EXP(a) - EXP(b);
	ma = (uvlong)MANT(a)<<38;
	mb = (uvlong)MANT(b)<<38;
	if(d > 62)
		mb = 1;
	else if(d > 0)
		mb = mb>>d | ((mb & (((uvlong)1<<d) - 1)) != 0);
	if((a^b) & Fsign){
		if(ma == mb)
			return 0;
		ma -= mb;
	}else
		ma += mb;
	return pack(a & Fsign, ma, EXP(a) - 150 - 38);
}

u32int
_flsub(u32int a, u32int b)
{
	return _fladd(a, _flneg(b));
}

u32int
_flmul(u32int a, u32int b)
{
	u32int s;

	if(ISNAN(a) || ISNAN(b))
		return Fnan;
	s = (a^b) & Fsign;
	if(EXP(a) == 255 || EXP(b) == 255){
		if(EXP(a) == 0 || EXP(b) == 0)
			return Fnan;
		return s | Finf;
	}
	if(EXP(a) == 0 || EXP(b) == 0)
		return s;
	return pack(s, (uvlong)MANT(a)*MANT(b), EXP(a) + EXP(b) - 300);
}

u32int
_fldiv(u32int a, u32int b)
{
	uvlong n, q;
	u32int s;

	if(ISNAN(a) || ISNAN(b))
		return Fnan;
	s = (a^b) & Fsign;
	if(EXP(a) == 255)
		return EXP(b) == 255 ? Fnan : s | Finf;
	if(EXP(b) == 255)
		return s;
	if(EXP(b) == 0)
		return EXP(a) == 0 ? Fnan : s | Finf;
	if(EXP(a) == 0)
		return s;
	n = (uvlong)MANT(a)<<38;
	q = n/MANT(b);
	if(q*MANT(b) != n)
		q |= 1;
	return pack(s, q, EXP(a) - EXP(b) - 38);
}

/*
 * ⌊√n⌋, for n from 2⁶¹ to 2⁶³: Newton's steps, from above, each of
 * which doubles the bits that are right
 */
static uvlong
root(uvlong n)
{
	uvlong r;

	r = (n>>32) + (1<<30);
	r = (r + n/r)>>1;
	r = (r + n/r)>>1;
	r = (r + n/r)>>1;
	if(r*r > n)
		r--;
	return r;
}

/* 1/√a, each of the two rounded; of a number below 0, not a number */
u32int
_flrsq(u32int a)
{
	uvlong m, r;
	int e;

	if(ISNAN(a))
		return Fnan;
	if(EXP(a) == 0)
		return Finf;
	if(a & Fsign)
		return Fnan;
	if(EXP(a) == 255)
		return 0;
	m = MANT(a);
	e = EXP(a) - 150;
	if(e & 1){
		m <<= 1;
		e--;
	}
	/* √(m·2³⁸) has 31 bits; one more tells whether it is less than the root */
	m <<= 38;
	r = root(m);
	r = r<<1 | (r*r != m);
	return _fldiv(Fone, pack(0, r, e/2 - 19 - 1));
}

u32int
_flflr(u32int a)
{
	u32int m;
	int e;

	e = EXP(a) - 127;
	if(e >= 23)
		return ISNAN(a) ? Fnan : a;
	if(EXP(a) == 0)
		return a & Fsign;
	if(e < 0)
		return a & Fsign ? 0xBF800000 : 0;	/* -1 */
	m = (1U<<(23-e)) - 1;
	if((a & m) == 0)
		return a;
	if(a & Fsign)
		a += m;
	return a & ~m;
}


/* is a below b? Not if either is not a number */
int
_flless(u32int a, u32int b)
{
	if(ISNAN(a) || ISNAN(b))
		return 0;
	if(EXP(a) == 0)
		a = 0;
	if(EXP(b) == 0)
		b = 0;
	if((a^b) & Fsign)
		return (a & Fsign) != 0;
	if(a & Fsign)
		return a > b;
	return a < b;
}

/*
 * a·2^n as a whole number, to nearest, halves up, and held within
 * ±2⁶²; not a number is 0
 */
vlong
_flfix(u32int a, int n)
{
	vlong m;
	int e;

	if(ISNAN(a) || EXP(a) == 0)
		return 0;
	m = MANT(a);
	if(a & Fsign)
		m = -m;
	e = EXP(a) - 150 + n;
	if(e > 38)
		return a & Fsign ? -((vlong)1<<62) : (vlong)1<<62;
	if(e >= 0)
		return m * ((vlong)1<<e);
	if(e < -30)
		return 0;
	return (m + ((vlong)1<<(-e-1))) >> -e;
}

/* m·2^e */
u32int
_flflt(vlong m, int e)
{
	if(m < 0)
		return pack(Fsign, -m, e);
	return pack(0, m, e);
}

/*
 * the nearest half float to a, of two the even one: 11 bits, the last
 * no less than 2^-24, and infinite from 65520 up
 */
ushort
_fltohalf(u32int a)
{
	u32int s, m, r;
	int e, n;

	s = a>>16 & 0x8000;
	a &= ~Fsign;
	if(a > Finf)
		return 0x7E00;
	if(a >= 0x477FF000)
		return s | 0x7C00;
	e = EXP(a);
	if(e < 102)
		return s;
	n = 13;		/* bits that go */
	m = MANT(a);
	if(e < 113)
		n = 126 - e;
	else
		m += (u32int)(e-113)<<23;	/* a carry goes on into the exponent */
	r = m & (1<<n)-1;
	m >>= n;
	if(r > 1<<(n-1) || r == 1<<(n-1) && (m&1))
		m++;
	return s | m;
}

/* the half float h */
u32int
_flofhalf(ushort h)
{
	u32int s, m;
	int e;

	s = (u32int)(h & 0x8000)<<16;
	e = h>>10 & 31;
	m = h & 0x3FF;
	if(e == 31)
		return m != 0 ? Fnan : s | Finf;
	if(e == 0)
		return s | _flflt(m, -24);
	return s | (e+112)<<23 | m<<13;
}
