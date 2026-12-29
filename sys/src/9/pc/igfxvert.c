/*
 * igfxtri.c's shaders for the vertex part of programs (drawprog(6)).
 *
 * A thread takes two vertices: a register is four numbers of each, the
 * program's own registers are the thread's, and most of its operations
 * are one instruction. Its registers, in order:
 *
 *	g0	the header
 *	push	Vkern.uni's, two a register, the same for both vertices
 *	in	the fields, by pairs
 *	temp	the program's
 *	pos, out, addr	its results
 *	tmp	four more
 *
 * A computed arg is read from memory, where all of them are.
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

	/* Ofmath's functions */
	Minv	= 1<<24,
	Mlog	= 2<<24,
	Mexp	= 3<<24,
	Mrsq	= 5<<24,

	/* where a field's part comes from */
	Cfield	= 1,
	Czero	= 2,
	Cone	= 3,
};

typedef struct Kc Kc;
struct Kc
{
	u32int	*k;
	Vkern	*v;
	int	push, in, temp, pos, out, addr, tmp;
};

static Vkern	kerns[Nkern];
static ulong	tick;

/* the parts of register nr in the order swz; both vertices' own */
static Op
vec(int nr, int swz)
{
	Op o;

	o = grf(nr, swz & 15, 3<<5 | swz>>4);
	return o;
}

/* uniform n: the same four for both */
static Op
uniform(Kc *c, int n, int swz)
{
	Op o;

	o = grf(c->push + n/2, n%2<<4 | swz & 15, swz>>4);
	return o;
}

/* the parts in mask of register nr, as a result */
static Op
part(int nr, int mask)
{
	return grf(nr, mask, 0);
}

static Op
typed(Op o, int type)
{
	o.type = type;
	return o;
}

static void
alu(Kc *c, int op, u32int mod, Op d, Op a, Op b)
{
	c->k = iginst(c->k, op, 3, 0, d, a, b);
	c->k[-4] |= Align16 | mod;
}

/* the uniform that holds arg or constant reg; Vkern.nuni is how many there are */
static int
unino(Vkern *v, int file, int reg)
{
	int i;

	for(i = 0; i < v->nuni; i++)
		if(v->uni[i].file == file && v->uni[i].reg == reg)
			return i;
	if(i == Maxvuni)
		return -1;
	v->uni[i].file = file;
	v->uni[i].reg = reg;
	v->nuni++;
	return i;
}

/* the j'th operand s of an instruction */
static Op
source(Kc *c, u32int s, int j)
{
	Op o;
	int swz, t, a;

	swz = s>>4 & 0xFF;
	switch(SFILE(s)){
	case Rtemp:
		o = vec(c->temp + REG(s), swz);
		break;
	case Rin:
		o = vec(c->in + REG(s), swz);
		break;
	default:
		if((s & Orel) == 0){
			o = uniform(c, unino(c->v, SFILE(s), REG(s)), swz);
			break;
		}
		/* addr is whole, and so is the sum if it is of an arg at all */
		t = c->tmp + j;
		a = SADDR(s)*0x55;
		alu(c, Ofadd, 0, part(t, 15), vec(c->addr, a), imm);
		c->k[-1] = fu(REG(s));
		c->k = ig.gen->pull(c->k, t, t);
		o = vec(t, swz);
		break;
	}
	o.neg = (s & Oneg) != 0;
	return o;
}

/* Gen6 has these for eight numbers that are all wanted, not negated */
static void
math(Kc *c, u32int fn, Op d, Op a)
{
	alu(c, Ofmov, 0, part(c->tmp+3, 15), a, none);
	c->k = iginst(c->k, Ofmath, 3, 0, grf(c->tmp+3, 0, 0), grf(c->tmp+3, 0, Rvec8),
		igop(Farf, 0, 0, Rvec8));
	c->k[-4] |= fn;
	alu(c, Ofmov, 0, d, vec(c->tmp+3, Straight), none);
}

static void
operation(Kc *c, u32int *w)
{
	Op d, a, b, e;
	int op, mask, n, sw;

	op = OP(w[0]);
	mask = DMASK(w[0]);
	n = _opinfo[op].nsrc;
	switch(DFILE(w[0])){
	default:
		d = part(c->temp + REG(w[0]), mask);
		break;
	case Rpos:
		d = part(c->pos, mask);
		break;
	case Rout:
		d = part(c->out + REG(w[0]), mask);
		break;
	case Raddr:
		d = part(c->addr, mask);
		break;
	}
	a = source(c, w[1], 0);
	b = e = none;
	if(n > 1)
		b = source(c, w[2], 1);
	if(n > 2)
		e = source(c, w[3], 2);
	if(_opinfo[op].reads == 1){	/* its first part, for all of the result */
		sw = SORDER(w[1], 0)*0x55;
		a.sub = a.sub & ~15 | sw & 15;
		a.region = a.region & ~15 | sw>>4;
	}
	switch(op){
	case Omov:
		alu(c, Ofmov, 0, d, a, none);
		break;
	case Oadd:
		alu(c, Ofadd, 0, d, a, b);
		break;
	case Omul:
		alu(c, Ofmul, 0, d, a, b);
		break;
	case Omad:
		alu(c, Ofmul, 0, part(c->tmp+3, mask), a, b);
		alu(c, Ofadd, 0, d, vec(c->tmp+3, Straight), e);
		break;
	case Odp3:
		alu(c, Ofdp3, 0, d, a, b);
		break;
	case Odp4:
		alu(c, Ofdp4, 0, d, a, b);
		break;
	case Omin:
		alu(c, Ofsel, Cl, d, a, b);
		break;
	case Omax:
		alu(c, Ofsel, Cge, d, a, b);
		break;
	case Ocmp:
		alu(c, Ofcmp, Cl, igop(Farf, 0, mask, 0), a, imm);
		c->k[-1] = 0;
		alu(c, Ofsel, Pflag, d, b, e);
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
	}
	if(DFILE(w[0]) == Raddr)
		alu(c, Ofrndd, 0, d, vec(c->addr, Straight), none);
}

/*
 * The position is in pixels, times w. The clipper keeps what is within
 * w either way, and the viewport makes pixels of that again: Vscale of
 * them, round Vmid. Uniform 0 is what to add for x and for y, times w,
 * and 1/Vscale.
 */
static void
finish(Kc *c, u32int *set)
{
	int i, n, m;

	alu(c, Ofmul, 0, part(c->tmp, 3), vec(c->pos, 0xFF), uniform(c, 0, Straight));
	alu(c, Ofadd, 0, part(c->pos, 3), vec(c->pos, Straight), vec(c->tmp, Straight));
	alu(c, Ofmul, 0, part(c->pos, 3), vec(c->pos, Straight), uniform(c, 0, 0xAA));

	/* the entry: a header of zeros, the position, the values; an even number of all */
	alu(c, Ofmov, 0, igop(Fmrf, 1, 15, 0), imm, none);
	c->k[-1] = 0;
	alu(c, Ofmov, 0, igop(Fmrf, 2, 15, 0), vec(c->pos, Straight), none);
	m = 3;
	n = c->v->npass > 0 ? c->v->npass : 1;
	for(i = 0; i < n + n%2; i++, m++){
		if(i < c->v->npass && set[i] != 0)
			alu(c, Ofmov, 0, igop(Fmrf, m, set[i], 0), vec(c->out + i, Straight), none);
		if(i < c->v->npass && set[i] == 15)
			continue;
		alu(c, Ofmov, 0, igop(Fmrf, m, i < c->v->npass ? 15 & ~set[i] : 15, 0), imm, none);
		c->k[-1] = 0;
	}
	c->k = ig.gen->vwrite(c->k, m);
	for(i = 0; i < 8; i++){		/* the EU prefetches past the end */
		c->k[0] = Ofnop;
		c->k[1] = c->k[2] = c->k[3] = 0;
		c->k += 4;
	}
}

/* field f, as a vertex element: its two words but for the offset's place */
static void
element(u32int *e, u32int f)
{
	static int flt[] = { 0x0D8, 0x085, 0x040, 0x000 };	/* R32_FLOAT to R32G32B32A32_FLOAT */
	static int fix[] = { 0x0F8, 0x095, 0x045, 0x007 };	/* the same of integers, SSCALED */
	int n, i, fmt;

	n = f>>24;
	switch(f>>16 & 0xFF){
	default:
		fmt = flt[n-1];
		break;
	case Ffixed:
		fmt = fix[n-1];
		break;
	case Fcolour:
		fmt = R8G8B8A8;
		break;
	}
	e[0] = 1<<25 | fmt<<16 | f & 0xFFFF;
	e[1] = 0;
	for(i = 0; i < 4; i++)
		e[1] |= (i < n ? Cfield : i == 3 ? Cone : Czero)<<28-4*i;
}

/* the shader of p's vertex part, or -1 */
static int
mkvkern(Vkern *v, Memprog *p)
{
	Kc c;
	u32int *w, set[Maxvpass];
	int i, j, n, f;

	v->rel = 0;
	unino(v, -1, 0);
	unino(v, -1, 1);
	memset(set, 0, sizeof set);
	for(i = 0; i < p->nvert; i++){
		w = p->ins[0] + i*Pins;
		if(DFILE(w[0]) == Rout && REG(w[0]) < Maxvpass)
			set[REG(w[0])] |= DMASK(w[0]);
		n = _opinfo[OP(w[0])].nsrc;
		for(j = 1; j <= n; j++){
			f = SFILE(w[j]);
			if(f != Rarg && f != Rconst)
				continue;
			if(w[j] & Orel)
				v->rel = 1;
			else if(unino(v, f, REG(w[j])) < 0)
				return -1;
		}
	}
	c.v = v;
	c.push = 1;
	c.in = c.push + (v->nuni+1)/2;
	c.temp = c.in + (v->nfield+1)/2*2;
	c.pos = c.temp + p->ntemp[0];
	c.out = c.pos + 1;
	c.addr = c.out + p->n[Hpass];
	c.tmp = c.addr + 1;
	if(c.tmp + 4 > (ig.gen->gen == 6 ? 128 : 112))	/* igfx9.c's Mrf */
		return -1;
	/* none takes more than 5, with 6 for each arg from memory */
	n = 4*(8*p->nvert + p->n[Hfield] + 2*Maxvpass + 32);
	if(v->rel)
		n += 4*18*p->nvert;
	v->k = malloc(n*sizeof(u32int));
	if(v->k == nil)
		return -1;
	c.k = v->k;
	if(p->n[Hfield] == 0){
		v->elem[0] = 1<<25;
		v->elem[1] = Czero*0x11110000;
	}
	for(i = 0; i < p->n[Hfield]; i++){
		element(&v->elem[2*i], p->field[i]);
		switch(p->field[i]>>16 & 0xFF){
		case Ffixed:
			alu(&c, Ofmul, 0, part(c.in+i, (1<<(p->field[i]>>24))-1),
				vec(c.in+i, Straight), uniform(&c, 1, 0));
			break;
		case Fcolour:	/* its bytes are A B G R */
			alu(&c, Ofmov, 0, part(c.in+i, 15), vec(c.in+i, 0x1B), none);
			break;
		}
	}
	for(i = 0; i < p->nvert; i++)
		operation(&c, p->ins[0] + i*Pins);
	finish(&c, set);
	v->n = c.k - v->k;
	return v->n*sizeof(u32int) <= Vkernsz ? 0 : -1;
}

/* the shader for p's vertex part, or nil */
Vkern*
vertkern(Memprog *p)
{
	Vkern *v, *o;
	u32int *w;
	int i, n;

	w = p->ins[0];
	n = Pins*p->nvert;
	if(p->n[Hfield] > Maxvfield || p->n[Hpass] > Maxvpass || p->vsize > Maxvpitch)
		return nil;
	for(i = 0; i < p->n[Hfield]; i++)
		if((p->field[i] & 0xFFFF) >= Maxvpitch)
			return nil;
	o = kerns;
	for(v = kerns; v < kerns+Nkern; v++){
		if(v->k != nil && v->nw == n && v->npass == p->n[Hpass] && v->nf == p->n[Hfield]
		&& memcmp(v->w, p->field, v->nf*sizeof(u32int)) == 0
		&& memcmp(v->w + v->nf, w, n*sizeof(u32int)) == 0){
			v->used = ++tick;
			return v;
		}
		if(v->used < o->used)
			o = v;
	}
	v = o;
	free(v->w);
	free(v->k);
	memset(v, 0, sizeof *v);
	v->nf = p->n[Hfield];
	v->nfield = v->nf > 0 ? v->nf : 1;
	v->npass = p->n[Hpass];
	v->nw = n;
	v->w = malloc((v->nf + n)*sizeof(u32int));
	if(v->w == nil || mkvkern(v, p) < 0){
		free(v->w);
		free(v->k);
		memset(v, 0, sizeof *v);
		return nil;
	}
	memmove(v->w, p->field, v->nf*sizeof(u32int));
	memmove(v->w + v->nf, w, n*sizeof(u32int));
	v->used = ++tick;
	return v;
}

/* what v takes for p with these args, to u: the vertices moved by dx, dy */
void
vertpush(Vkern *v, Memprog *p, u32int *arg, double dx, double dy, u32int *u)
{
	int i;

	memset(u, 0, 4*Maxvuni*sizeof(u32int));
	u[0] = fu(dx - Vmid);
	u[1] = fu(dy - Vmid);
	u[2] = fu(1.0/Vscale);
	u[4] = fu(1.0/65536);
	for(i = 2; i < v->nuni; i++)
		memmove(u+4*i, (v->uni[i].file == Rarg ? arg : p->konst) + 4*v->uni[i].reg, 4*sizeof(u32int));
}

/* the thread's header, to message register m */
u32int*
threadhead(u32int *k, int m)
{
	k = iginst(k, Ofmov, 3, 0, typed(mrf(m), Tud), typed(grf(0, 0, Rvec8), Tud), none);
	nomask(k);
	return k;
}

/* the numbers in register a, as integers, to the first parts of message register m */
u32int*
argno(u32int *k, int m, int a)
{
	k = iginst(k, Ofmov, 3, 0, typed(igop(Fmrf, m, 1, 0), Td), vec(a, Straight), none);
	k[-4] |= Align16;
	k = iginst(k, Ofmov, 3, 0, typed(igop(Fmrf, m, 14, 0), Td), typed(imm, Td), none);
	k[-4] |= Align16;
	k[-1] = 0;
	return k;
}

/* Noback and Nofront, as Gen6 and Gen9 number them */
int
cullmode(Call *c)
{
	switch(c->mode & Cullmask){
	case Noback:
		return 3;
	case Nofront:
		return 2;
	}
	return 1;
}

/* c's vertex part in the slot, but for what each generation has its own way */
void
vertstate(Call *c)
{
	float *f;

	memmove(gpage(Vbuf), c->vert->k, c->vert->n*sizeof(u32int));
	memmove(gpage(Vbuf + Vpush), c->vpush, sizeof c->vpush);
	if(c->vert->rel)
		memmove(gpage(Vbuf + Vargs), c->args, c->narg*sizeof(u32int));
	f = gpage(State + Svp);		/* what x, y, z are multiplied by, and what is added */
	f[0] = f[1] = Vscale;
	f[2] = c->zs;
	f[3] = f[4] = Vmid;
	f[5] = c->zb;
}
