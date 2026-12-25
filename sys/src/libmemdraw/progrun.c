#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "flt.h"
#include "prog.h"

/*
 * Runs a program's vertex part and makes of what it gives the vertices
 * of triangles without a program: clipped at the near and far planes,
 * divided by w, in fixed point. Each instruction is done for W vertices
 * before the next, so that finding out what it is costs little.
 */

enum
{
	W	= 32,	/* vertices at a time */
	Batch	= Memprogmax,	/* indices at a time */

	/* what a program gives for a vertex */
	Px	= 0,
	Py,
	Pz,
	Pw,
	Pu,
	Pv,
	Pc,	/* and three more */
	Nout	= Pc+4,

	/* Progvert.how */
	Cut	= 1<<0,	/* outside the near or far plane, or not finite */
	Off	= 1<<1,	/* too far away to draw */
};

typedef struct Progvert Progvert;
struct Progvert
{
	Vertex	v;	/* but for q */
	int	how;
	int	index;	/* that named it */
	u32int	x[Nout];
};

/* registers of W times four numbers: all x, then all y, z and w */
typedef u32int	Reg[4][W];

typedef struct Regs Regs;
struct Regs
{
	Memprog	*p;
	u32int	*arg;
	Reg	*temp;
	Reg	*in;
	Reg	*pass;
	Reg	*pos;
	Reg	*work;	/* an instruction's three operands and its result */
	int	addr[4][W];
};

enum
{
	Nwork	= 4,
};

static u32int
lelong(uchar *a)
{
	return a[0] | a[1]<<8 | a[2]<<16 | (u32int)a[3]<<24;
}

static void
fill(u32int *d, u32int v, int n)
{
	for(; n>0; n--)
		*d++ = v;
}

/* field f of the n vertices at v[] */
static void
fetch(u32int f, uchar **v, Reg d, int n)
{
	u32int x;
	int i, k, nk, off, type;

	off = f & 0xFFFF;
	type = f>>16 & 0xFF;
	nk = f>>24;
	for(k=0; k<4; k++){
		if(k >= nk){
			fill(d[k], k == 3 ? Fone : 0, n);
			continue;
		}
		switch(type){
		case Ffloat:
			for(i=0; i<n; i++)
				d[k][i] = lelong(v[i]+off+4*k);
			break;
		case Ffixed:
			for(i=0; i<n; i++)
				d[k][i] = _flflt((int)lelong(v[i]+off+4*k), -16);
			break;
		case Fcolour:
			for(i=0; i<n; i++){
				x = v[i][off+3-k];
				d[k][i] = _fldiv(_flflt(x, 0), _flflt(255, 0));
			}
			break;
		}
	}
}

/* component k of operand s; tmp is room for it */
static u32int*
operand(Regs *r, u32int s, int k, u32int *tmp, int n)
{
	u32int *a, neg;
	vlong reg;
	int i;

	neg = s & Oneg ? 1U<<31 : 0;
	reg = REG(s);
	k = SORDER(s, k);
	switch(SFILE(s)){
	case Rtemp:
		a = r->temp[reg][k];
		break;
	case Rin:
		a = r->in[reg][k];
		break;
	case Rarg:
		if(s & Orel){
			for(i=0; i<n; i++){
				reg = (vlong)REG(s) + r->addr[SADDR(s)][i];
				tmp[i] = 0;
				if(reg >= 0 && reg < r->p->n[Harg])
					tmp[i] = r->arg[4*reg+k] ^ neg;
			}
			return tmp;
		}
		fill(tmp, r->arg[4*reg+k] ^ neg, n);
		return tmp;
	default:
		fill(tmp, r->p->konst[4*reg+k] ^ neg, n);
		return tmp;
	}
	if(neg == 0)
		return a;
	for(i=0; i<n; i++)
		tmp[i] = a[i] ^ neg;
	return tmp;
}

/* where part k of a result goes */
static u32int*
place(Regs *r, u32int w, int k)
{
	switch(DFILE(w)){
	case Rtemp:
		return r->temp[REG(w)][k];
	case Rpos:
		return r->pos[0][k];
	case Rout:
		return r->pass[REG(w)][k];
	}
	return nil;
}

static void
setaddr(int *addr, u32int *d, int n)
{
	vlong a;

	for(; n>0; n--){
		a = _flfix(_flflr(*d++), 0);
		if(a < -Maxreg)
			a = -Maxreg;
		if(a > Maxreg)
			a = Maxreg;
		*addr++ = a;
	}
}

static void
instr(Regs *r, u32int *w, int n)
{
	u32int *a[3], *d;
	int op, nsrc, mask, reads, k, j, safe;

	op = OP(w[0]);
	mask = DMASK(w[0]);
	nsrc = _opinfo[op].nsrc;
	reads = _opinfo[op].reads;
	if(reads != 0){
		/* one number for all of the result */
		d = r->work[3][0];
		a[0] = operand(r, w[1], 0, r->work[0][0], n);
		if(reads == 1)
			_progop(op, d, a[0], nil, nil, n);
		else{
			a[1] = operand(r, w[2], 0, r->work[1][0], n);
			_progop(Omul, d, a[0], a[1], nil, n);
			for(k=1; reads>>k != 0; k++){
				a[0] = operand(r, w[1], k, r->work[0][0], n);
				a[1] = operand(r, w[2], k, r->work[1][0], n);
				_progop(Omad, d, a[0], a[1], d, n);
			}
		}
		for(k=0; k<4; k++)
			if(mask & 1<<k){
				if(DFILE(w[0]) == Raddr)
					setaddr(r->addr[k], d, n);
				else
					memmove(place(r, w[0], k), d, n*sizeof(u32int));
			}
		return;
	}

	/* straight to its place, unless a later part reads that register in another order */
	safe = DFILE(w[0]) != Raddr;
	for(j=0; j<nsrc; j++)
		if(DFILE(w[0]) == Rtemp && SFILE(w[1+j]) == Rtemp && REG(w[1+j]) == REG(w[0]))
			for(k=0; k<4; k++)
				if((mask & 1<<k) && SORDER(w[1+j], k) != k)
					safe = 0;
	for(k=0; k<4; k++){
		if((mask & 1<<k) == 0)
			continue;
		for(j=0; j<nsrc; j++)
			a[j] = operand(r, w[1+j], k, r->work[j][k], n);
		d = safe ? place(r, w[0], k) : r->work[3][k];
		_progop(op, d, a[0], nsrc > 1 ? a[1] : nil, nsrc > 2 ? a[2] : nil, n);
	}
	if(safe)
		return;
	for(k=0; k<4; k++)
		if(mask & 1<<k){
			if(DFILE(w[0]) == Raddr)
				setaddr(r->addr[k], r->work[3][k], n);
			else
				memmove(place(r, w[0], k), r->work[3][k], n*sizeof(u32int));
		}
}

static vlong
clamp(vlong x, vlong lo, vlong hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

/* on the screen: from r's position and passed-on values to o */
static void
project(Regs *r, Progvert *o, int n)
{
	static int from[Nout] = { 0, 1, 2, 3, 4, 5, 8, 9, 10, 11 };
	u32int *w, d[W], full[W], *x;
	vlong f[W];
	int i, k;

	for(k=0; k<Nout; k++){
		x = from[k] < 4 ? r->pos[0][from[k]] : r->pass[from[k]/4-1][from[k]%4];
		for(i=0; i<n; i++)
			o[i].x[k] = x[i];
	}
	w = r->pos[0][3];
	for(i=0; i<n; i++){
		o[i].how = 0;
		for(k=0; k<4; k++)
			if(!_flfinite(o[i].x[k]))
				o[i].how |= Cut;
		/* z ≥ 0, z ≤ w and w > 0; positive float32s are in the order of their bits */
		if(o[i].x[Pz]>>31 && o[i].x[Pz]<<1 != 0 || o[i].x[Pw]>>31 || o[i].x[Pw]>>23 == 0
		|| (int)o[i].x[Pz] > (int)o[i].x[Pw])
			o[i].how |= Cut;
	}
	for(k=0; k<2; k++){
		_progdiv(d, r->pos[0][k], w, n);
		_progfix(f, d, 4, n);
		for(i=0; i<n; i++){
			if(f[i] < -(1<<30) || f[i] >= 1<<30)
				o[i].how |= Off;
			if(k == 0)
				o[i].v.xy.x = f[i];
			else
				o[i].v.xy.y = f[i];
		}
	}
	_progdiv(d, r->pos[0][2], w, n);
	_progfix(f, d, 32, n);
	for(i=0; i<n; i++)
		o[i].v.z = clamp(f[i], 0, 0xFFFFFFFF);
	for(k=0; k<2; k++){
		_progfix(f, r->pass[0][k], 16, n);
		for(i=0; i<n; i++)
			if(k == 0)
				o[i].v.uv.x = clamp(f[i], -0x80000000LL, 0x7FFFFFFF);
			else
				o[i].v.uv.y = clamp(f[i], -0x80000000LL, 0x7FFFFFFF);
	}
	fill(full, _flflt(255, 0), n);
	for(i=0; i<n; i++)
		o[i].v.c = 0;
	for(k=0; k<4; k++){
		_progop(Omul, d, r->pass[1][k], full, nil, n);
		_progfix(f, d, 0, n);
		for(i=0; i<n; i++)
			o[i].v.c = o[i].v.c<<8 | (u32int)clamp(f[i], 0, 255);
	}
}

/* the program on the n vertices at v[] */
static void
run(Regs *r, uchar **v, Progvert *o, int n)
{
	Memprog *p;
	u32int *w;
	int i;

	p = r->p;
	for(i=0; i<p->n[Hfield]; i++)
		fetch(p->field[i], v, r->in[i], n);
	w = p->ins[0];
	for(i=0; i<p->n[Hvert]; i++, w += Pins)
		instr(r, w, n);
	project(r, o, n);
}

/*
 * Run the program for the n indices from next on, once on each vertex
 * they name. Where a vertex went is looked up in where[], which is
 * never cleared: an entry holds only if done[] there is of that index.
 */
static int
batch(Memprogtris *m, int n)
{
	Memprog *p;
	Progvert *o;
	Regs *r;
	Reg *g;
	uchar *v[W], *b;
	ulong nr, nd;
	uvlong k;
	int i, j, at, ndone;

	p = m->p;
	if(m->regs == nil){
		nr = p->ntemp[0] + p->n[Hfield] + p->n[Hpass] + 1 + Nwork;
		m->regs = malloc(sizeof(Regs) + nr*sizeof(Reg));
		nd = m->nv < m->n ? m->nv : m->n;
		if(nd > Batch)
			nd = Batch;
		m->done = malloc(nd*sizeof(Progvert));
		m->at = malloc(Batch*sizeof(ushort));
		if(m->i != nil)
			m->where = malloc(65536*sizeof(ushort));
		if(m->regs == nil || m->done == nil || m->at == nil || m->i != nil && m->where == nil)
			return -1;
		r = m->regs;
		g = (Reg*)(r+1);
		r->p = p;
		r->arg = m->arg;
		r->temp = g;
		g += p->ntemp[0];
		r->in = g;
		g += p->n[Hfield];
		r->pass = g;
		g += p->n[Hpass];
		r->pos = g++;
		r->work = g;
	}
	r = m->regs;
	o = m->done;
	ndone = 0;
	j = 0;
	for(i=0; i<n; i++){
		k = (uvlong)m->first + m->next + i;
		if(m->i != nil){
			b = m->i + 2*k;
			k = b[0] | b[1]<<8;
			at = m->where[k];
			if(at < ndone+j && o[at].index == k){
				m->at[i] = at;
				continue;
			}
			m->where[k] = ndone+j;
			o[ndone+j].index = k;
		}
		m->at[i] = ndone+j;
		v[j++] = m->v + (k + m->base)*p->vsize;
		if(j == W){
			run(r, v, o+ndone, j);
			ndone += j;
			j = 0;
		}
	}
	if(j > 0)
		run(r, v, o+ndone, j);
	return 0;
}

/* how far inside: of z ≥ 0, or of z ≤ w */
static u32int
within(u32int *x, int far)
{
	return far ? _flsub(x[Pw], x[Pz]) : x[Pz];
}

/*
 * Cut the polygon p[0..n) at the near plane, or at the far one. Where
 * an edge crosses, the new vertex is computed from the inside out, so
 * that triangles that share the edge get the same one.
 */
static int
cut(u32int p[][Nout], int n, int far)
{
	u32int q[5][Nout], *a, *b, *in, *out, da, db, t;
	int i, k, m;

	m = 0;
	for(i=0; i<n; i++){
		a = p[i];
		b = p[(i+1)%n];
		da = within(a, far);
		db = within(b, far);
		if(!_flless(da, 0))
			memmove(q[m++], a, sizeof q[0]);
		if(_flless(da, 0) == _flless(db, 0))
			continue;
		in = a;
		out = b;
		if(_flless(da, 0)){
			in = b;
			out = a;
			t = da;
			da = db;
			db = t;
		}
		t = _fldiv(da, _flsub(da, db));
		for(k=0; k<Nout; k++)
			q[m][k] = _fladd(in[k], _flmul(t, _flsub(out[k], in[k])));
		q[m][Pz] = far ? q[m][Pw] : 0;
		m++;
	}
	memmove(p, q, m*sizeof q[0]);
	return m;
}

/* the triangle t, cut and projected, into v; how many vertices */
static int
clipped(Regs *r, Progvert **t, Progvert *o)
{
	u32int x[5][Nout];
	int i, k, n;

	for(i=0; i<3; i++){
		for(k=0; k<4; k++)
			if(!_flfinite(t[i]->x[k]))
				return 0;
		memmove(x[i], t[i]->x, sizeof x[i]);
	}
	n = cut(x, 3, 0);
	n = cut(x, n, 1);
	if(n < 3)
		return 0;
	for(i=0; i<n; i++){
		for(k=0; k<4; k++){
			r->pos[0][k][i] = x[i][Px+k];
			r->pass[1][k][i] = x[i][Pc+k];
		}
		r->pass[0][0][i] = x[i][Pu];
		r->pass[0][1][i] = x[i][Pv];
	}
	project(r, o, n);
	for(i=0; i<n; i++)
		if(o[i].how != 0)
			return 0;
	return n;
}

/* a finished triangle: q is 1/w, scaled so that its largest is the largest there is */
static void
finish(Vertex *v, Progvert *a, Progvert *b, Progvert *c)
{
	u32int w[3], min[3], d[3];
	vlong f[3];
	int i;

	v[0] = a->v;
	v[1] = b->v;
	v[2] = c->v;
	w[0] = a->x[Pw];
	w[1] = b->x[Pw];
	w[2] = c->x[Pw];
	v[0].q = v[1].q = v[2].q = 0xFFFFFFFF;
	if(w[0] == w[1] && w[1] == w[2])
		return;
	/* positive float32s are in the order of their bits */
	min[0] = w[0];
	for(i=1; i<3; i++)
		if(w[i] < min[0])
			min[0] = w[i];
	min[1] = min[2] = min[0];
	_progdiv(d, min, w, 3);
	_progfix(f, d, 32, 3);
	for(i=0; i<3; i++)
		v[i].q = clamp(f[i], 1, 0xFFFFFFFF);
}

/*
 * The next vertices, three a triangle, at most nv of them, which must
 * be Memprogmin or more: how many, 0 after the last, -1 without memory.
 * The caller has checked that all indices, and first and n, are in range.
 */
int
memprogtris(Memprogtris *m, Vertex *v, int nv)
{
	Progvert *t[3], o[5];
	ulong fcr;
	int j, k, got;

	got = 0;
	fcr = _progenter();
	for(;;){
		if(m->in == m->nin){
			if(got > 0 || m->next == m->n)
				break;
			m->in = 0;
			m->nin = m->n - m->next < Batch ? m->n - m->next : Batch;
			if(batch(m, m->nin) < 0){
				got = -1;
				break;
			}
			m->next += m->nin;
		}
		if(got+Memprogmin > nv)
			break;
		for(j=0; j<3; j++)
			t[j] = (Progvert*)m->done + m->at[m->in+j];
		m->in += 3;
		if(((t[0]->how | t[1]->how | t[2]->how) & Cut) == 0){
			if(((t[0]->how | t[1]->how | t[2]->how) & Off) == 0){
				finish(v+got, t[0], t[1], t[2]);
				got += 3;
			}
			continue;
		}
		k = clipped(m->regs, t, o);
		for(j=2; j<k; j++){
			finish(v+got, &o[0], &o[j-1], &o[j]);
			got += 3;
		}
	}
	_progleave(fcr);
	return got;
}

void
memprogdone(Memprogtris *m)
{
	free(m->regs);
	free(m->done);
	free(m->at);
	free(m->where);
	m->regs = nil;
	m->done = nil;
	m->at = nil;
	m->where = nil;
}
