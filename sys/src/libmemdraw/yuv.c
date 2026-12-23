#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/*
 * 'V': a YCbCr picture in three GREY8 planes, converted and scaled
 * into a rectangle in one pass. A source row is stretched to the
 * width drawn once and kept while the rows drawn need it. Fixed
 * point is wide enough for the result to be within 1 of real
 * arithmetic (draw3d's doc/video.md, section 4).
 */

enum
{
	Pbits	= 46,	/* fraction of a position in the luma plane */
	Wbits	= 12,	/* of a bilinear weight */
	Rbits	= 8,	/* of a sample in a stretched row */
	Cbits	= 13,	/* of a matrix coefficient */
	Sbits	= 7,	/* of a sample between two rows */
	Sdrop	= Rbits+Wbits - Sbits,
	Nstrip	= 16,	/* rows made at once for memimagedraw */
};

typedef struct Tap Tap;
typedef struct Plane Plane;
typedef struct Matrix Matrix;

/* where a sample comes from on one axis: i and j, f of j */
struct Tap
{
	int	i;
	int	j;
	int	f;
};

struct Plane
{
	uchar	*a;	/* its first byte */
	int	bpl;
	int	w;
	int	h;
	int	hx;	/* half the luma's width */
	int	hy;
	Tap	*tap;
	int	*row[2];	/* stretched rows */
	int	n[2];	/* and which they are, or -1 */
};

struct Matrix
{
	int	y0;	/* luma's black */
	int	y;
	int	rv;
	int	gu;
	int	gv;
	int	bu;
};

/* by Yfull and Ybt709, in units of 1/8192 */
static Matrix matrices[] = {
	{16,	9539,	13075,	-3209,	-6660,	16525},
	{16,	9539,	14686,	-1747,	-4366,	17305},
	{0,	8192,	11485,	-2819,	-5850,	14516},
	{0,	8192,	12901,	-1535,	-3835,	15201},
};

#define	clamp8(v)	((uint)(v) <= 255? (v): (v) < 0? 0: 255)

/* whether the planes make a picture: 4:2:0, 4:2:2 or 4:4:4 */
int
memyuvok(Memimage *y, Memimage *u, Memimage *v)
{
	int w, h;

	if(y->chan != GREY8 || u->chan != GREY8 || v->chan != GREY8)
		return 0;
	if(y->layer != nil || u->layer != nil || v->layer != nil)
		return 0;
	w = Dx(u->r);
	h = Dy(u->r);
	if(w != Dx(v->r) || h != Dy(v->r))
		return 0;
	return (w == Dx(y->r) || w == (Dx(y->r)+1)/2)
		&& (h == Dy(y->r) || h == (Dy(y->r)+1)/2);
}

static void
mktap(Tap *t, vlong p, int half, int n, int smooth)
{
	int s;

	s = Pbits+half;
	t->f = 0;
	if(smooth){
		p -= 1LL<<(s-1);
		t->f = (p>>(s-Wbits)) & ((1<<Wbits)-1);
	}
	p >>= s;
	t->i = p < 0? 0: p >= n? n-1: p;
	p++;
	t->j = p < 0? 0: p >= n? n-1: p;
}

static void
stretch(int *o, uchar *s, Tap *t, int n)
{
	int a, b;

	for(; n > 0; n--, t++){
		a = s[t->i];
		b = s[t->j];
		*o++ = ((a<<Wbits) + t->f*(b-a) + (1<<(Wbits-Rbits-1)))>>(Wbits-Rbits);
	}
}

/* the two stretched rows t is between */
static void
rows(Plane *p, Tap *t, int n, int **a, int **b)
{
	int *r;

	if(p->n[0] != t->i && p->n[1] == t->i){
		r = p->row[0];
		p->row[0] = p->row[1];
		p->row[1] = r;
		p->n[1] = p->n[0];
		p->n[0] = t->i;
	}
	if(p->n[0] != t->i){
		stretch(p->row[0], p->a + t->i*p->bpl, p->tap, n);
		p->n[0] = t->i;
	}
	*a = *b = p->row[0];
	if(t->f == 0 || t->j == t->i)
		return;
	if(p->n[1] != t->j){
		stretch(p->row[1], p->a + t->j*p->bpl, p->tap, n);
		p->n[1] = t->j;
	}
	*b = p->row[1];
}

/* whether _memyuvdraw can write the pixels itself */
int
_memyuvdirect(Memyuvparam *par)
{
	Memimage *d;

	d = par->dst;
	return (par->op == S || par->op == SoverD) && d->depth == 32
		&& d->nbits[CRed] == 8 && d->nbits[CGreen] == 8 && d->nbits[CBlue] == 8;
}

/* the part clipr of the picture, in a dst that _memyuvdirect takes */
static void
direct(Memyuvparam *par, Rectangle clipr)
{
	Memimage *d, *im[3];
	Plane pl[3], *p;
	Tap *taps, t[3];
	Matrix *m;
	uchar *a;
	u32int *o, fill;
	int *buf, *y0, *y1, *u0, *u1, *v0, *v1;
	int i, x, y, n, smooth, w, u, v, l, r, g, b, rs, gs, bs, rnd, black, fy, fc;
	vlong step[2], min[2], pos;

	d = par->dst;
	n = Dx(clipr);
	smooth = par->flags & Tsmooth;
	m = matrices;
	if(par->flags & Ybt709)
		m += 1;
	if(par->flags & Yfull)
		m += 2;
	rs = d->shift[CRed];
	gs = d->shift[CGreen];
	bs = d->shift[CBlue];
	fill = ~(0xFFU<<rs | 0xFFU<<gs | 0xFFU<<bs);

	taps = malloc(2*n*sizeof(Tap));
	buf = nil;
	if(smooth)
		buf = malloc(6*n*sizeof(int));
	if(taps == nil || smooth && buf == nil){
		free(taps);
		free(buf);
		return;
	}

	/* rounded up, so a position between two texels takes the second */
	step[0] = (((vlong)par->sr.max.x - par->sr.min.x)<<(Pbits-16)) + (u32int)Dx(par->r) - 1;
	step[0] /= (u32int)Dx(par->r);
	step[1] = (((vlong)par->sr.max.y - par->sr.min.y)<<(Pbits-16)) + (u32int)Dy(par->r) - 1;
	step[1] /= (u32int)Dy(par->r);
	min[0] = ((vlong)par->sr.min.x<<(Pbits-16)) - ((vlong)par->y->r.min.x<<Pbits);
	min[1] = ((vlong)par->sr.min.y<<(Pbits-16)) - ((vlong)par->y->r.min.y<<Pbits);

	im[0] = par->y;
	im[1] = par->u;
	im[2] = par->v;
	for(i = 0; i < 3; i++){
		p = &pl[i];
		p->a = byteaddr(im[i], im[i]->r.min);
		p->bpl = im[i]->width*sizeof(ulong);
		p->w = Dx(im[i]->r);
		p->h = Dy(im[i]->r);
		p->hx = p->w != pl[0].w;
		p->hy = p->h != pl[0].h;
		p->tap = i == 0? taps: taps+n;
		p->row[0] = buf + 2*i*n;
		p->row[1] = p->row[0] + n;
		p->n[0] = p->n[1] = -1;
	}
	pos = min[0] + (u32int)(clipr.min.x - par->r.min.x)*step[0] + (step[0]+1)/2;
	for(x = 0; x < n; x++){
		mktap(&pl[0].tap[x], pos, 0, pl[0].w, smooth);
		mktap(&pl[1].tap[x], pos, pl[1].hx, pl[1].w, smooth);
		pos += step[0];
	}

	pos = min[1] + (u32int)(clipr.min.y - par->r.min.y)*step[1] + (step[1]+1)/2;
	for(y = clipr.min.y; y < clipr.max.y; y++, pos += step[1]){
		a = byteaddr(d, Pt(clipr.min.x, y));
		o = (u32int*)a;
		for(i = 0; i < 3; i++)
			mktap(&t[i], pos, pl[i].hy, pl[i].h, smooth);
		if(!smooth){
			uchar *yp, *up, *vp;
			Tap *ty, *tc;

			yp = pl[0].a + t[0].i*pl[0].bpl;
			up = pl[1].a + t[1].i*pl[1].bpl;
			vp = pl[2].a + t[2].i*pl[2].bpl;
			ty = pl[0].tap;
			tc = pl[1].tap;
			black = m->y0*m->y - (1<<(Cbits-1));
			for(x = 0; x < n; x++, ty++, tc++){
				l = yp[ty->i]*m->y - black;
				u = (int)up[tc->i] - 128;
				v = (int)vp[tc->i] - 128;
				r = (l + m->rv*v)>>Cbits;
				g = (l + m->gu*u + m->gv*v)>>Cbits;
				b = (l + m->bu*u)>>Cbits;
				*o++ = fill | clamp8(r)<<rs | clamp8(g)<<gs | clamp8(b)<<bs;
			}
			continue;
		}
		rows(&pl[0], &t[0], n, &y0, &y1);
		rows(&pl[1], &t[1], n, &u0, &u1);
		rows(&pl[2], &t[2], n, &v0, &v1);
		fy = t[0].f;
		fc = t[1].f;
		w = 1<<Wbits;
		rnd = 1<<(Sdrop-1);
		black = (m->y0<<Sbits)*m->y - (1<<(Cbits+Sbits-1));
		for(x = 0; x < n; x++){
			l = ((*y0++*(w-fy) + *y1++*fy + rnd)>>Sdrop)*m->y - black;
			u = ((*u0++*(w-fc) + *u1++*fc + rnd)>>Sdrop) - (128<<Sbits);
			v = ((*v0++*(w-fc) + *v1++*fc + rnd)>>Sdrop) - (128<<Sbits);
			r = (l + m->rv*v)>>(Cbits+Sbits);
			g = (l + m->gu*u + m->gv*v)>>(Cbits+Sbits);
			b = (l + m->bu*u)>>(Cbits+Sbits);
			*o++ = fill | clamp8(r)<<rs | clamp8(g)<<gs | clamp8(b)<<bs;
		}
	}
	free(taps);
	free(buf);
}

/*
 * Draw the part clipr of the picture. par->r is where all of par->sr
 * goes in par->dst, which is not a layer. Any dst but a plain 32-bit
 * one, and any op that reads it, gets the picture through memimagedraw.
 */
void
_memyuvdraw(Memyuvparam *par, Rectangle clipr)
{
	Memyuvparam sp;
	Memimage *s;
	Rectangle r;
	int dy;

	if(_memyuvdirect(par)){
		direct(par, clipr);
		return;
	}
	r = Rect(0, 0, Dx(clipr), Nstrip);
	s = allocmemimage(r, XRGB32);
	if(s == nil)
		return;
	sp = *par;
	sp.dst = s;
	sp.op = S;
	sp.r = rectsubpt(par->r, clipr.min);
	while(clipr.min.y < clipr.max.y){
		dy = Dy(clipr);
		if(dy > Nstrip)
			dy = Nstrip;
		r.max.y = dy;
		memsync(s, r, Mover);
		direct(&sp, r);
		memimagedraw(par->dst, Rect(clipr.min.x, clipr.min.y, clipr.max.x, clipr.min.y+dy), s, ZP, nil, ZP, par->op);
		clipr.min.y += dy;
		sp.r = rectsubpt(sp.r, Pt(0, dy));
	}
	freememimage(s);
}

/* bring the CPU's copies up to date before _memyuvdraw (memsync) */
void
memyuvsync(Memyuvparam *par, Rectangle clipr)
{
	static Memdrawparam avoid;

	memsync(par->dst, clipr, Mwrite);
	memsync(par->y, par->y->r, Mread);
	memsync(par->u, par->u->r, Mread);
	memsync(par->v, par->v->r, Mread);

	/* keep a software cursor out of the way, as memaffinewarp does */
	avoid.dst = par->dst;
	avoid.r = clipr;
	hwdraw(&avoid);
}

void
memyuv(Memimage *dst, Rectangle r, Memimage *y, Memimage *u, Memimage *v, Rectangle sr, int flags, int op)
{
	Memyuvparam par;
	Rectangle clipr;

	clipr = r;
	if(!memyuvok(y, u, v))
		return;
	if(sr.min.x >= sr.max.x || sr.min.y >= sr.max.y)
		return;
	if(!rectclip(&clipr, dst->r) || !rectclip(&clipr, dst->clipr))
		return;
	par.dst = dst;
	par.y = y;
	par.u = u;
	par.v = v;
	par.r = r;
	par.sr = sr;
	par.flags = flags;
	par.op = op;
	memyuvdraw(&par, clipr);
}
