/*
 * gcntri.c's shaders for the pixel part of programs (drawprog(6)),
 * from libmemdraw's list of operations on one number a pixel
 * (progscalar.c). AMD's Southern Islands instruction set manual has
 * the encodings.
 *
 * Scalar registers:
 *
 *	s0 s1	where the descriptors are, Gdesc words for each source
 *	s2 s3	where the uniforms are
 *	s4	what m0 has to be to interpolate
 *	s6 s7	the pixels left; exec has their neighbours in the blocks too
 *	s8	a source's descriptors, or a uniform past the first Nfast
 *	s24	the first Nfast uniforms
 *
 * Vector registers: v0 v1 the pixels' place in the triangle, then the
 * operations', then four more.
 *
 * Each wait is for all there is to wait for, at once: a load takes
 * little beside a texture read, and those mostly depend on each other.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include "../../libmemdraw/prog.h"
#include "gcn.h"

enum {
	Nfast	= 64,

	Stab	= 0,
	Suniforms	= 2,
	Sprim	= 4,
	Slive	= 6,
	Sdesc	= 8,
	Sfast	= 24,

	Vtemp	= 2,

	/* operands */
	Svcc	= 106,
	Sexec	= 126,
	Szero	= 128,
	Shalf	= 240,		/* 0.5 */
	Slit	= 255,		/* the next word */
	Sv	= 256,		/* a vector register */

	/* operations on vectors, as VOP3 has them */
	Vcmplt	= 1,
	Vcndmask	= 0x100,
	Vadd	= 0x103,
	Vsub	= 0x104,
	Vmul	= 0x108,
	Vmin	= 0x10F,
	Vmax	= 0x110,
	Vpack	= 0x12F,	/* two as half floats */
	Vmad	= 0x141,
	Vfract	= 0x1A0,
	Vfloor	= 0x1A4,
	Vexp	= 0x1A5,
	Vlog	= 0x1A7,
	Vrcp	= 0x1AA,
	Vrsq	= 0x1AE,
};

typedef struct Gc Gc;
struct Gc
{
	u32int	*k;
	int	tmp;	/* four vector registers */
};

static void
w1(Gc *c, u32int w)
{
	*c->k++ = w;
}

static void
loaded(Gc *c)
{
	w1(c, 0xBF8C0000);
}

static void
vop3(Gc *c, int op, int d, int neg, int a, int b, int e)
{
	w1(c, 0xD0000000 | op<<17 | d);
	w1(c, (u32int)neg<<29 | e<<18 | b<<9 | a);
}

static void
vmov(Gc *c, int d, int a)
{
	w1(c, 0x7E000200 | d<<17 | a);
}

static void
sload(Gc *c, int op, int d, int base, int off)
{
	w1(c, 0xC0000000 | op<<22 | d<<15 | base/2<<9 | 1<<8 | off);
}

/*
 * Operand a of an operation. An instruction reads one scalar register
 * at most, which *ns counts: others go by way of tmp+i.
 */
static int
source(Gc *c, Sarg a, int i, int *ns)
{
	int s;

	if(a.file == Sreg)
		return Sv + Vtemp + a.n;
	s = Sfast + a.n;
	if(a.n >= Nfast){
		s = Sdesc;
		sload(c, 0, s, Suniforms, a.n);
		loaded(c);
		vmov(c, c->tmp+i, s);
		return Sv + c->tmp+i;
	}
	if((*ns)++ == 0)
		return s;
	vmov(c, c->tmp+i, s);
	return Sv + c->tmp+i;
}

/* a in tmp+i, as it is, negated if it has to be */
static void
move(Gc *c, Sarg a, int i)
{
	int s, ns;

	ns = 0;
	s = source(c, a, i, &ns);
	if(s != Sv + c->tmp+i)
		vmov(c, c->tmp+i, s);
	if(a.neg){		/* v_xor_b32 with the sign */
		w1(c, 0x3A000000 | (c->tmp+i)<<17 | (c->tmp+i)<<9 | Slit);
		w1(c, 1U<<31);
	}
}

static void
alu(Gc *c, int op, Sop *o, int n)
{
	int i, s[3], neg, ns;

	neg = ns = 0;
	for(i = 0; i < 3; i++){
		s[i] = 0;
		if(i < n){
			s[i] = source(c, o->s[i], i, &ns);
			neg |= (o->s[i].neg != 0)<<i;
		}
	}
	vop3(c, op, Vtemp + o->d, neg, s[0], s[1], s[2]);
}

/* the block's other pixels less the ones a pixel takes for its own: a, b name both, two bits a pixel */
static void
across(Gc *c, Sop *o, int a, int b)
{
	move(c, o->s[0], 0);
	w1(c, 0xD8D48000 | a);		/* ds_swizzle_b32 */
	w1(c, (u32int)(c->tmp+1)<<24 | c->tmp);
	w1(c, 0xD8D48000 | b);
	w1(c, (u32int)(c->tmp+2)<<24 | c->tmp);
	loaded(c);
	vop3(c, Vsub, Vtemp + o->d, 0, Sv + c->tmp+2, Sv + c->tmp+1, 0);
}

static void
operation(Gc *c, Sop *o)
{
	int d, i, s, ns;

	d = Vtemp + o->d;
	switch(o->op){
	case Oin:
		for(i = 0; i < 2; i++)		/* v_interp_p1_f32, _p2_ */
			w1(c, 0xC8000000 | d<<18 | i<<16 | o->n/4<<10 | o->n%4<<8 | i);
		break;
	case Oadd:
		alu(c, Vadd, o, 2);
		break;
	case Omul:
		alu(c, Vmul, o, 2);
		break;
	case Omad:
		alu(c, Vmad, o, 3);
		break;
	case Omin:
		alu(c, Vmin, o, 2);
		break;
	case Omax:
		alu(c, Vmax, o, 2);
		break;
	case Ocmp:
		move(c, o->s[1], 1);
		move(c, o->s[2], 2);
		ns = 0;
		s = source(c, o->s[0], 0, &ns);
		vop3(c, Vcmplt, Svcc, o->s[0].neg != 0, s, Szero, 0);
		vop3(c, Vcndmask, d, 0, Sv + c->tmp+2, Sv + c->tmp+1, Svcc);
		break;
	case Oflr:
		alu(c, Vfloor, o, 1);
		break;
	case Ofrc:
		alu(c, Vfract, o, 1);
		break;
	case Orcp:
		alu(c, Vrcp, o, 1);
		break;
	case Orsq:
		alu(c, Vrsq, o, 1);
		break;
	case Olg2:
		alu(c, Vlog, o, 1);
		break;
	case Oex2:
		alu(c, Vexp, o, 1);
		break;
	case Okil:
		ns = 0;
		s = source(c, o->s[0], 0, &ns);
		vop3(c, Vcmplt, Svcc, o->s[0].neg != 0, s, Szero, 0);
		w1(c, 0x8A800000 | Slive<<16 | Svcc<<8 | Slive);	/* s_andn2_b64 */
		break;
	case Otex:
	case Otxl:
		move(c, o->s[0], 0);
		move(c, o->s[1], 1);
		if(o->op == Otxl){
			/* the protocol's level, k while z ≤ k+½: -⌊½-z⌋, and 0 for less or a NaN */
			move(c, o->s[2], 2);
			i = c->tmp+2;
			vop3(c, Vadd, i, 1<<0, Sv + i, Shalf, 0);
			vop3(c, Vfloor, i, 0, Sv + i, 0, 0);
			vop3(c, Vmax, i, 1<<0, Sv + i, Szero, 0);
		}
		sload(c, 3, Sdesc, Stab, o->n*Gdesc);
		sload(c, 2, Sdesc+8, Stab, o->n*Gdesc+8);
		loaded(c);
		w1(c, 0xF0000F00 | (o->op == Otxl ? 0x24 : 0x20)<<18);	/* image_sample_l or image_sample, all four */
		w1(c, (Sdesc+8)/4<<21 | Sdesc/4<<16 | d<<8 | c->tmp);
		loaded(c);
		break;
	case Oddx:
		across(c, o, 0<<0 | 0<<2 | 2<<4 | 2<<6, 1<<0 | 1<<2 | 3<<4 | 3<<6);
		break;
	case Oddy:
		across(c, o, 0<<0 | 1<<2 | 0<<4 | 1<<6, 2<<0 | 3<<2 | 2<<4 | 3<<6);
		break;
	}
}

/*
 * The shader for s, at most max words, into k: how many it has, or 0
 * if they are too many. *nv is how many vector registers it takes,
 * *kil whether it drops pixels.
 */
int
gcnprog(Progscalar *s, u32int *k, int max, int *nv, int *kil)
{
	Gc c;
	Sop *o;
	int i;

	c.k = k;
	c.tmp = Vtemp + s->nreg;
	*nv = c.tmp + 4;
	*kil = 0;
	if(*nv > 256)
		return 0;
	w1(&c, 0xBEFC0300 | Sprim);		/* s_mov_b32 m0 */
	w1(&c, 0xBE860400 | Sexec);		/* s_mov_b64 s[6:7], exec */
	w1(&c, 0xBEFE0A00 | Sexec);		/* s_wqm_b64 exec, exec */
	for(i = 0; i < Nfast && i < s->nuni; i += 16)
		sload(&c, 4, Sfast+i, Suniforms, i);
	loaded(&c);
	for(o = s->o; o < s->o + s->n; o++){
		if(c.k + 32 > k + max)
			return 0;
		if(o->op == Okil)
			*kil = 1;
		operation(&c, o);
	}
	if(c.k + 32 > k + max)
		return 0;
	for(i = 0; i < 4; i++)
		move(&c, s->out[i], i);
	vop3(&c, Vpack, c.tmp, 0, Sv + c.tmp, Sv + c.tmp+1, 0);
	vop3(&c, Vpack, c.tmp+1, 0, Sv + c.tmp+2, Sv + c.tmp+3, 0);
	w1(&c, 0xBEFE0400 | Slive);		/* s_mov_b64 exec, s[6:7] */
	w1(&c, 0xF8001C0F);			/* exp mrt0, done compr vm */
	w1(&c, (c.tmp+1)<<8 | c.tmp);
	w1(&c, 0xBF810000);			/* s_endpgm */
	return c.k - k;
}

/* the vertex shader that passes n fours on, into k; returns its words */
int
gcnpassvs(int n, u32int *k)
{
	Gc c;
	int i, v;

	c.k = k;
	for(i = 0; i <= n; i++){	/* buffer_load_dwordx4 v[4+4i:7+4i], v0, s[0:3], 0 idxen */
		w1(&c, 0xE0382000 | 16*i);
		w1(&c, (u32int)Szero<<24 | 0<<16 | (4+4*i)<<8 | 0);
	}
	loaded(&c);
	for(i = 0; i <= n; i++){	/* exp pos0, done; then exp param0 and on */
		v = 4+4*i;
		w1(&c, 0xF8000000 | (i == 0)<<11 | (i == 0 ? 12 : 32+i-1)<<4 | 0xF);
		w1(&c, (u32int)(v+3)<<24 | (v+2)<<16 | (v+1)<<8 | v);
	}
	loaded(&c);
	w1(&c, 0xBF810000);
	return c.k - k;
}
