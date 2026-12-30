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
 * A part runs as progscalar.c has it, and each operation is done for W
 * vertices or pixels before the next, so that finding out what it is
 * costs little.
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

	Align	= 16,	/* of registers, for those who work on several numbers at a time */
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

/* number i of the fields' parts, four each, of the n vertices at v[] */
static void
fetch(Memprog *p, int i, uchar **v, u32int *d, int n)
{
	u32int f;
	int k, off;

	f = p->field[i/4];
	i %= 4;
	off = f & 0xFFFF;
	if(i >= f>>24){
		fill(d, i == 3 ? Fone : 0, n);
		return;
	}
	switch(f>>16 & 0xFF){
	case Ffloat:
		for(k=0; k<n; k++)
			d[k] = lelong(v[k]+off+4*i);
		break;
	case Ffixed:
		for(k=0; k<n; k++)
			d[k] = _flflt((int)lelong(v[k]+off+4*i), -16);
		break;
	case Fcolour:
		for(k=0; k<n; k++)
			d[k] = _fldiv(_flflt(v[k][off+3-i], 0), _flflt(255, 0));
		break;
	}
}

/* where the value a is; tmp is room for it */
static u32int*
value(Regs *r, Sarg *a, u32int *tmp, int n)
{
	u32int *v;

	switch(a->file){
	case Sreg:
		v = r->v[a->n];
		break;
	case Suni:
		v = r->uni[a->n];
		break;
	case Sin:
		v = r->in[a->n];
		break;
	default:
		return r->zero[0];
	}
	if(!a->neg)
		return v;
	_progop(Osign, tmp, v, nil, nil, n);
	return tmp;
}

static vlong
clamp(vlong x, vlong lo, vlong hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

/* part i%4 of arg i/4 and as many on as x says */
static void
relative(Regs *r, int i, u32int *d, u32int *x, int n)
{
	vlong a;
	int k;

	for(k=0; k<n; k++){
		a = clamp(_flfix(x[k], 0), -Maxreg, Maxreg) + i/4;
		d[k] = a >= 0 && a < r->p->n[Harg] ? r->arg[4*a + i%4] : 0;
	}
}

/*
 * How much a changes from pixel to pixel. The first half of the pixels
 * are of one row, the others above or below.
 */
static void
slope(Regs *r, int op, u32int *d, u32int *a, int n)
{
	u32int t[W];
	int i, h;

	h = n/2;
	for(i=0; i<n; i++)
		if(op == Oddx)
			t[i] = _flsub(a[i|1], a[i&~1]);
		else if(r->odd)
			t[i] = _flsub(a[i%h], a[i%h + h]);
		else
			t[i] = _flsub(a[i%h + h], a[i%h]);
	memmove(d, t, n*sizeof *d);
}

/* the operations from o up to e; v[] are the vertices, and kil makes ok[] 0 */
static void
operate(Regs *r, Sop *o, Sop *e, uchar **v, uchar *ok, int n)
{
	u32int *a[3], *d;
	int i;

	for(; o<e; o++){
		for(i=0; i<nelem(a); i++)
			a[i] = o->s[i].file == Snone ? nil : value(r, &o->s[i], r->work[i], n);
		d = r->v[o->d];
		switch(o->op){
		case Oin:
			fetch(r->p, o->n, v, d, n);
			break;
		case Oarg:
			relative(r, o->n, d, a[0], n);
			break;
		case Otex:
		case Otxl:
			r->tex(r->aux, o->n, a[0], a[1], a[2], r->v + o->d, n);
			break;
		case Oddx:
		case Oddy:
			slope(r, o->op, d, a[0], n);
			break;
		case Okil:
			for(i=0; i<n; i++)
				if(_flless(a[0][i], 0))
					ok[i] = 0;
			break;
		case Olg2:
			_proglg2(d, a[0], n);
			break;
		case Oex2:
			_progex2(d, a[0], n);
			break;
		default:
			_progop(o->op, d, a[0], a[1], a[2], n);
			break;
		}
	}
}

/* p's part, with args arg, ready to run, or nil */
Regs*
_progregs(Memprog *p, int part, u32int *arg)
{
	Progscalar *s;
	Regs *r;
	int i, nin;

	s = p->cpu[part];
	nin = part == 0 ? s->nout : 4*p->npass;
	r = mallocz(sizeof(Regs) + s->nout*sizeof(u32int*)
		+ (ulong)(s->nreg+s->nuni+1+Nwork+nin)*W*sizeof(u32int) + Align, 1);
	if(r == nil)
		return nil;
	r->p = p;
	r->s = s;
	r->arg = arg;
	r->out = (u32int**)(r+1);
	r->v = (u32int(*)[W])((uintptr)(r->out+s->nout) + Align-1 & ~(uintptr)(Align-1));
	r->uni = r->v + s->nreg;
	r->zero = r->uni + s->nuni;
	r->work = r->zero + 1;
	r->in = r->work + Nwork;
	for(i=0; i<s->nuni; i++)
		fill(r->uni[i], _progunival(p, s, i, nil, arg), W);
	operate(r, s->o, s->o + s->nonce, nil, nil, W);
	return r;
}

/* the rest of it */
static void
run(Regs *r, uchar **v, uchar *ok, int n)
{
	Progscalar *s;
	int i;

	s = r->s;
	operate(r, s->o + s->nonce, s->o + s->n, v, ok, n);
	for(i=0; i<s->nout; i++)
		r->out[i] = value(r, &s->out[i], nil, n);
}

/* on the screen: from r->out to m's vertices from the o'th on */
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
		x = r->out[k];
		for(i=0; i<n; i++)
			v[i]->x[k] = x[i];
	}
	w = r->out[Pw];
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
		_progdiv(d, r->out[k], w, n);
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
	_progdiv(d, r->out[Pz], w, n);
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
		_progfix(f, r->out[Pu+k], 16, n);
		for(i=0; i<n; i++)
			if(k == 0)
				v[i]->v.uv.x = clamp(f[i], -0x80000000LL, 0x7FFFFFFF);
			else
				v[i]->v.uv.y = clamp(f[i], -0x80000000LL, 0x7FFFFFFF);
	}
	fill(full, _flflt(255, 0), n);
	for(k=0; k<4; k++){
		_progop(Omul, d, r->out[Pc+k], full, nil, n);
		_progfix(f, d, 0, n);
		for(i=0; i<n; i++){
			t = v[i];
			t->v.c = t->v.c<<8 | (u32int)clamp(f[i], 0, 255);
		}
	}
}

/*
 * The pixel part on n pixels whose inputs are in r->in; the colours are
 * r->out's. Kil makes ok[] 0, and the others go on.
 */
void
_progpixels(Regs *r, uchar *ok, int n)
{
	run(r, nil, ok, n);
}

/* the fields of the finished vertex at v, as they are passed on */
void
memprogfields(Memprog *p, uchar *v, u32int *pass)
{
	int i;

	for(i=0; i<4*p->npass; i++)
		fetch(p, i, &v, pass++, 1);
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
			run(m->regs, v, nil, j);
			project(m, ndone, j);
			ndone += j;
			j = 0;
		}
	}
	if(j > 0){
		run(m->regs, v, nil, j);
		project(m, ndone, j);
	}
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
	for(k=0; k<nx; k++){
		r->out[k] = r->in[k];
		for(i=0; i<n; i++)
			r->in[k][i] = x[i*nx + k];
	}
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
