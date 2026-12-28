/*
 * Layout of a Graph in ranks, so that edges go from one rank to a
 * later one.  "Along" is the way from rank to rank, down the page
 * or, for LR, to the right; "across" is the other.  All is in
 * character cells, which every way of drawing scales to its own.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <draw.h>
#include "md.h"

enum
{
	Maxwidth = 90,
};

typedef struct Apart Apart;
typedef struct Net Net;

struct Apart		/* b's middle is d or more after a's */
{
	Gnode	*a;
	Gnode	*b;
	int	d;
	Apart	*next;
};

struct Net		/* the edges out of one side of a vertex, in the gap after its rank */
{
	Gnode	*v;
	int	turned;
	int	c;		/* where it leaves */
	int	min;		/* of its line across */
	int	max;
	int	track;
	int	bent;
	Net	*next;
};

static Graph	*g;
static Apart	*aparts;
static Gnode	**order;	/* by rank and place in it */
static int	nvertex;
static int	nrank;

int
textlines(char *s)
{
	int n;

	for(n = 1; (s = strchr(s, '\n')) != nil; n++)
		s++;
	return n;
}

int
textwidth(char *s)
{
	char *e;
	int w, max;

	max = 0;
	for(; s != nil; s = e){
		e = strchr(s, '\n');
		if(e == nil)
			w = utfwidth(s);
		else
			w = utfwidth(smprint("%.*s", (int)(e++-s), s));
		if(w > max)
			max = w;
	}
	return max;
}

static Shape*
newshape(Diagram *d, int type, int x, int y)
{
	Shape *s;

	s = emalloc(sizeof *s);
	s->type = type;
	s->x = x;
	s->y = y;
	*d->tail = s;
	d->tail = &s->next;
	return s;
}

void
addshape(Diagram *d, int type, int x, int y, int w, int h)
{
	Shape *s;

	s = newshape(d, type, x, y);
	s->w = w;
	s->h = h;
}

/* text around x or from it on, from row y down */
void
addtext(Diagram *d, int type, int x, int y, char *text)
{
	char *e;

	for(; text != nil; text = e){
		e = strchr(text, '\n');
		if(e != nil)
			text = smprint("%.*s", (int)(e++-text), text);
		if(*text != '\0')
			newshape(d, type, x, y)->s = text;
		y++;
	}
}

void
addline(Diagram *d, Point *pt, int npt, Edge *e)
{
	Shape *s;

	s = newshape(d, Sline, 0, 0);
	s->pt = emalloc(npt*sizeof pt[0]);
	memmove(s->pt, pt, npt*sizeof pt[0]);
	s->npt = npt;
	s->dash = e->dash;
	s->thick = e->thick;
	s->arrow = e->arrow;
}

static void
size(Gnode *v)
{
	int w, h, t;

	w = textwidth(v->label);
	h = textlines(v->label);
	switch(v->shape){
	case Stext:
		break;
	case Sdiamond:
		w += w/2 + 5;
		h += 4;
		break;
	case Scylinder:
		w += 4;
		h += 3;
		break;
	case Scircle:
		if(w < 2){
			w = 5;
			h = 3;
			break;
		}
		w += 6;
		h += 4;
		break;
	default:
		w += 4;
		h += 2;
	}
	if(g->across){
		t = w;
		w = h;
		h = t;
	}
	v->csize = w | 1;	/* odd, to have a middle */
	v->msize = h;
}

/* turn the edges that lead back to where we came from */
static void
turn(Gnode *v)
{
	Edge *e;
	Gnode *t;

	v->mark = 1;
	for(e = g->edge; e != nil; e = e->next){
		if(e->from != v || e->turned)
			continue;
		t = e->to;
		if(t->mark == 1){
			e->to = e->from;
			e->from = t;
			e->turned = 1;
			e->arrow = (e->arrow&1)<<1 | e->arrow>>1;
		}else if(t->mark == 0)
			turn(t);
	}
	v->mark = 2;
}

static void
rank(void)
{
	Gnode *v;
	Edge *e;
	int len, more, r;

	len = 1;
	for(e = g->edge; e != nil; e = e->next)
		if(e->label != nil)
			len = 2;	/* labels get ranks of their own in between */
	do{
		more = 0;
		for(e = g->edge; e != nil; e = e->next)
			if(e->to->rank < e->from->rank + len){
				e->to->rank = e->from->rank + len;
				more = 1;
			}
	}while(more);

	/* bring those with nothing before them next to what they lead to */
	for(v = g->vertex; v != nil; v = v->next){
		r = -1;
		for(e = g->edge; e != nil; e = e->next){
			if(e->to == v)
				break;
			if(e->from == v && (r < 0 || e->to->rank - len < r))
				r = e->to->rank - len;
		}
		if(e == nil && r >= 0)
			v->rank = r;
	}
	nrank = 0;
	for(v = g->vertex; v != nil; v = v->next)
		if(v->rank >= nrank)
			nrank = v->rank + 1;
}

/* about how wide the ranks are side by side */
static int
width(void)
{
	Gnode *v;
	int r, w, max;

	w = 0;
	for(r = 0; r < nrank; r++){
		max = 0;
		for(v = g->vertex; v != nil; v = v->next)
			if(v->rank == r && v->msize > max)
				max = v->msize;
		w += max + 5;
	}
	return w;
}

static int
inside(Gnode *v, Cluster *c)
{
	Cluster *t;

	for(t = v->cluster; t != nil; t = t->parent)
		if(t == c)
			return 1;
	return 0;
}

static Cluster*
common(Gnode *a, Gnode *b)
{
	Cluster *c;

	for(c = a->cluster; c != nil; c = c->parent)
		if(inside(b, c))
			break;
	return c;
}

/* cut long edges into pieces from rank to rank, with a vertex between */
static void
cut(void)
{
	Edge *e, *n, *next;
	Gnode *v, *from, *to;
	Cluster *c;
	char *text;
	int r, mid;

	for(e = g->edge; e != nil; e = next){
		next = e->next;
		from = e->from;
		to = e->to;
		text = e->label;
		mid = (from->rank + to->rank)/2;
		c = common(from, to);
		for(r = from->rank+1; r < to->rank; r++){
			v = emalloc(sizeof *v);
			v->shape = Stext;
			v->rank = r;
			v->label = "";
			v->csize = 1;
			v->msize = 1;
			if(r == mid && text != nil){
				v->label = text;
				size(v);
				if(g->across)
					v->msize += 2;
			}
			v->cluster = c;
			v->next = g->vertex;
			g->vertex = v;

			n = emalloc(sizeof *n);
			*n = *e;
			n->from = v;
			n->inner = 1;
			n->arrow = e->arrow & 1;
			e->arrow &= 2;
			e->to = v;
			e->next = n;
			n->next = next;
			e = n;
		}
	}
}

static double
value(Gnode *v, Cluster *in)
{
	Cluster *c;

	for(c = v->cluster; c != nil && c->parent != in; c = c->parent)
		;
	return c == nil ? v->pos : c->pos;
}

/* a cluster stays together: the order is that of the clusters that differ */
static int
before(Gnode *a, Gnode *b)
{
	Cluster *c;
	double x, y;

	c = common(a, b);
	x = value(a, c);
	y = value(b, c);
	if(x == y)
		return (a > b) - (a < b);
	return x < y ? -1 : 1;
}

static int
ordercmp(void *a, void *b)
{
	Gnode *v, *w;

	v = *(Gnode**)a;
	w = *(Gnode**)b;
	if(v->rank != w->rank)
		return v->rank - w->rank;
	return before(v, w);
}

static void
clustermeans(void)
{
	Cluster *c;
	Gnode *v;
	int n;

	for(c = g->cluster; c != nil; c = c->next){
		n = 0;
		c->pos = 0;
		for(v = g->vertex; v != nil; v = v->next)
			if(inside(v, c)){
				c->pos += v->pos;
				n++;
			}
		if(n > 0)
			c->pos /= n;
	}
}

static void
sort(void)
{
	int i, n;

	clustermeans();
	qsort(order, nvertex, sizeof order[0], ordercmp);
	n = 0;
	for(i = 0; i < nvertex; i++){
		if(i > 0 && order[i]->rank != order[i-1]->rank)
			n = 0;
		order[i]->pos = n++;
	}
}

static int
crossings(void)
{
	Edge *e, *f;
	int n;

	n = 0;
	for(e = g->edge; e != nil; e = e->next)
		for(f = e->next; f != nil; f = f->next)
			if(e->from->rank == f->from->rank
			&& (e->from->pos - f->from->pos)*(e->to->pos - f->to->pos) < 0)
				n++;
	return n;
}

static void
putinorder(void)
{
	Gnode *v;
	Edge *e;
	double sum, *best;
	int i, n, pass, c, min;

	order = emalloc(nvertex*sizeof order[0]);
	best = emalloc(nvertex*sizeof best[0]);
	i = 0;
	for(v = g->vertex; v != nil; v = v->next){
		order[i] = v;
		v->pos = i++;
	}
	sort();
	min = -1;
	for(pass = 0; pass < 24; pass++){
		c = crossings();
		if(min < 0 || c < min){
			min = c;
			i = 0;
			for(v = g->vertex; v != nil; v = v->next)
				best[i++] = v->pos;
		}
		for(v = g->vertex; v != nil; v = v->next){
			sum = 0;
			n = 0;
			for(e = g->edge; e != nil; e = e->next){
				if(e->to == v && pass%2 == 0){
					sum += e->from->pos;
					n++;
				}
				if(e->from == v && pass%2 == 1){
					sum += e->to->pos;
					n++;
				}
			}
			if(n > 0)
				v->pos = sum/n + v->pos*.001;
		}
		sort();
	}
	i = 0;
	for(v = g->vertex; v != nil; v = v->next)
		v->pos = best[i++];
	sort();
}

static int
depthfrom(Gnode *v, Cluster *in)
{
	Cluster *c;
	int n;

	n = 0;
	for(c = v->cluster; c != in; c = c->parent)
		n++;
	return n;
}

static void
keepapart(Gnode *a, Gnode *b)
{
	Apart *p;
	Cluster *c;

	c = common(a, b);
	p = emalloc(sizeof *p);
	p->a = a;
	p->b = b;
	p->d = a->csize/2 + b->csize/2 + 1 + (g->across ? 1 : 3);
	p->d += 3*(depthfrom(a, c) + depthfrom(b, c));
	p->next = aparts;
	aparts = p;
}

static void
constrain(void)
{
	Cluster *c, *d;
	Gnode *v, *w;
	int i, r;

	for(i = 1; i < nvertex; i++)
		if(order[i]->rank == order[i-1]->rank)
			keepapart(order[i-1], order[i]);

	/* what is in a cluster and what is beside it, in any of its ranks */
	for(c = g->cluster; c != nil; c = c->next){
		c->rank0 = nrank;
		c->rank1 = -1;
		for(v = g->vertex; v != nil; v = v->next)
			if(inside(v, c)){
				c->used = 1;
				if(v->rank < c->rank0)
					c->rank0 = v->rank;
				if(v->rank > c->rank1)
					c->rank1 = v->rank;
			}
	}
	for(c = g->cluster; c != nil; c = c->next)
		for(v = g->vertex; v != nil; v = v->next){
			if(inside(v, c))
				continue;
			r = v->rank;
			for(d = v->cluster; d != nil && !inside(v, c); d = d->parent)
				if(d->parent == c->parent && d->rank0 <= c->rank1 && d->rank1 >= c->rank0)
					r = c->rank0;
			if(r < c->rank0 || r > c->rank1)
				continue;
			for(w = g->vertex; w != nil; w = w->next)
				if(inside(w, c) && before(v, w) < 0)
					keepapart(v, w);
				else if(inside(w, c))
					keepapart(w, v);
		}
}

static double
pull(Gnode *v)
{
	Edge *e;
	double sum;
	int n, k;

	sum = 0;
	n = 0;
	for(e = g->edge; e != nil; e = e->next){
		k = e->from->shape == Stext && e->to->shape == Stext ? 4 : 1;
		if(e->from == v){
			sum += k*e->to->pos;
			n += k;
		}else if(e->to == v){
			sum += k*e->from->pos;
			n += k;
		}
	}
	return n == 0 ? v->pos : sum/n;
}

/* mark v and all that is in line with it by straight edges */
static void
inline1(Gnode *v)
{
	Edge *e;

	v->mark = 1;
	for(e = g->edge; e != nil; e = e->next){
		if(e->from->c != e->to->c)
			continue;
		if(e->from == v && !e->to->mark)
			inline1(e->to);
		if(e->to == v && !e->from->mark)
			inline1(e->from);
	}
}

/* can what is marked move by d? */
static int
fits(int d)
{
	Apart *p;

	for(p = aparts; p != nil; p = p->next)
		if(p->b->c + p->b->mark*d - (p->a->c + p->a->mark*d) < p->d)
			return 0;
	return 1;
}

/* how much less straight are the edges when it does? */
static int
bends(int d)
{
	Edge *e;
	int n, now, then;

	n = 0;
	for(e = g->edge; e != nil; e = e->next){
		now = e->from->c - e->to->c;
		then = now + (e->from->mark - e->to->mark)*d;
		n += abs(then) - abs(now) + 2*((then != 0) - (now != 0));
	}
	return n;
}

static int
straighten(void)
{
	Gnode *v;
	Edge *e;
	int d, i, moved;

	moved = 0;
	for(e = g->edge; e != nil; e = e->next)
		for(i = 0; i < 2 && (d = e->to->c - e->from->c) != 0; i++){
			for(v = g->vertex; v != nil; v = v->next)
				v->mark = 0;
			inline1(i == 0 ? e->from : e->to);
			if(i == 1)
				d = -d;
			if(e->from->mark && e->to->mark || !fits(d) || bends(d) >= 0)
				continue;
			for(v = g->vertex; v != nil; v = v->next)
				v->c += v->mark*d;
			moved = 1;
		}
	return moved;
}

/*
 * places across: vertices are pulled to the middle of their
 * neighbours and pushed off each other in turns, then moved by whole
 * cells, with what is in line with them, to straighten edges.
 */
static void
place(void)
{
	Apart *p;
	Gnode *v;
	double over;
	int i, k, more, min;

	k = 0;
	for(i = 0; i < nvertex; i++){
		if(i > 0 && order[i]->rank != order[i-1]->rank)
			k = 0;
		order[i]->pos = k + order[i]->csize/2;
		k += order[i]->csize + 3;
	}
	for(i = 0; i < 100; i++){
		for(v = g->vertex; v != nil; v = v->next)
			v->pos = (v->pos + pull(v))/2;
		for(k = 0; k < 20; k++)
			for(p = aparts; p != nil; p = p->next){
				over = p->d - (p->b->pos - p->a->pos);
				if(over > 0){
					p->a->pos -= over/2;
					p->b->pos += over/2;
				}
			}
	}
	for(v = g->vertex; v != nil; v = v->next)
		v->c = floor(v->pos + .5);
	for(i = 0; i < 10*nvertex; i++){
		more = 0;
		for(p = aparts; p != nil; p = p->next)
			if(p->b->c - p->a->c < p->d){
				p->b->c = p->a->c + p->d;
				more = 1;
			}
		if(!more)
			break;
	}
	for(i = 0; i < 100 && straighten(); i++)
		;
	min = 0;
	for(v = g->vertex; v != nil; v = v->next){
		k = v->c - v->csize/2 - 3*depthfrom(v, nil);
		if(v == g->vertex || k < min)
			min = k;
	}
	for(v = g->vertex; v != nil; v = v->next)
		v->c -= min;
}

enum
{
	Above,
	Below,
};

/* turned edges are kept off the others at a vertex with both */
static int
port(Gnode *v, int side, int turned)
{
	return v->c + (turned ? v->off[side] : 0);
}

/* which side of the others is nearer to where the turned edges go? */
static void
ports(Gnode *v, int side)
{
	Edge *e;
	Gnode *w;
	int sum[2], n[2];

	memset(sum, 0, sizeof sum);
	memset(n, 0, sizeof n);
	for(e = g->edge; e != nil; e = e->next){
		if((side == Below ? e->from : e->to) != v)
			continue;
		w = side == Below ? e->to : e->from;
		sum[e->turned] += w->c;
		n[e->turned]++;
	}
	if(n[0] == 0 || n[1] == 0 || v->shape == Stext)
		return;
	v->off[side] = sum[1]*n[0] < sum[0]*n[1] ? -2 : 2;
}

static void
findboth(void)
{
	Edge *e, *f;

	for(e = g->edge; e != nil; e = e->next)
		for(f = g->edge; f != nil; f = f->next){
			if(!e->turned || f->turned)
				continue;
			if(e->from == f->from)
				e->from->both = 1;
			if(e->to == f->to)
				e->to->both = 1;
		}
}

static Net*
findnet(Net *n, Edge *e)
{
	for(; n != nil; n = n->next)
		if(n->v == e->from && n->turned == e->turned)
			return n;
	return nil;
}

/* n's line across has to come before m's: n leaves where an edge of m arrives */
static int
isbefore(Net *n, Net *m)
{
	Edge *e;

	if(n == m || !n->bent || !m->bent)
		return 0;
	for(e = g->edge; e != nil; e = e->next)
		if(e->from == m->v && e->turned == m->turned && port(e->to, Above, e->turned) == n->c)
			return 1;
	return 0;
}

/* give the nets of the gap after rank r tracks where they don't meet */
static int
tracks(Net *nets)
{
	Net *n, *m;
	int left, track, placed;

	left = 0;
	for(n = nets; n != nil; n = n->next)
		left += n->bent;
	for(track = 0; left > 0; track++){
		placed = 0;
		for(n = nets; n != nil; n = n->next){
			if(!n->bent || n->track >= 0)
				continue;
			for(m = nets; m != nil; m = m->next){
				if(m->track < 0 && isbefore(m, n))
					break;
				if(m->track == track && (isbefore(m, n) || n->min <= m->max && m->min <= n->max))
					break;
			}
			if(m == nil){
				n->track = track;
				placed++;
			}
		}
		for(n = nets; n != nil && placed == 0; n = n->next)
			if(n->bent && n->track < 0){	/* they go round in a circle */
				n->track = track;
				placed = 1;
			}
		left -= placed;
	}
	return track;
}

static Net*
makenets(int r)
{
	Net *nets, *n;
	Edge *e;
	int c;

	nets = nil;
	for(e = g->edge; e != nil; e = e->next){
		if(e->from->rank != r || e->hidden)
			continue;
		n = findnet(nets, e);
		if(n == nil){
			n = emalloc(sizeof *n);
			n->v = e->from;
			n->turned = e->turned;
			n->c = port(e->from, Below, e->turned);
			n->min = n->c;
			n->max = n->c;
			n->track = -1;
			n->next = nets;
			nets = n;
		}
		c = port(e->to, Above, e->turned);
		if(c < n->min)
			n->min = c;
		if(c > n->max)
			n->max = c;
		if(c != n->c)
			n->bent = 1;
	}
	return nets;
}

/* is there nothing in rank r but edges that pass? */
static int
passed(int r)
{
	Gnode *v;

	for(v = g->vertex; v != nil; v = v->next)
		if(v->rank == r && (v->shape != Stext || v->label[0] != '\0'))
			return 0;
	return 1;
}

/* along and across to x and y */
static Point
pt(Diagram *d, int m, int c)
{
	if(g->across)
		return Pt(g->flip ? d->w-1-m : m, c);
	return Pt(c, g->flip ? d->h-1-m : m);
}

static void
rect(Diagram *d, int type, int m, int c, int msize, int csize)
{
	Point a, b;

	a = pt(d, m, c);
	b = pt(d, m+msize-1, c+csize-1);
	addshape(d, type, a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, abs(b.x-a.x)+1, abs(b.y-a.y)+1);
}

/* depth of the clusters that begin at rank r, or end there */
static int
borders(int r, int end)
{
	Cluster *c, *t;
	int n, max;

	max = 0;
	for(c = g->cluster; c != nil; c = c->next){
		n = 0;
		for(t = c; t != nil; t = t->parent)
			if(t->used && (end ? t->rank1 : t->rank0) == r)
				n++;
		if(n > max)
			max = n;
	}
	return max;
}

/* clusters from c inwards, c too, that begin or end at the same rank as it */
static int
nested(Cluster *c, int end)
{
	Cluster *t, *u;
	int n, max;

	max = 0;
	for(t = g->cluster; t != nil; t = t->next){
		n = 1;
		for(u = t; u != nil && u != c; u = u->parent)
			if(u->used && (end ? u->rank1 == c->rank1 : u->rank0 == c->rank0))
				n++;
		if(u != nil && n > max)
			max = n;
	}
	return max;
}

static void
drawclusters(Diagram *d, int *start, int *end)
{
	Cluster *c;
	Gnode *v;
	int c0, c1, m0, m1, n;

	for(c = g->cluster; c != nil; c = c->next){
		if(!c->used)
			continue;
		c0 = 1<<30;
		c1 = 0;
		for(v = g->vertex; v != nil; v = v->next)
			if(inside(v, c)){
				n = 3*depthfrom(v, c->parent) - 1;
				if(v->c - v->csize/2 - n < c0)
					c0 = v->c - v->csize/2 - n;
				if(v->c + v->csize/2 + n > c1)
					c1 = v->c + v->csize/2 + n;
			}
		m0 = start[c->rank0] - 2*nested(c, 0);
		m1 = end[c->rank1] + 2*nested(c, 1) - 1;
		if(!g->across && c1-c0 < textwidth(c->label)+3)
			c1 = c0 + textwidth(c->label) + 3;
		rect(d, Sframe, m0, c0, m1-m0+1, c1-c0+1);
	}
}

/* does a line go through the n cells from x, y on? */
static int
crossed(Diagram *d, int x, int y, int n)
{
	Shape *s;
	Point a, b;
	int i;

	for(s = d->shape; s != nil; s = s->next)
		for(i = 0; i < s->npt-1; i++){
			a = s->pt[i];
			b = s->pt[i+1];
			if(a.x == b.x && a.x >= x && a.x < x+n && (a.y <= y) != (b.y < y))
				return 1;
		}
	return 0;
}

/* on the left, or on the right if an edge comes in there */
static void
labelclusters(Diagram *d)
{
	Cluster *c;
	Shape *s;
	int x, right, n;

	s = d->shape;
	for(c = g->cluster; c != nil; c = c->next){
		if(!c->used)
			continue;
		while(s->type != Sframe)
			s = s->next;
		n = textwidth(c->label);
		x = s->x + 2;
		right = s->x + s->w - 2 - n;
		if(crossed(d, x, s->y+1, n) && !crossed(d, right, s->y+1, n))
			x = right;
		addtext(d, Sleft, x, s->y+1, c->label);
		s = s->next;
	}
}

static void
drawvertex(Diagram *d, Gnode *v)
{
	Shape **last;
	Point a, b;
	int h;

	if(v->shape != Stext)
		rect(d, v->shape, v->m, v->c-v->csize/2, v->msize, v->csize);
	a = pt(d, v->m, v->c-v->csize/2);
	b = pt(d, v->m+v->msize-1, v->c+v->csize/2);
	h = textlines(v->label);
	if(v->shape == Scylinder)
		h--;
	last = d->tail;
	addtext(d, Stext, (a.x+b.x+1)/2, (a.y+b.y+1-h+(h%2 == 0))/2, v->label);
	for(; *last != nil; last = &(*last)->next)
		(*last)->half = (a.x+b.x)%2 * .5;
}

static void
drawedge(Diagram *d, Edge *e, int track)
{
	Point p[4];
	Edge part;
	int n, c0, c1, m0, m1;

	c0 = port(e->from, Below, e->turned);
	c1 = port(e->to, Above, e->turned);
	m0 = e->from->m + e->from->msize - 1;
	m1 = e->to->m;
	if(e->from->shape == Stext){
		if(e->from->label[0] != '\0')
			m0++;
		else
			m0 = e->from->m;	/* through the rank, too */
	}
	if(e->to->shape == Stext && e->to->label[0] != '\0')
		m1--;
	n = 0;
	p[n++] = pt(d, m0, c0);
	if(c0 != c1){
		p[n++] = pt(d, track, c0);
		p[n++] = pt(d, track, c1);
	}
	p[n++] = pt(d, m1, c1);
	part = *e;
	addline(d, p, n, &part);
}

Diagram*
layout(Graph *graph)
{
	Diagram *d;
	Gnode *v;
	Cluster *c;
	Edge *e;
	Net **nets;
	int *start, *end, *gap;
	int i, r, m, thick, step, w, n;

	g = graph;
	aparts = nil;
	for(v = g->vertex; v != nil; v = v->next)
		size(v);
	for(v = g->vertex; v != nil; v = v->next)
		if(v->mark == 0)
			turn(v);
	rank();
	if(g->across && width() > Maxwidth){	/* a page isn't as wide: go down it */
		g->across = 0;
		for(v = g->vertex; v != nil; v = v->next)
			size(v);
	}
	cut();
	findboth();
	nvertex = 0;
	for(v = g->vertex; v != nil; v = v->next){
		if(v->both && v->shape != Stext && v->csize < 7)
			v->csize = 7;
		nvertex++;
	}
	putinorder();
	constrain();
	place();
	for(v = g->vertex; v != nil; v = v->next){
		ports(v, Above);
		ports(v, Below);
	}

	d = emalloc(sizeof *d);
	d->tail = &d->shape;
	nets = emalloc(nrank*sizeof nets[0]);
	start = emalloc(nrank*sizeof start[0]);
	end = emalloc(nrank*sizeof end[0]);
	gap = emalloc(nrank*sizeof gap[0]);
	step = g->across ? 2 : 1;
	m = 0;
	for(r = 0; r < nrank; r++){
		m += 2*borders(r, 0);
		start[r] = m;
		thick = 0;
		for(v = g->vertex; v != nil; v = v->next)
			if(v->rank == r && v->msize > thick)
				thick = v->msize;
		for(v = g->vertex; v != nil; v = v->next)
			if(v->rank == r){
				v->m = m;
				if(v->shape != Stext || v->label[0] != '\0')
					v->m += (thick - v->msize)/2;
				else
					v->msize = thick;	/* an edge that passes */
			}
		m += thick;
		end[r] = m;
		m += 2*borders(r, 1);
		gap[r] = m;
		if(r == nrank-1)
			break;
		nets[r] = makenets(r);
		n = tracks(nets[r]);
		if(n > 0)
			m += (g->across ? 2 : 1) + step*n;
		else if(!passed(r+1))
			m += g->across ? 4 : 2;
	}
	d->h = m;
	d->w = 0;
	for(v = g->vertex; v != nil; v = v->next){
		w = v->c + v->csize/2 + 1 + 3*depthfrom(v, nil);
		if(w > d->w)
			d->w = w;
	}
	for(c = g->cluster; c != nil && !g->across; c = c->next)
		if(c->used && textwidth(c->label)+4 > d->w)
			d->w = textwidth(c->label)+4;
	if(g->across){
		i = d->w;
		d->w = d->h;
		d->h = i;
	}
	drawclusters(d, start, end);
	for(e = g->edge; e != nil; e = e->next){
		if(e->hidden)
			continue;
		r = e->from->rank;
		n = findnet(nets[r], e)->track;
		drawedge(d, e, gap[r] + (g->across ? 1 : 0) + step*n);
	}
	labelclusters(d);
	for(v = g->vertex; v != nil; v = v->next)
		drawvertex(d, v);
	return d;
}
