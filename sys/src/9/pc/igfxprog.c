/*
 * igfxtri.c's shaders for the pixel part of programs (drawprog(6)),
 * from libmemdraw's list of operations on one number a pixel
 * (progscalar.c).
 *
 * A thread takes 16 pixels, with two registers for a number, or if
 * the 128 there are do not do, 8 with one. Its registers, in order:
 *
 *	g0 g1	the header
 *	bary	the pixels' place in the triangle, two numbers
 *	depth	on Gen6, if the program has kil: the pixels' own
 *	push	the uniforms, eight a register: State+Spush's
 *	setup	the passed-on values' planes, two a register: npass pairs
 *	temp	the operations'
 *	tmp	one more
 *
 * The flag f0.0 is cmp's, f0.1 has the pixels that kil dropped.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"
#include "../../libmemdraw/prog.h"
#include "igfx3d.h"

enum {
	Nkern	= 32,

	Fnull	= 0x00,	/* architecture registers */
	Fflag	= 0x30,

	/* Ofmath's functions */
	Minv	= 1<<24,
	Mlog	= 2<<24,
	Mexp	= 3<<24,
	Mrsq	= 5<<24,
};

typedef struct Kc Kc;
struct Kc
{
	u32int	*k;
	int	es;	/* log2 of the pixels in a thread */
	int	w;	/* registers for a number */
	int	push, setup, temp, tmp;
	int	depth;	/* the pixels' own, or 0 */
};

static Kern	kerns[Nkern];
static ulong	tick;

static Op
null(void)
{
	Op o;

	o = igop(Farf, Fnull, 0, Rvec8);
	return o;
}

static Op
typed(Op o, int type)
{
	o.type = type;
	return o;
}

/* an operation's result, or temporary register, n */
static Op
result(Kc *c, int n)
{
	return grf(c->temp + n*c->w, 0, 0);
}

static Op
source(Kc *c, Sarg a)
{
	Op o;

	if(a.file == Suni)
		o = grf(c->push + a.n/8, a.n%8*4, Rscalar);
	else
		o = grf(c->temp + a.n*c->w, 0, Rvec8);
	o.neg = a.neg;
	return o;
}

/* for all the thread's pixels; mod: more bits of the first word */
static void
alu(Kc *c, int op, u32int mod, Op d, Op a, Op b)
{
	c->k = iginst(c->k, op, c->es, 0, d, a, b);
	c->k[-4] |= mod;
}

/* the last instruction's flag is f0.1 */
static void
flag1(u32int *k)
{
	if(ig.gen->gen == 6)
		k[-2] |= 1<<25;
	else
		k[-3] |= 1<<0;
}

/* the last instruction is for all channels, whether or not they run */
void
nomask(u32int *k)
{
	if(ig.gen->gen == 6)
		k[-4] |= 1<<9;
	else
		k[-3] |= 1<<2;
}

/* the same for one channel, whether it runs or not, of 16-bit numbers */
static void
one(Kc *c, int op, Op d, Op a, Op b)
{
	c->k = iginst(c->k, op, 0, 0, typed(d, Tuw), typed(a, Tuw), b.file == Farf ? b : typed(b, Tuw));
	nomask(c->k);
}

/*
 * Gen6 has these for eight pixels at a time, and takes neither a
 * uniform nor a negated operand.
 */
static void
math(Kc *c, u32int fn, Op d, Op a)
{
	int i;

	if(ig.gen->gen > 6){
		alu(c, Ofmath, fn, d, a, null());
		return;
	}
	if(a.region != Rvec8 || a.neg){
		alu(c, Ofmov, 0, grf(c->tmp, 0, 0), a, none);
		a = grf(c->tmp, 0, Rvec8);
	}
	for(i = 0; i < c->w; i++){
		c->k = iginst(c->k, Ofmath, 3, i, d, a, null());
		c->k[-4] |= fn;
		d.nr++;
		a.nr++;
	}
}

/*
 * The lower pixels of a block less the upper: its four are together, so
 * vectors of four with the parts z w z w and x y x y.
 */
static void
ddy(Kc *c, Op d, Op a)
{
	int i;
	Op b;

	b = a;
	b.neg ^= 1;
	a.region = 3<<5 | 3<<2 | 2;
	a.sub = 3<<2 | 2;
	b.region = 3<<5 | 1<<2 | 0;
	b.sub = 1<<2 | 0;
	for(i = 0; i < c->w; i++){
		c->k = iginst(c->k, Ofadd, 3, i, d, a, b);
		c->k[-4] |= Align16;
		c->k[-3] |= 0xF<<16;		/* all four parts */
		d.nr++;
		a.nr++;
		b.nr++;
	}
}

/*
 * Texels of source o->n at o->s[0] and s[1]. The level of txl is that of
 * the protocol, k while z ≤ k+½, whatever the sampler rounds: -⌊½-z⌋,
 * and 0 for less or what is not a number.
 */
static void
texels(Kc *c, Sop *o)
{
	int m, lod;
	Op z;

	m = 2;
	lod = 0;
	if(o->op == Otxl){
		lod = ig.gen->gen == 6 ? m + 4*c->w : m;
		if(ig.gen->gen != 6)
			m += c->w;
		z = source(c, o->s[2]);
		z.neg ^= 1;
		alu(c, Ofadd, 0, grf(c->tmp, 0, 0), z, imm);
		c->k[-1] = fu(0.5);
		z = grf(c->tmp, 0, Rvec8);
		alu(c, Ofrndd, 0, grf(c->tmp, 0, 0), z, none);
		z.neg = 1;
		alu(c, Ofsel, Cge, mrf(lod), z, imm);
		c->k[-1] = fu(0);
	}
	alu(c, Ofmov, 0, mrf(m), source(c, o->s[0]), none);
	alu(c, Ofmov, 0, mrf(m+c->w), source(c, o->s[1]), none);
	c->k = ig.gen->sample(c->k, c->es, lod != 0, o->n, 1+o->n, c->temp + o->d*c->w);
}

static void
operation(Kc *c, Sop *o)
{
	Op d, a, b, t;

	d = result(c, o->d);
	if(o->op != Oin)
		a = source(c, o->s[0]);
	if(o->s[1].file != Snone)
		b = source(c, o->s[1]);
	t = grf(c->tmp, 0, 0);
	switch(o->op){
	case Oin:
		c->k = pln(c->k, c->es, d, c->setup + o->n/2, o->n%2*16, 2);
		break;
	case Oadd:
		alu(c, Ofadd, 0, d, a, b);
		break;
	case Omul:
		alu(c, Ofmul, 0, d, a, b);
		break;
	case Omad:
		alu(c, Ofmul, 0, t, a, b);
		t.region = Rvec8;
		alu(c, Ofadd, 0, d, t, source(c, o->s[2]));
		break;
	case Omin:
		alu(c, Ofsel, Cl, d, a, b);
		break;
	case Omax:
		alu(c, Ofsel, Cge, d, a, b);
		break;
	case Ocmp:
		alu(c, Ofcmp, Cl, null(), a, imm);
		c->k[-1] = 0;
		alu(c, Ofsel, Pflag, d, b, source(c, o->s[2]));
		break;
	case Oflr:
		alu(c, Ofrndd, 0, d, a, none);
		break;
	case Ofrc:
		alu(c, Offrc, 0, d, a, none);
		break;
	case Orcp:
		math(c, Minv, d, a);
		break;
	case Orsq:
		math(c, Mrsq, d, a);
		break;
	case Olg2:
		math(c, Mlog, d, a);
		break;
	case Oex2:
		math(c, Mexp, d, a);
		break;
	case Okil:
		/* those dropped before stay so: only the others are looked at */
		alu(c, Ofcmp, Cl|Pflag|Pinv, null(), a, imm);
		c->k[-1] = 0;
		flag1(c->k);
		break;
	case Otex:
	case Otxl:
		texels(c, o);
		break;
	case Oddx:
		/* of each two pixels of a row the second less the first */
		b = a;
		b.neg ^= 1;
		b.region = Rtwice;
		a.region = Rtwice;
		a.sub = 4;
		alu(c, Ofadd, 0, d, a, b);
		break;
	case Oddy:
		ddy(c, d, a);
		break;
	}
}

/* the colour, and the end */
static void
finish(Kc *c, Kern *kn)
{
	int i, m;
	Op h;

	m = 2;
	if(kn->kil && ig.gen->gen == 6){
		/* a header, with the pixels that are left in its last word but one's lower half */
		h = grf(1, 28, 0);
		one(c, Ofnot, grf(c->tmp, 0, 0), igop(Farf, Fflag, 2, Rscalar), none);
		one(c, Ofand, h, h, grf(c->tmp, 0, 0));
		for(i = 0; i < 2; i++){
			c->k = iginst(c->k, Ofmov, 3, 0, typed(mrf(m++), Tud), typed(grf(i, 0, Rvec8), Tud), none);
			nomask(c->k);
		}
	}
	for(i = 0; i < 4; i++){
		alu(c, Ofmov, 0, mrf(m), source(c, kn->s->out[i]), none);
		m += c->w;
	}
	if(c->depth != 0){
		alu(c, Ofmov, 0, mrf(m), grf(c->depth, 0, Rvec8), none);
		m += c->w;
	}
	c->k = ig.gen->rtwrite(c->k, c->es, m-2, kn->kil);
	for(i = 0; i < 8; i++){		/* the EU prefetches past the end */
		c->k[0] = Ofnop;
		c->k[1] = c->k[2] = c->k[3] = 0;
		c->k += 4;
	}
}

/* the shader of kn->s, or -1 */
static int
mkkern(Kern *kn, int npass)
{
	Kc c;
	Sop *o;
	int i, n;

	kn->kil = 0;
	for(i = 0; i < kn->s->n; i++)
		if(kn->s->o[i].op == Okil)
			kn->kil = 1;
	for(c.w = 2; ; c.w = 1){
		c.push = 2 + 2*c.w;
		c.depth = 0;
		if(kn->kil && ig.gen->gen == 6){	/* which then writes what depth the shader returns */
			c.depth = c.push;
			c.push += c.w;
		}
		c.setup = c.push + (kn->s->nuni+7)/8;
		c.temp = c.setup + 2*(npass > 0 ? npass : 1);
		c.tmp = c.temp + kn->s->nreg*c.w;
		if(c.tmp + c.w <= (ig.gen->gen == 6 ? 128 : 112))	/* igfx9.c's Mrf */
			break;
		if(c.w == 1)
			return -1;
	}
	n = 4*(6*kn->s->n + 32);	/* no operation takes more than six */
	kn->k = malloc(n*sizeof(u32int));
	if(kn->k == nil)
		return -1;
	c.es = 2+c.w;
	c.k = kn->k;
	kn->wide = c.w == 2;
	kn->setup = c.push;
	if(kn->kil){
		one(&c, Ofmov, igop(Farf, Fflag, 2, 0), imm, none);
		c.k[-1] = 0;
	}
	for(o = kn->s->o; o < kn->s->o + kn->s->n; o++)
		operation(&c, o);
	finish(&c, kn);
	kn->n = c.k - kn->k;
	return kn->n*sizeof(u32int) <= Kernsz ? 0 : -1;
}

/* the shader for p's pixel part, swap as in Kern, or nil */
Kern*
progkern(Memprog *p, ulong swap)
{
	Kern *kn, *o;
	int n;

	n = Pins*p->npix;
	o = kerns;
	for(kn = kerns; kn < kerns+Nkern; kn++){
		if(kn->k != nil && kn->nw == n && kn->swap == swap
		&& kn->npass == p->npass && kn->nsrc == p->nsrc
		&& kn->narg == p->narg && kn->nkonst == p->n[Hconst]
		&& memcmp(kn->w, p->ins[1], n*sizeof(u32int)) == 0){
			kn->used = ++tick;
			return kn;
		}
		if(kn->used < o->used)
			o = kn;
	}
	kn = o;
	free(kn->w);
	free(kn->s);
	free(kn->k);
	memset(kn, 0, sizeof *kn);
	kn->w = malloc(n*sizeof(u32int));
	kn->s = _progscalar(p, swap, Maxpush);
	if(kn->w == nil || kn->s == nil || mkkern(kn, p->npass) < 0){
		free(kn->w);
		free(kn->s);
		free(kn->k);
		memset(kn, 0, sizeof *kn);
		return nil;
	}
	memmove(kn->w, p->ins[1], n*sizeof(u32int));
	kn->nw = n;
	kn->swap = swap;
	kn->npass = p->npass;
	kn->nsrc = p->nsrc;
	kn->narg = p->narg;
	kn->nkonst = p->n[Hconst];
	kn->used = ++tick;
	return kn;
}
