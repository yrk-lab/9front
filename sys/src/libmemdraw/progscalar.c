#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "prog.h"

/*
 * A part of a program for progrun.c, or for a GPU whose instructions
 * take one number a pixel or vertex, not four: each of its instructions
 * as one for each part of the result, the result in a register of its
 * own, from a pool that starts at 0. There are no jumps, so a value is
 * used up at the last place that names it, and its register is free from
 * there on.
 *
 * The changes made to it: a mov is only another name for what it
 * copies; what nothing uses is left out; dp3 and dp4 are mul and mad;
 * a passed-on value is brought in (Oin) where it is first used, and the
 * fields of a vertex before all else. For a GPU, u and v of a source are
 * moved to its corner and divided by its size. For progrun.c, what is the
 * same for all vertices or pixels comes first, to be done once.
 */

enum
{
	Maxregs	= 256,	/* more than any GPU has */
};

typedef struct Comp Comp;
struct Comp
{
	Memprog	*p;
	int	part;	/* 0 vertex, 1 pixel */
	Progscalar	*s;
	int	cpu;	/* for progrun.c */
	ulong	swap;
	int	max;	/* room in s->o, */
	int	maxuni;	/* and in s->uni, */
	int	maxkonst;	/* and there for a constant */
	int	*where;	/* 1 + where each is in s->uni, or 0 */
	int	nval;
	Sarg	*temp;	/* what each part of a temp is now */
	Sarg	*in;	/* and of a passed-on value or a field; file Snone before it is used */
	Sarg	addr[4];
	int	*reg;	/* a value's register, */
	int	*last;	/* the last operation that uses it, */
	uchar	*once;	/* and is it the same for all? */
	int	fail;
};

/* the uniform number i of those there are (Progscalar.uni) */
static Sarg
uniform(Comp *c, int i)
{
	Progscalar *s;
	Sarg a;

	s = c->s;
	a.file = Suni;
	a.neg = 0;
	a.n = 0;
	if(c->where[i] == 0){
		if(s->nuni == c->maxuni){
			c->fail = 1;
			return a;
		}
		s->uni[s->nuni++] = i;
		c->where[i] = s->nuni;
	}
	a.n = c->where[i] - 1;
	return a;
}

/* the program's constant i: a uniform while there is room for it */
static Sarg
konst(Comp *c, int i)
{
	Sarg a;
	int n;

	n = 4*c->p->nsrc + c->p->narg + i;
	if((c->where[n] != 0 ? c->where[n]-1 : c->s->nuni) < c->maxkonst)
		return uniform(c, n);
	a.file = Snum;
	a.neg = 0;
	a.n = c->p->konst[i];
	return a;
}

/* an operation, and its first result; it gives nd of them */
static Sarg
op(Comp *c, int code, int nd, Sarg *a, int na, int n)
{
	Sop *o;
	Sarg d;
	int i;

	d.file = Sreg;
	d.neg = 0;
	d.n = c->nval;
	if(c->s->n == c->max){
		c->fail = 1;
		return d;
	}
	o = &c->s->o[c->s->n++];
	memset(o, 0, sizeof *o);
	o->op = code;
	o->n = n;
	o->d = nd > 0 ? c->nval : -1;
	o->nd = nd;
	for(i=0; i<na; i++)
		o->s[i] = a[i];
	c->nval += nd;
	return d;
}

/* part k of what operand w names */
static Sarg
operand(Comp *c, u32int w, int k)
{
	Memprog *p;
	Sarg a;
	int i;

	p = c->p;
	i = 4*REG(w) + SORDER(w, k);
	switch(SFILE(w)){
	case Rtemp:
		a = c->temp[i];
		break;
	case Rin:
		if(c->cpu && c->part == 1){
			a.file = Sin;
			a.neg = 0;
			a.n = i;
			break;
		}
		if(c->in[i].file == Snone)
			c->in[i] = op(c, Oin, 1, nil, 0, i);
		a = c->in[i];
		break;
	case Rarg:
		if(w & Orel){
			a = op(c, Oarg, 1, &c->addr[SADDR(w)], 1, i);
			break;
		}
		a = uniform(c, 4*p->nsrc + i);
		break;
	default:
		a = konst(c, i);
		break;
	}
	if(w & Oneg)
		if(a.file == Snum)
			a.n ^= 1<<31;
		else
			a.neg ^= 1;
	return a;
}

static void
instr(Comp *c, u32int *w)
{
	Sarg a[3], d[4];
	int code, mask, reads, i, j, k;

	code = OP(w[0]);
	mask = DMASK(w[0]);
	reads = _opinfo[code].reads;
	memset(d, 0, sizeof d);
	switch(code){
	case Okil:
		for(k=0; k<4; k++){
			for(j=0; j<k; j++)
				if(SORDER(w[1], j) == SORDER(w[1], k))
					break;
			if(j < k)
				continue;
			a[0] = operand(c, w[1], k);
			op(c, Okil, 0, a, 1, 0);
		}
		return;
	case Otex:
	case Otxl:
		for(k=0; k<2; k++){
			a[0] = operand(c, w[1], k);
			if(c->cpu){
				d[k] = a[0];
				continue;
			}
			a[1] = uniform(c, 4*w[2] + k);
			a[0] = op(c, Oadd, 1, a, 2, 0);
			a[1] = uniform(c, 4*w[2] + 2 + k);
			d[k] = op(c, Omul, 1, a, 2, 0);
		}
		a[0] = d[0];
		a[1] = d[1];
		j = 2;
		if(code == Otxl)
			a[j++] = operand(c, w[1], 2);
		d[0] = op(c, code, 4, a, j, w[2]);
		j = w[2] < 32 && c->swap>>w[2] & 1 ? 3 : 0;
		for(k=3; k>=0; k--){
			d[k] = d[0];
			d[k].n += k^j;
		}
		break;
	case Odp3:
	case Odp4:
		for(k=0; reads>>k != 0; k++){
			for(j=0; j<2; j++)
				a[j] = operand(c, w[1+j], k);
			a[2] = d[0];
			d[0] = op(c, k == 0 ? Omul : Omad, 1, a, k == 0 ? 2 : 3, 0);
		}
		for(k=1; k<4; k++)
			d[k] = d[0];
		break;
	default:
		for(k=0; k<4; k++){
			if(reads == 1 && k > 0){	/* one number for all of the result */
				d[k] = d[0];
				continue;
			}
			if(reads != 1 && (mask & 1<<k) == 0)
				continue;
			for(j=0; j<_opinfo[code].nsrc; j++)
				a[j] = operand(c, w[1+j], k);
			if(code == Omov){
				d[k] = a[0];
				continue;
			}
			i = code;
			if((code == Oddx || code == Oddy) && (a[0].file == Suni || a[0].file == Snum)){
				i = Oadd;	/* 0 */
				a[1] = a[0];
				if(a[1].file == Snum)
					a[1].n ^= 1<<31;
				else
					a[1].neg ^= 1;
				j = 2;
			}
			d[k] = op(c, i, 1, a, j, 0);
		}
		break;
	}
	for(k=0; k<4; k++){
		if((mask & 1<<k) == 0)
			continue;
		if(c->cpu && d[k].neg && (DFILE(w[0]) == Rpos || DFILE(w[0]) == Rout))
			d[k] = op(c, Omov, 1, &d[k], 1, 0);
		switch(DFILE(w[0])){
		case Rpos:
			c->s->out[k] = d[k];
			break;
		case Rout:
			c->s->out[(c->part == 0 ? 4*(1+REG(w[0])) : 0) + k] = d[k];
			break;
		case Raddr:
			c->addr[k] = op(c, Oflr, 1, &d[k], 1, 0);
			break;
		default:
			c->temp[4*REG(w[0]) + k] = d[k];
			break;
		}
	}
}

/*
 * Put the operations whose results are the same for all vertices or
 * pixels before the others.
 */
static int
onces(Comp *c)
{
	Progscalar *s;
	Sop *all, *o, *e, *t;
	int j;

	s = c->s;
	all = malloc(s->n*sizeof *all + 1);
	if(all == nil)
		return -1;
	memmove(all, s->o, s->n*sizeof *all);
	e = all + s->n;
	t = s->o;
	for(o=all; o<e; o++){
		if(o->nd != 1 || o->op == Oin)
			continue;
		for(j=0; j<nelem(o->s); j++)
			if(o->s[j].file == Sin || o->s[j].file == Sreg && !c->once[o->s[j].n])
				break;
		if(j < nelem(o->s))
			continue;
		c->once[o->d] = 1;
		*t++ = *o;
	}
	s->nonce = t - s->o;
	for(o=all; o<e; o++)
		if(o->nd != 1 || !c->once[o->d])
			*t++ = *o;
	free(all);
	return 0;
}

/* drop what nothing uses, and find where the rest is last used */
static void
live(Comp *c)
{
	Progscalar *s;
	Sop *o;
	int i, j, k;

	s = c->s;
	for(i=0; i<c->nval; i++)
		c->last[i] = -1;
	for(k=0; k<s->nout; k++)
		if(s->out[k].file == Sreg)
			c->last[s->out[k].n] = s->n;
	for(i=s->n-1; i>=0; i--){
		o = &s->o[i];
		k = o->nd == 0;
		for(j=0; j<o->nd; j++)
			if(c->last[o->d+j] >= 0)
				k = 1;
		if(!k){
			o->op = 0;
			continue;
		}
		for(j=0; j<nelem(o->s); j++)
			if(o->s[j].file == Sreg && c->last[o->s[j].n] < 0)
				c->last[o->s[j].n] = i >= s->nonce && c->once[o->s[j].n] ? s->n : i;
	}
}

/* registers for the values: c->reg[], and in used[] those that are taken */
static void
place(Comp *c, uchar *used, int max)
{
	Progscalar *s;
	Sop *o, *t;
	int i, j, k, v, nonce;

	s = c->s;
	nonce = 0;
	t = s->o;
	for(i=0; i<s->n; i++){
		o = &s->o[i];
		if(o->op == 0)
			continue;
		if(i < s->nonce)
			nonce++;
		for(j=0; j<nelem(o->s); j++)
			if(o->s[j].file == Sreg){
				v = o->s[j].n;
				o->s[j].n = c->reg[v];
				if(c->last[v] == i)
					used[c->reg[v]] = 0;
			}
		if(o->nd > 0){
			k = 0;
			for(j=0; j<o->nd; j++)
				if(k+j >= max){
					c->fail = 1;
					return;
				}else if(used[k+j]){
					k += j+1;
					j = -1;
				}
			for(j=0; j<o->nd; j++){
				v = o->d + j;
				c->reg[v] = k+j;
				if(c->last[v] >= 0)
					used[k+j] = 1;
			}
			o->d = k;
			if(k + o->nd > s->nreg)
				s->nreg = k + o->nd;
		}
		*t++ = *o;
	}
	s->n = t - s->o;
	s->nonce = nonce;
	for(k=0; k<s->nout; k++)
		if(s->out[k].file == Sreg)
			s->out[k].n = c->reg[s->out[k].n];
}

static Progscalar*
scalar(Memprog *p, int part, int cpu, ulong swap, int maxuni, int maxkonst)
{
	Comp c;
	Progscalar *s;
	u32int *w;
	int i, j, k, n, nin, nout, nuni, max;

	n = part == 0 ? p->nvert : p->npix;
	nin = 4*(part == 0 ? p->n[Hfield] : p->npass);
	nout = part == 0 ? 4*(1+p->n[Hpass]) : 4;
	nuni = 4*p->nsrc + p->narg + 4*p->n[Hconst];
	if(cpu)
		maxuni = maxkonst = nuni;
	max = nin;	/* Oin's; and what the others make */
	w = p->ins[part];
	for(i=0; i<n; i++, w+=Pins){
		switch(OP(w[0])){
		case Omov:
			max += 4;	/* of an output with its sign changed */
			break;
		case Otex:
		case Otxl:
			max += 5;
			break;
		case Odp3:
			max += 3;
			break;
		case Okil:
		case Odp4:
			max += 4;
			break;
		default:
			if(_opinfo[OP(w[0])].reads == 1){
				max++;
				break;
			}
			for(j=0; j<4; j++)
				max += DMASK(w[0])>>j & 1;
			break;
		}
		if(DFILE(w[0]) == Raddr)
			max += 4;
		for(j=1; j<=_opinfo[OP(w[0])].nsrc; j++)
			if(w[j] & Orel)
				max += 4;
	}
	memset(&c, 0, sizeof c);
	c.p = p;
	c.part = part;
	c.cpu = cpu;
	c.swap = swap;
	c.max = max;
	c.maxuni = maxuni;
	c.maxkonst = maxkonst;
	s = mallocz(sizeof *s + max*sizeof(Sop) + nout*sizeof(Sarg) + maxuni*sizeof(int), 1);
	c.temp = mallocz(((ulong)p->ntemp[part]*4 + nin)*sizeof(Sarg)+1, 1);
	c.where = mallocz(nuni*sizeof(int)+1, 1);
	if(s == nil || c.temp == nil || c.where == nil)
		goto no;
	s->o = (Sop*)(s+1);
	s->nout = nout;
	s->out = (Sarg*)(s->o + max);
	s->uni = (int*)(s->out + nout);
	c.s = s;
	c.in = c.temp + 4*p->ntemp[part];
	w = p->ins[part];
	if(part == 0)		/* those not used are dropped with the rest */
		for(k=0; k<nin; k++)
			c.in[k] = op(&c, Oin, 1, nil, 0, k);
	for(i=0; i<n; i++, w+=Pins)
		instr(&c, w);
	if(c.fail)
		goto no;
	n = c.nval+1;
	max = cpu ? n : Maxregs;
	c.reg = mallocz(2*n*sizeof(int) + n + max, 1);
	if(c.reg == nil)
		goto no;
	c.last = c.reg + n;
	c.once = (uchar*)(c.last + n);
	if(cpu && onces(&c) < 0)
		goto no;
	live(&c);
	place(&c, c.once + n, max);
	if(c.fail)
		goto no;
	free(c.temp);
	free(c.where);
	free(c.reg);
	return s;
no:
	free(s);
	free(c.temp);
	free(c.where);
	free(c.reg);
	return nil;
}

/*
 * The pixel part. Of the sources in swap, by bits, a sample comes with
 * alpha first and red last. A constant is a uniform only if it is one of the
 * first maxkonst, else it is in the operations. Nil if there is no
 * memory, or p uses more than maxuni uniforms or Maxregs registers.
 */
Progscalar*
_progscalar(Memprog *p, ulong swap, int maxuni, int maxkonst)
{
	return scalar(p, 1, 0, swap, maxuni, maxkonst);
}

/* the vertex part; out is the position, then what it passes on */
Progscalar*
_progvscalar(Memprog *p, int maxuni, int maxkonst)
{
	return scalar(p, 0, 0, 0, maxuni, maxkonst);
}

/* either part for progrun.c, which has no limits */
Progscalar*
_progcpu(Memprog *p, int part)
{
	return scalar(p, part, 1, 0, 0, 0);
}

/* what the operations take uniform i from: those of source j are add[2], 1/size[2] */
u32int
_progunival(Memprog *p, Progscalar *s, int i, float (*src)[4], u32int *arg)
{
	u32int w;
	int n;

	n = s->uni[i];
	if(n < 4*p->nsrc){
		memmove(&w, &src[n/4][n%4], sizeof w);
		return w;
	}
	n -= 4*p->nsrc;
	if(n < p->narg)
		return arg[n];
	return p->konst[n - p->narg];
}

/* the n passed-on values that lie w of the way to each of three vertices; -1 if one is not finite */
int
_progbetween(u32int *d, u32int *pass, int n, double *w)
{
	float *a, *b, *c;
	int i;

	for(i=0; i<3*n; i++)
		if((pass[i]>>23 & 0xFF) == 0xFF)
			return -1;
	a = (float*)pass;
	b = a+n;
	c = b+n;
	for(i=0; i<n; i++)
		((float*)d)[i] = a[i]*w[0] + b[i]*w[1] + c[i]*w[2];
	return 0;
}
