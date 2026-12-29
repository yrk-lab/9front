#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "flt.h"
#include "prog.h"

/*
 * Runs programs. What the vertex part gives becomes the vertices of
 * triangles without a program: clipped at the near and far planes,
 * divided by w, in fixed point; tri.c runs the pixel part on theirs.
 * Each instruction is done for W vertices or pixels before the next, so
 * that finding out what it is costs little.
 */

enum
{
	Maxbatch	= 3*4096,	/* indices at a time, */
	Batchmem	= 4*1024*1024,	/* or fewer, if the vertices are larger than this */

	/* what a program gives for a vertex: its position, and all it passes on */
	Px	= 0,
	Py,
	Pz,
	Pw,
	Ppass,
	Pu	= Ppass,	/* without a pixel part */
	Pv,
	Pc	= Ppass+4,

	/* Progvert.how */
	Cut	= 1<<0,	/* outside the near or far plane, or not finite */
	Off	= 1<<1,	/* too far away to draw */

	Maxpoly	= 5,	/* corners of a triangle cut twice */
};

typedef struct Progvert Progvert;
struct Progvert
{
	Vertex	v;	/* but for q */
	int	how;
	int	index;	/* that named it */
	u32int	x[Ppass];	/* and more: nwords in all */
};

/* what of a vertex the program gives, in words */
static int
nwords(Memprog *p)
{
	return Ppass + 4*p->n[Hpass];
}

static ulong
vertsize(Memprog *p)
{
	return sizeof(Progvert) + 4*p->n[Hpass]*sizeof(u32int);
}

/* the i'th of m->done; as often as this is used, a function shows */
#define	vert(m, i)	((Progvert*)((uchar*)(m)->done + (i)*(m)->size))

/* how many vertices of p are taken at a time */
int
memprogbatch(Memprog *p)
{
	ulong n;

	n = Batchmem/vertsize(p)/3*3;
	return n < 3 ? 3 : n > Maxbatch ? Maxbatch : n;
}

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

/* tex or txl */
static void
sampled(Regs *r, u32int *w, int n)
{
	u32int *a[3];
	int k;

	a[2] = nil;
	for(k=0; k < (OP(w[0]) == Otxl ? 3 : 2); k++)
		a[k] = operand(r, w[1], k, r->work[0][k], n);
	r->tex(r->aux, w[2], a[0], a[1], a[2], r->work[1], n);
	for(k=0; k<4; k++)
		if(DMASK(w[0]) & 1<<k){
			if(DFILE(w[0]) == Raddr)
				setaddr(r->addr[k], r->work[1][k], n);
			else
				memmove(place(r, w[0], k), r->work[1][k], n*sizeof(u32int));
		}
}

static void
instr(Regs *r, u32int *w, int n)
{
	u32int *a[3], *d;
	int op, nsrc, mask, reads, k, j, safe;

	op = OP(w[0]);
	if(op == Otex || op == Otxl){
		sampled(r, w, n);
		return;
	}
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

/* on the screen: from r's position and passed-on values to m's vertices from the o'th on */
static void
project(Memprogtris *m, int o, int n)
{
	u32int *w, d[W], full[W], *x;
	Progvert *t, *v[W];
	Regs *r;
	vlong f[W];
	int i, k, nk;

	r = m->regs;
	nk = nwords(r->p);
	for(i=0; i<n; i++)
		v[i] = vert(m, o+i);
	for(k=0; k<nk; k++){
		x = k < Ppass ? r->pos[0][k] : r->pass[(k-Ppass)/4][(k-Ppass)%4];
		for(i=0; i<n; i++)
			v[i]->x[k] = x[i];
	}
	w = r->pos[0][3];
	for(i=0; i<n; i++){
		t = v[i];
		t->how = 0;
		for(k=0; k<4; k++)
			if(!_flfinite(t->x[k]))
				t->how |= Cut;
		/* z ≥ 0, z ≤ w and w > 0; positive float32s are in the order of their bits */
		if(t->x[Pz]>>31 && t->x[Pz]<<1 != 0 || t->x[Pw]>>31 || t->x[Pw]>>23 == 0
		|| (int)t->x[Pz] > (int)t->x[Pw])
			t->how |= Cut;
	}
	for(k=0; k<2; k++){
		_progdiv(d, r->pos[0][k], w, n);
		_progfix(f, d, 4, n);
		for(i=0; i<n; i++){
			t = v[i];
			if(f[i] < -(1<<30) || f[i] >= 1<<30)
				t->how |= Off;
			if(k == 0)
				t->v.xy.x = f[i];
			else
				t->v.xy.y = f[i];
		}
	}
	_progdiv(d, r->pos[0][2], w, n);
	_progfix(f, d, 32, n);
	for(i=0; i<n; i++){
		t = v[i];
		t->v.z = clamp(f[i], 0, 0xFFFFFFFF);
		t->v.uv = ZP;
		t->v.c = 0;
	}
	if(r->p->npix > 0)
		return;
	for(k=0; k<2; k++){
		_progfix(f, r->pass[0][k], 16, n);
		for(i=0; i<n; i++)
			if(k == 0)
				v[i]->v.uv.x = clamp(f[i], -0x80000000LL, 0x7FFFFFFF);
			else
				v[i]->v.uv.y = clamp(f[i], -0x80000000LL, 0x7FFFFFFF);
	}
	fill(full, _flflt(255, 0), n);
	for(k=0; k<4; k++){
		_progop(Omul, d, r->pass[1][k], full, nil, n);
		_progfix(f, d, 0, n);
		for(i=0; i<n; i++){
			t = v[i];
			t->v.c = t->v.c<<8 | (u32int)clamp(f[i], 0, 255);
		}
	}
}

/* what p's part works in, with args arg, or nil */
Regs*
_progregs(Memprog *p, int part, u32int *arg)
{
	Regs *r;
	Reg *g;
	int nin, nout;

	nin = p->n[part == 0 ? Hfield : Hpass];
	nout = part == 0 ? p->n[Hpass] : 1;
	r = mallocz(sizeof(Regs) + (ulong)(p->ntemp[part] + nin + nout + 1 + Nwork)*sizeof(Reg), 1);
	if(r == nil)
		return nil;
	g = (Reg*)(r+1);
	r->p = p;
	r->arg = arg;
	r->temp = g;
	g += p->ntemp[part];
	r->in = g;
	g += nin;
	r->pass = g;
	g += nout;
	r->pos = g++;
	r->work = g;
	return r;
}

/*
 * The pixel part on n pixels whose inputs are in r->in; the colours go
 * to r->pass[0]. Kil makes ok[] 0, and the others go on.
 */
void
_progpixels(Regs *r, uchar *ok, int n)
{
	u32int *w, *a, *b;
	int i, j, k;

	w = r->p->ins[1];
	for(i=0; i<r->p->n[Hpix]; i++, w += Pins)
		switch(OP(w[0])){
		case Okil:
			for(k=0; k<4; k++){
				a = operand(r, w[1], k, r->work[0][k], n);
				for(j=0; j<n; j++)
					if(_flless(a[j], 0))
						ok[j] = 0;
			}
			break;
		case Oddx:
		case Oddy:
			/* the first half of the pixels are of one row, the others above or below */
			for(k=0; k<4; k++){
				if((DMASK(w[0]) & 1<<k) == 0)
					continue;
				a = operand(r, w[1], k, r->work[0][k], n);
				b = r->work[1][k];
				for(j=0; j<n; j++)
					if(OP(w[0]) == Oddx)
						b[j] = _flsub(a[j|1], a[j&~1]);
					else if(r->odd)
						b[j] = _flsub(a[j%(n/2)], a[j%(n/2) + n/2]);
					else
						b[j] = _flsub(a[j%(n/2) + n/2], a[j%(n/2)]);
			}
			for(k=0; k<4; k++)
				if(DMASK(w[0]) & 1<<k)
					memmove(place(r, w[0], k), r->work[1][k], n*sizeof(u32int));
			break;
		default:
			instr(r, w, n);
			break;
		}
}

/* the fields of the finished vertex at v, as they are passed on */
void
memprogfields(Memprog *p, uchar *v, u32int *pass)
{
	Reg g;
	int i, k;

	for(i=0; i<p->npass; i++){
		fetch(p->field[i], &v, g, 1);
		for(k=0; k<4; k++)
			*pass++ = g[k][0];
	}
}

/* the program on the n vertices at v[], which are m's from the o'th on */
static void
run(Memprogtris *m, uchar **v, int o, int n)
{
	Memprog *p;
	Regs *r;
	u32int *w;
	int i;

	p = m->p;
	r = m->regs;
	for(i=0; i<p->n[Hfield]; i++)
		fetch(p->field[i], v, r->in[i], n);
	w = p->ins[0];
	for(i=0; i<p->n[Hvert]; i++, w += Pins)
		instr(r, w, n);
	project(m, o, n);
}

/*
 * Run the program for the n indices from next on, once on each vertex
 * they name. Where a vertex went is looked up in where[], which is
 * never cleared: an entry holds only if done[] there is of that index.
 * The first Maxpoly of done[] are for clipping.
 */
static int
batch(Memprogtris *m, int n)
{
	Memprog *p;
	Regs *r;
	uchar *v[W], *b;
	ulong nd;
	uvlong k;
	int i, j, at, ndone;

	p = m->p;
	if(m->regs == nil){
		r = _progregs(p, 0, m->arg);
		m->regs = r;
		nd = m->nv < m->n ? m->nv : m->n;
		if(nd > memprogbatch(p))
			nd = memprogbatch(p);
		m->size = vertsize(p);
		m->done = malloc((Maxpoly+nd)*m->size);
		m->at = malloc(memprogbatch(p)*sizeof(ushort));
		if(m->i != nil)
			m->where = malloc(65536*sizeof(ushort));
		m->cut = malloc(3*Maxpoly*nwords(p)*sizeof(u32int));
		if(r == nil || m->done == nil || m->at == nil || m->cut == nil
		|| m->i != nil && m->where == nil)
			return -1;
		r->tex = _progtex;
		r->aux = m->src;
	}
	ndone = Maxpoly;
	j = 0;
	for(i=0; i<n; i++){
		k = (uvlong)m->first + m->next + i;
		if(m->i != nil){
			b = m->i + 2*k;
			k = b[0] | b[1]<<8;
			at = m->where[k];
			if(at >= Maxpoly && at < ndone+j && vert(m, at)->index == k){
				m->at[i] = at;
				continue;
			}
			m->where[k] = ndone+j;
			vert(m, ndone+j)->index = k;
		}
		m->at[i] = ndone+j;
		v[j++] = m->v + (k + m->base)*p->vsize;
		if(j == W){
			run(m, v, ndone, j);
			ndone += j;
			j = 0;
		}
	}
	if(j > 0)
		run(m, v, ndone, j);
	return 0;
}

/* how far inside: of z ≥ 0, or of z ≤ w */
static u32int
within(u32int *x, int far)
{
	return far ? _flsub(x[Pw], x[Pz]) : x[Pz];
}

/*
 * Cut the polygon p of n vertices, nx words each, at the near plane, or
 * at the far one, into q. Where an edge crosses, the new vertex is
 * computed from the inside out, so that triangles that share the edge
 * get the same one.
 */
static int
cut(u32int *q, u32int *p, int n, int nx, int far)
{
	u32int *a, *b, *in, *out, da, db, t;
	int i, k, m;

	m = 0;
	for(i=0; i<n; i++){
		a = p + i*nx;
		b = p + (i+1)%n*nx;
		da = within(a, far);
		db = within(b, far);
		if(!_flless(da, 0)){
			memmove(q, a, nx*sizeof *q);
			q += nx;
			m++;
		}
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
		for(k=0; k<nx; k++)
			q[k] = _fladd(in[k], _flmul(t, _flsub(out[k], in[k])));
		q[Pz] = far ? q[Pw] : 0;
		q += nx;
		m++;
	}
	return m;
}

/* the triangle t, cut and projected, into m's first vertices; how many */
static int
clipped(Memprogtris *m, Progvert **t)
{
	Regs *r;
	u32int *x, *y;
	int i, k, n, nx;

	r = m->regs;
	nx = nwords(r->p);
	x = m->cut;
	for(i=0; i<3; i++){
		for(k=0; k<4; k++)
			if(!_flfinite(t[i]->x[k]))
				return 0;
		memmove(x+i*nx, t[i]->x, nx*sizeof *x);
	}
	y = x + Maxpoly*nx;
	n = cut(y, x, 3, nx, 0);
	x = y + Maxpoly*nx;
	n = cut(x, y, n, nx, 1);
	if(n < 3)
		return 0;
	for(i=0; i<n; i++, x+=nx)
		for(k=0; k<nx; k++)
			if(k < Ppass)
				r->pos[0][k][i] = x[k];
			else
				r->pass[(k-Ppass)/4][(k-Ppass)%4][i] = x[k];
	project(m, 0, n);
	for(i=0; i<n; i++)
		if(vert(m, i)->how != 0)
			return 0;
	return n;
}

/*
 * A finished triangle: q is 1/w, scaled so that its largest is the
 * largest there is. What it passes on goes to pass, np words a vertex.
 */
static void
finish(Vertex *v, u32int *pass, int np, Progvert *a, Progvert *b, Progvert *c)
{
	u32int w[3], min[3], d[3];
	vlong f[3];
	int i;

	v[0] = a->v;
	v[1] = b->v;
	v[2] = c->v;
	if(np > 0){
		memmove(pass, a->x+Ppass, np*sizeof *pass);
		memmove(pass+np, b->x+Ppass, np*sizeof *pass);
		memmove(pass+2*np, c->x+Ppass, np*sizeof *pass);
	}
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
 * With a pixel part pass gets what each passes on, 4*npass words.
 * The caller has checked that all indices, and first and n, are in range.
 */
int
memprogtris(Memprogtris *m, Vertex *v, u32int *pass, int nv)
{
	Progvert *t[3];
	ulong fcr;
	int j, k, got, np, max;

	np = 4*m->p->npass;
	max = memprogbatch(m->p);

	got = 0;
	fcr = _progenter();
	for(;;){
		if(m->in == m->nin){
			if(got > 0 || m->next == m->n)
				break;
			m->in = 0;
			m->nin = m->n - m->next < max ? m->n - m->next : max;
			if(batch(m, m->nin) < 0){
				got = -1;
				break;
			}
			m->next += m->nin;
		}
		if(got+Memprogmin > nv)
			break;
		for(j=0; j<3; j++)
			t[j] = vert(m, m->at[m->in+j]);
		m->in += 3;
		if(((t[0]->how | t[1]->how | t[2]->how) & Cut) == 0){
			if(((t[0]->how | t[1]->how | t[2]->how) & Off) == 0){
				finish(v+got, pass+(uintptr)got*np, np, t[0], t[1], t[2]);
				got += 3;
			}
			continue;
		}
		k = clipped(m, t);
		for(j=2; j<k; j++){
			finish(v+got, pass+(uintptr)got*np, np, vert(m, 0), vert(m, j-1), vert(m, j));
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
	free(m->cut);
	m->regs = nil;
	m->done = nil;
	m->at = nil;
	m->where = nil;
	m->cut = nil;
}

/*
 * For a memtridraw given par->verts by who can't run the vertex part:
 * all of them, through memtridraw.
 */
void
memprogdraw(Memtriparam *par, Rectangle clipr, Point zoff)
{
	Memprogtris m;
	Memtriparam t;
	Vertex *v;
	Rectangle r;
	u32int *pass;
	int i, n, nv;

	m = *par->verts;
	nv = memprogbatch(m.p);
	nv = Memprogmin + (m.n < nv ? m.n : nv);
	v = malloc(nv*sizeof(Vertex));
	pass = malloc(nv*(m.p->npass*4*sizeof(u32int)+1));
	if(m.p->vtex)
		m.src = _progsources(par);
	if(v != nil && pass != nil && (!m.p->vtex || m.src != nil))
		while((n = memprogtris(&m, v, pass, nv)) > 0){
			for(i=0; i<n; i++){
				v[i].xy.x += 16*par->o.x;
				v[i].xy.y += 16*par->o.y;
			}
			if(!memtriarea(par->dst, v, n, &r) || !rectclip(&r, clipr))
				continue;
			t = *par;
			t.verts = nil;
			t.v = v;
			t.pass = pass;
			t.n = n;
			memtridraw(&t, r, zoff);
		}
	memprogdone(&m);
	_progsourcesfree(m.src);
	free(v);
	free(pass);
}
