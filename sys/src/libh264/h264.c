/*
 * H.264's headers, reference frames and output order, by ITU-T
 * H.264's clauses 7.3, 8.2 and C.4.
 */
#include <u.h>
#include <libc.h>
#include <avc.h>
#include <h264.h>

typedef struct Bits Bits;
struct Bits
{
	uchar	*p;
	int	n;	/* bits */
	int	i;
	int	bad;
};

/* a slice header's fields that only this file needs */
typedef struct Hdr Hdr;
struct Hdr
{
	int	idr, refidc;
	int	framenum;
	int	poclsb, deltabottom, delta[2];
	int	longidr;
	int	nmmco;		/* -1 sliding window */
	int	mmco[66][3];
	int	nmod[2];
	int	mod[2][66][2];
};

enum {
	Hdrmax	= 4096,		/* no header is longer */
};

static uchar zig4[16] = {
	0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15,
};
static uchar zig8[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
	12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

/* tables 7-3 and 7-4, in the stream's order */
static uchar def4[2][16] = {
	{6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42},
	{10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34},
};
static uchar def8[2][64] = {
	{6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23,
	23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27,
	27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
	31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42},
	{9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21,
	21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24,
	24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
	27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35},
};

static int
fail(Avc *a, char *s)
{
	a->err = s;
	return -1;
}

static ulong
get(Bits *b, int n)
{
	ulong v;

	if(n > b->n - b->i){
		b->bad = 1;
		b->i = b->n;
		return 0;
	}
	for(v = 0; n > 0; n--){
		v = v<<1 | b->p[b->i>>3]>>(7 - (b->i&7)) & 1;
		b->i++;
	}
	return v;
}

/* ue(v) */
static ulong
ue(Bits *b)
{
	int n;

	for(n = 0; get(b, 1) == 0; n++)
		if(b->bad || n == 31){
			b->bad = 1;
			return 0;
		}
	return (1UL<<n) - 1 + get(b, n);
}

/* ue(v) of at most max */
static int
uemax(Bits *b, ulong max)
{
	ulong v;

	v = ue(b);
	if(v > max){
		b->bad = 1;
		return 0;
	}
	return v;
}

static int
se(Bits *b)
{
	ulong v;

	v = ue(b);
	return v & 1 ? (int)(v/2 + 1) : -(int)(v/2);
}

/* se(v) from lo to hi */
static int
semax(Bits *b, int lo, int hi)
{
	int v;

	v = se(b);
	if(v < lo || v > hi){
		b->bad = 1;
		return 0;
	}
	return v;
}

/* the NAL unit's bytes without the emulation prevention, at most max */
static int
unescape(uchar *d, int max, uchar *p, ulong n)
{
	uchar *d0;
	int z;

	d0 = d;
	z = 0;
	for(; n > 0 && d < d0+max; n--, p++){
		if(z >= 2 && *p == 3){
			z = 0;
			continue;
		}
		z = *p == 0 ? z+1 : 0;
		*d++ = *p;
	}
	return d - d0;
}

/* is there more than the trailing bits */
static int
more(Bits *b)
{
	int i;

	for(i = b->n-1; i > b->i; i--)
		if(b->p[i>>3]>>(7 - (i&7)) & 1)
			return 1;
	return 0;
}

static void
lists(Bits *b, uchar *has, uchar list[8][64], int n)
{
	int i, j, m, last, next;

	memset(has, 0, 8);
	for(i = 0; i < n; i++){
		if(!get(b, 1))
			continue;
		has[i] = 2;
		m = i < 6 ? 16 : 64;
		last = next = 8;
		for(j = 0; j < m; j++){
			if(next != 0){
				next = last + semax(b, -128, 127) & 0xff;
				if(j == 0 && next == 0){
					has[i] = 1;
					break;
				}
			}
			if(next != 0)
				last = next;
			list[i][j] = last;
		}
	}
}

/*
 * The matrices in force: list i as given, or the default, or, left
 * out, the one before it of its kind; the first of a kind falls back
 * on the sequence's, or on the default if that has none (table 7-2).
 */
static void
matrices(Avcpic *p, Avcsps *s, Avcpps *pp)
{
	uchar l[8][64], prev[8][64], *has, *q, *d;
	int i, j, k, n, any;

	memset(l, 16, sizeof l);
	any = 0;
	for(k = 0; k < 2; k++){
		if(k == 0 ? !s->scaling : !pp->scaling)
			continue;
		has = k == 0 ? s->has : pp->has;
		memmove(prev, l, sizeof l);
		for(i = 0; i < 8; i++){
			n = i < 6 ? 16 : 64;
			d = i < 6 ? def4[i/3] : def8[i-6];
			if(has[i] == 2)
				q = k == 0 ? s->list[i] : pp->list[i];
			else if(has[i] == 1)
				q = d;
			else if(i != 0 && i != 3 && i < 6)
				q = l[i-1];
			else
				q = any ? prev[i] : d;
			memmove(l[i], q, n);
		}
		any = 1;
	}
	for(i = 0; i < 6; i++)
		for(j = 0; j < 16; j++)
			p->scale4[i][zig4[j]] = l[i][j];
	for(i = 0; i < 2; i++)
		for(j = 0; j < 64; j++)
			p->scale8[i][zig8[j]] = l[6+i][j];
}

static void
hrd(Bits *b)
{
	int n;

	n = uemax(b, 31) + 1;
	get(b, 8);
	for(; n > 0; n--){
		ue(b);
		ue(b);
		get(b, 1);
	}
	get(b, 20);
}

static void
vui(Bits *b, Avcsps *s)
{
	int nal, vcl;

	if(get(b, 1) && get(b, 8) == 255)	/* aspect ratio */
		get(b, 32);
	if(get(b, 1))		/* overscan */
		get(b, 1);
	if(get(b, 1)){		/* video signal type */
		get(b, 3);
		s->fullrange = get(b, 1);
		if(get(b, 1)){
			get(b, 16);
			s->matrix = get(b, 8);
		}
	}
	if(get(b, 1)){		/* chroma location */
		ue(b);
		ue(b);
	}
	if(get(b, 1)){		/* timing */
		s->tick = get(b, 32);
		s->timescale = get(b, 32);
		get(b, 1);
	}
	if(nal = get(b, 1))
		hrd(b);
	if(vcl = get(b, 1))
		hrd(b);
	if(nal || vcl)
		get(b, 1);
	get(b, 1);
	if(get(b, 1)){		/* bitstream restriction */
		get(b, 1);
		ue(b);
		ue(b);
		ue(b);
		ue(b);
		s->reorder = uemax(b, Avcmaxref);
		s->dpb = uemax(b, Avcmaxref);
	}
}

/* its number, or -1 */
static int
readsps(Avc *a, Bits *b)
{
	Avcsps *s, t;
	int i, id, w, h, c[4];

	s = &t;
	memset(s, 0, sizeof *s);
	s->matrix = 2;
	s->reorder = s->dpb = -1;
	s->chroma = 1;
	s->profile = get(b, 8);
	s->constr = get(b, 8);
	s->level = get(b, 8);
	id = uemax(b, nelem(a->sps)-1);
	switch(s->profile){
	case 100: case 110: case 122: case 244: case 44:
	case 83: case 86: case 118: case 128:
		s->chroma = uemax(b, 3);
		if(s->chroma > 1)
			return fail(a, "not 4:2:0");
		if(ue(b) != 0 || ue(b) != 0)
			return fail(a, "not 8 bits deep");
		if(get(b, 1))
			return fail(a, "transform bypass");
		if(s->scaling = get(b, 1))
			lists(b, s->has, s->list, 8);
	}
	s->lframenum = uemax(b, 12) + 4;
	s->poctype = uemax(b, 2);
	if(s->poctype == 0)
		s->lpoclsb = uemax(b, 12) + 4;
	else if(s->poctype == 1){
		s->deltazero = get(b, 1);
		s->offnonref = se(b);
		s->offbottom = se(b);
		s->ncycle = uemax(b, 255);
		for(i = 0; i < s->ncycle; i++)
			s->offref[i] = se(b);
	}
	s->nref = uemax(b, Avcmaxref);
	s->gaps = get(b, 1);
	s->mbw = w = uemax(b, 255) + 1;
	s->mbh = h = uemax(b, 255) + 1;
	if(!get(b, 1))
		return fail(a, "interlaced");
	s->direct8 = get(b, 1);
	if(get(b, 1)){
		for(i = 0; i < 4; i++){
			c[i] = uemax(b, 2048);
			s->crop[i] = s->chroma ? 2*c[i] : c[i];
		}
		if(s->crop[0]+s->crop[1] >= w*16 || s->crop[2]+s->crop[3] >= h*16)
			return fail(a, "bad cropping");
	}
	if(get(b, 1))
		vui(b, s);
	if(b->bad)
		return fail(a, "bad sequence header");
	s->ok = 1;
	if(memcmp(&a->sps[id], s, sizeof *s) != 0){
		if(a->cur == &a->sps[id])
			a->cur = nil;
		a->sps[id] = *s;
	}
	return id;
}

static int
readpps(Avc *a, Bits *b)
{
	Avcpps *s, t;
	int id;

	s = &t;
	memset(s, 0, sizeof *s);
	id = uemax(b, nelem(a->pps)-1);
	s->sps = uemax(b, nelem(a->sps)-1);
	s->cabac = get(b, 1);
	s->bottompoc = get(b, 1);
	if(ue(b) != 0)
		return fail(a, "slice groups");
	s->nref[0] = uemax(b, 31) + 1;
	s->nref[1] = uemax(b, 31) + 1;
	s->wpred = get(b, 1);
	s->wbipred = get(b, 2);
	s->qp = semax(b, -26, 25) + 26;
	se(b);
	s->chromaqp[0] = s->chromaqp[1] = semax(b, -12, 12);
	s->deblock = get(b, 1);
	s->constrintra = get(b, 1);
	s->redundant = get(b, 1);
	if(!b->bad && more(b)){
		s->transform8 = get(b, 1);
		if(s->scaling = get(b, 1))
			lists(b, s->has, s->list, s->transform8 ? 8 : 6);
		s->chromaqp[1] = semax(b, -12, 12);
	}
	if(b->bad || s->wbipred == 3)
		return fail(a, "bad picture header");
	s->ok = 1;
	a->pps[id] = *s;
	return 0;
}

/* table A-1's MaxDpbMbs, in frames of this size */
static int
dpbframes(Avcsps *s)
{
	static struct {
		int level, mbs;
	} t[] = {
		10, 396,	11, 900,	12, 2376,	13, 2376,
		20, 2376,	21, 4752,	22, 8100,	30, 8100,
		31, 18000,	32, 20480,	40, 32768,	41, 32768,
		42, 34816,	50, 110400,	51, 184320,	52, 184320,
	};
	int i, n;

	n = Avcmaxref;
	for(i = 0; i < nelem(t); i++)
		if(s->level <= t[i].level){
			n = t[i].mbs/(s->mbw*s->mbh);
			break;
		}
	if(s->level == 11 && s->constr & 0x10 && s->profile < 100)	/* level 1b */
		n = 396/(s->mbw*s->mbh);
	if(s->dpb >= 0)
		n = s->dpb;
	if(n < s->nref)
		n = s->nref;
	if(n < 1)
		n = 1;
	return n > Avcmaxref ? Avcmaxref : n;
}

/* show the frame that is due first; 0 if none waits */
static int
bump(Avc *a)
{
	Avcframe *f, *m;

	m = nil;
	for(f = a->dpb; f < a->dpb+a->ndpb; f++)
		if(f->show && (m == nil || f->order < m->order))
			m = f;
	if(m == nil)
		return 0;
	m->show = 0;
	if(a->nshow < nelem(a->show))
		a->show[a->nshow++] = m->surf;
	return 1;
}

static int
waiting(Avc *a)
{
	int i, n;

	n = 0;
	for(i = 0; i < a->ndpb; i++)
		n += a->dpb[i].show;
	return n;
}

/* forget the frames that are neither references nor to be shown */
static void
sweep(Avc *a)
{
	Avcframe *f, *t;

	t = a->dpb;
	for(f = a->dpb; f < a->dpb+a->ndpb; f++)
		if(f->ref || f->show)
			*t++ = *f;
	a->ndpb = t - a->dpb;
}

static void
unref(Avc *a)
{
	int i;

	for(i = 0; i < a->ndpb; i++)
		a->dpb[i].ref = 0;
}

/* the stream ends, or begins anew: show what waits */
void
avcflush(Avc *a)
{
	while(bump(a))
		;
	unref(a);
	a->ndpb = 0;
}

/* a surface that holds no frame still wanted */
static int
newsurf(Avc *a)
{
	int i, j, s;

	for(s = 0; s < Avcmaxsurf; s++){
		for(i = 0; i < a->ndpb; i++)
			if(a->dpb[i].surf == s)
				break;
		for(j = 0; j < a->nshow; j++)
			if(a->show[j] == s)
				break;
		if(i == a->ndpb && j == a->nshow)
			return s;
	}
	return -1;
}

/* the sliding window (8.2.5.3): room for one more reference */
static void
slide(Avc *a)
{
	Avcframe *f, *m;
	int n;

	n = 0;
	m = nil;
	for(f = a->dpb; f < a->dpb+a->ndpb; f++){
		if(f->ref)
			n++;
		if(f->ref == Avcshort && (m == nil || f->picnum < m->picnum))
			m = f;
	}
	if(n >= (a->cur->nref > 0 ? a->cur->nref : 1) && m != nil)
		m->ref = 0;
}

/*
 * Keep f, showing others to make room (C.4.5). A frame that is no
 * reference and is due before all that wait needs no room: it is
 * shown.
 */
static void
store(Avc *a, Avcframe *f)
{
	Avcframe *q;
	int i;

	for(sweep(a); a->ndpb >= a->dpbsize; sweep(a)){
		if(!f->ref){
			for(i = 0; i < a->ndpb; i++)
				if(a->dpb[i].show && a->dpb[i].order < f->order)
					break;
			if(i == a->ndpb){
				a->show[a->nshow++] = f->surf;
				return;
			}
		}
		if(!bump(a)){	/* a damaged stream: too many references */
			q = a->dpb;
			for(i = 1; i < a->ndpb; i++)
				if(a->dpb[i].picnum < q->picnum)
					q = &a->dpb[i];
			q->ref = 0;
		}
	}
	a->dpb[a->ndpb++] = *f;
	for(i = waiting(a); i > a->reorder; i--)
		bump(a);
}

/* FrameNumWrap and the picture numbers of 8.2.4.1 */
static void
picnums(Avc *a, int framenum)
{
	Avcframe *f;

	for(f = a->dpb; f < a->dpb+a->ndpb; f++)
		if(f->ref == Avcshort){
			f->picnum = f->framenum;
			if(f->framenum > framenum)
				f->picnum -= 1<<a->cur->lframenum;
		}
}

/* picture order counts (8.2.1) of a frame, and what the next one needs */
static void
order(Avc *a, Hdr *h, int *poc)
{
	Avcsps *s;
	int max, msb, off, n, exp, i, sum;

	s = a->cur;
	if(s->poctype == 0){
		max = 1<<s->lpoclsb;
		if(h->idr)
			a->prevmsb = a->prevlsb = 0;
		msb = a->prevmsb;
		if(h->poclsb < a->prevlsb && a->prevlsb - h->poclsb >= max/2)
			msb += max;
		else if(h->poclsb > a->prevlsb && h->poclsb - a->prevlsb > max/2)
			msb -= max;
		poc[0] = msb + h->poclsb;
		poc[1] = poc[0] + h->deltabottom;
		if(h->refidc){
			a->prevmsb = msb;
			a->prevlsb = h->poclsb;
		}
		return;
	}
	if(h->idr)
		off = 0;
	else{
		off = a->prevoff;
		if(a->prevnum > h->framenum)
			off += 1<<s->lframenum;
	}
	a->prevoff = off;
	a->prevnum = h->framenum;
	n = off + h->framenum;
	if(s->poctype == 2){
		poc[0] = poc[1] = 2*n - (h->refidc == 0 && !h->idr);
		return;
	}
	if(s->ncycle == 0)
		n = 0;
	if(h->refidc == 0 && n > 0)
		n--;
	exp = 0;
	if(n > 0){
		sum = 0;
		for(i = 0; i < s->ncycle; i++)
			sum += s->offref[i];
		exp = (n-1)/s->ncycle*sum;
		for(i = 0; i <= (n-1)%s->ncycle; i++)
			exp += s->offref[i];
	}
	if(h->refidc == 0)
		exp += s->offnonref;
	poc[0] = exp + h->delta[0];
	poc[1] = poc[0] + s->offbottom + h->delta[1];
}

/*
 * frame_num skipped some (8.2.5.2): frames made up for them, with the
 * pixels of the last reference, slide the others out. Nothing shows
 * them.
 */
static void
gap(Avc *a, int framenum)
{
	Avcframe f, *q;
	Hdr h;
	int n, max, i;

	max = 1<<a->cur->lframenum;
	n = (framenum - a->prevref + max) % max - 1;
	if(n > Avcmaxref){		/* the first of them would only slide out */
		a->prevref = (framenum - Avcmaxref - 1 + max) % max;
		n = Avcmaxref;
	}
	for(; n > 0; n--){
		a->prevref = (a->prevref + 1) % max;
		memset(&h, 0, sizeof h);
		h.framenum = a->prevref;
		h.refidc = 1;
		memset(&f, 0, sizeof f);
		if(a->cur->poctype != 0)
			order(a, &h, f.poc);
		picnums(a, a->prevref);
		q = nil;
		for(i = 0; i < a->ndpb; i++)
			if(a->dpb[i].ref == Avcshort
			&& (q == nil || a->dpb[i].picnum > q->picnum))
				q = &a->dpb[i];
		if(q == nil)
			return;
		f.surf = q->surf;
		f.idx = -1;
		f.missing = 1;
		f.ref = Avcshort;
		f.order = f.poc[0] < f.poc[1] ? f.poc[0] : f.poc[1];
		f.framenum = f.picnum = a->prevref;
		slide(a);
		store(a, &f);
	}
}

/* give each reference its index: a new one takes the one longest unused */
static void
indices(Avc *a)
{
	Avcframe *f;
	Avcref *r;
	int i, j, busy;

	a->age++;
	memset(a->pic.ref, 0, sizeof a->pic.ref);
	busy = 0;
	for(f = a->dpb; f < a->dpb+a->ndpb; f++)
		if(f->ref && f->idx >= 0)
			busy |= 1<<f->idx;
	for(f = a->dpb; f < a->dpb+a->ndpb; f++){
		if(!f->ref)
			continue;
		if(f->idx < 0){
			j = -1;
			for(i = 0; i < Avcmaxref; i++)
				if((busy & 1<<i) == 0 && (j < 0 || a->used[i] < a->used[j]))
					j = i;
			f->idx = j;
			busy |= 1<<j;
		}
		a->used[f->idx] = a->age;
		r = &a->pic.ref[f->idx];
		r->ref = f->ref;
		r->surf = f->surf;
		r->poc[0] = f->poc[0];
		r->poc[1] = f->poc[1];
	}
}

/* add to list l the references of a kind, by key, up or down */
static int
addrefs(Avc *a, Avcframe **l, int n, int kind, int side, int poc)
{
	Avcframe *f, *t;
	int i, n0, k, kt;

	n0 = n;
	for(f = a->dpb; f < a->dpb+a->ndpb; f++){
		if(f->ref != kind)
			continue;
		if(side != 0 && (f->missing || (f->order > poc) != (side > 0)))
			continue;
		k = kind == Avclong ? f->longidx : side == 0 ? -f->picnum
			: side < 0 ? -f->order : f->order;
		for(i = n; i > n0; i--){
			t = l[i-1];
			kt = kind == Avclong ? t->longidx : side == 0 ? -t->picnum
				: side < 0 ? -t->order : t->order;
			if(kt <= k)
				break;
			l[i] = t;
		}
		l[i] = f;
		n++;
	}
	return n;
}

/* the reference lists (8.2.4) */
static int
reflists(Avc *a, Avcslice *s, Hdr *h, int poc)
{
	Avcframe *l[2][Avcmaxref+1], *r[33], *f, *t;
	int k, i, j, n[2], pred, max, op, v, num;

	if(s->type == AvcI)
		return 0;
	n[0] = n[1] = 0;
	if(s->type == AvcP){
		n[0] = addrefs(a, l[0], 0, Avcshort, 0, 0);
		n[0] = addrefs(a, l[0], n[0], Avclong, 0, 0);
	}else{
		for(k = 0; k < 2; k++){
			n[k] = addrefs(a, l[k], 0, Avcshort, k == 0 ? -1 : 1, poc);
			n[k] = addrefs(a, l[k], n[k], Avcshort, k == 0 ? 1 : -1, poc);
			n[k] = addrefs(a, l[k], n[k], Avclong, 0, 0);
		}
		if(n[1] > 1 && memcmp(l[0], l[1], n[1]*sizeof l[1][0]) == 0){
			t = l[1][0];
			l[1][0] = l[1][1];
			l[1][1] = t;
		}
	}
	max = 1<<a->cur->lframenum;
	for(k = 0; k <= (s->type == AvcB); k++){
		num = s->nref[k];
		memset(r, 0, sizeof r);
		for(i = 0; i < n[k] && i < num; i++)
			r[i] = l[k][i];
		pred = h->framenum;
		for(j = 0; j < h->nmod[k] && j < num; j++){
			op = h->mod[k][j][0];
			v = h->mod[k][j][1];
			if(op < 2){
				if(op == 0)
					pred -= v+1;
				else
					pred += v+1;
				if(pred < 0)
					pred += max;
				else if(pred >= max)
					pred -= max;
				v = pred > h->framenum ? pred-max : pred;
			}
			t = nil;
			for(f = a->dpb; f < a->dpb+a->ndpb; f++)
				if(op < 2 ? f->ref == Avcshort && f->picnum == v
				: f->ref == Avclong && f->longidx == v)
					t = f;
			if(t == nil)
				return fail(a, "no such reference");
			for(i = num; i > j; i--)
				r[i] = r[i-1];
			r[j] = t;
			for(v = i = j+1; i <= num; i++)
				if(r[i] != t)
					r[v++] = r[i];
		}
		for(i = 0; i < num && r[i] == nil; i++)
			;
		if(i == num)
			return fail(a, "no reference");
		t = r[i];	/* stands in for any that is not there */
		for(i = 0; i < num; i++)
			s->ref[k][i] = (r[i] != nil ? r[i] : t)->idx;
	}
	return 0;
}

static void
weights(Bits *b, Avcslice *s, int grey)
{
	int k, i, j;
	short *w;

	s->lumadenom = uemax(b, 7);
	if(!grey)
		s->chromadenom = uemax(b, 7);
	for(k = 0; k <= (s->type == AvcB); k++)
		for(i = 0; i < s->nref[k]; i++){
			w = s->weight[k][i];
			w[0] = 1<<s->lumadenom;
			w[2] = w[4] = 1<<s->chromadenom;
			if(get(b, 1)){
				w[0] = semax(b, -128, 127);
				w[1] = semax(b, -128, 127);
			}
			if(!grey && get(b, 1))
				for(j = 2; j < 6; j++)
					w[j] = semax(b, -128, 127);
		}
}

/* the marking of references, for after the frame (8.2.5) */
static void
marking(Bits *b, Hdr *h)
{
	int op, *m;

	h->nmmco = -1;
	if(h->idr){
		get(b, 1);	/* no_output_of_prior_pics_flag: all are shown */
		h->longidr = get(b, 1);
		return;
	}
	if(!get(b, 1))
		return;
	for(h->nmmco = 0;; h->nmmco++){
		op = uemax(b, 6);
		if(op == 0 || b->bad)
			break;
		if(h->nmmco == nelem(h->mmco)){
			b->bad = 1;
			break;
		}
		m = h->mmco[h->nmmco];
		m[0] = op;
		m[1] = m[2] = 0;
		if(op == 1 || op == 3)
			m[1] = uemax(b, 1<<17);
		if(op == 2 || op == 3 || op == 4 || op == 6)
			m[2] = uemax(b, 32);
	}
}

/* free the long-term index i, but for frame f */
static void
unlong(Avc *a, int i, Avcframe *f)
{
	Avcframe *q;

	for(q = a->dpb; q < a->dpb+a->ndpb; q++)
		if(q != f && q->ref == Avclong && q->longidx == i)
			q->ref = 0;
}

static Avcframe*
byshort(Avc *a, int picnum)
{
	Avcframe *f;

	for(f = a->dpb; f < a->dpb+a->ndpb; f++)
		if(f->ref == Avcshort && f->picnum == picnum)
			return f;
	return nil;
}

/* the frame is decoded: mark the references, keep it, show what is due */
static void
finish(Avc *a, Hdr *h)
{
	Avcframe f, *q;
	int i, *m, t;

	memset(&f, 0, sizeof f);
	f.surf = a->pic.surf;
	f.idx = -1;
	f.show = 1;
	f.poc[0] = a->pic.poc[0];
	f.poc[1] = a->pic.poc[1];
	f.framenum = f.picnum = h->framenum;
	if(h->refidc){
		f.ref = Avcshort;
		if(h->idr){
			if(h->longidr)
				f.ref = Avclong;
		}else if(h->nmmco < 0)
			slide(a);
		else for(i = 0; i < h->nmmco; i++){
			m = h->mmco[i];
			switch(m[0]){
			case 1:
				if((q = byshort(a, h->framenum - (m[1]+1))) != nil)
					q->ref = 0;
				break;
			case 2:
				unlong(a, m[2], nil);
				break;
			case 3:
				q = byshort(a, h->framenum - (m[1]+1));
				unlong(a, m[2], q);
				if(q != nil){
					q->ref = Avclong;
					q->longidx = m[2];
				}
				break;
			case 4:
				for(q = a->dpb; q < a->dpb+a->ndpb; q++)
					if(q->ref == Avclong && q->longidx >= m[2])
						q->ref = 0;
				break;
			case 5:
				avcflush(a);
				t = f.poc[0] < f.poc[1] ? f.poc[0] : f.poc[1];
				f.poc[0] -= t;
				f.poc[1] -= t;
				f.framenum = f.picnum = 0;
				a->prevmsb = 0;
				a->prevlsb = f.poc[0];
				a->prevnum = a->prevoff = 0;
				break;
			case 6:
				unlong(a, m[2], nil);
				f.ref = Avclong;
				f.longidx = m[2];
				break;
			}
		}
		a->prevref = f.framenum;
	}
	f.order = f.poc[0] < f.poc[1] ? f.poc[0] : f.poc[1];
	store(a, &f);
}

/* the frame's first slice: the stream's state, and the frame's own */
static int
begin(Avc *a, Avcpps *pp, Hdr *h)
{
	Avcsps *s;
	Avcpic *p;

	s = &a->sps[pp->sps];
	if(!s->ok)
		return fail(a, "no sequence header");
	if(h->idr)
		avcflush(a);
	else if(a->cur != s)
		return fail(a, "no key frame yet");
	if(h->idr){
		a->cur = s;
		a->dpbsize = dpbframes(s);
		a->reorder = s->reorder >= 0 ? s->reorder : s->poctype == 2 ? 0 : a->dpbsize;
		a->prevref = 0;
	}else if(h->framenum != a->prevref
	&& h->framenum != (a->prevref+1) % (1<<s->lframenum))
		gap(a, h->framenum);	/* allowed or not: lost frames look the same */
	picnums(a, h->framenum);

	p = &a->pic;
	memset(p, 0, sizeof *p);
	p->mbw = s->mbw;
	p->mbh = s->mbh;
	p->grey = s->chroma == 0;
	p->direct8 = s->direct8;
	p->isref = h->refidc != 0;
	p->cabac = pp->cabac;
	p->transform8 = pp->transform8;
	p->constrintra = pp->constrintra;
	p->wpred = pp->wpred;
	p->wbipred = pp->wbipred;
	p->chromaqp[0] = pp->chromaqp[0];
	p->chromaqp[1] = pp->chromaqp[1];
	matrices(p, s, pp);
	order(a, h, p->poc);
	indices(a);
	p->surf = newsurf(a);
	if(p->surf < 0)
		return fail(a, "no surface free");
	return 0;
}

/* a slice, its NAL unit at p; h is the frame's, from its first slice */
static int
readslice(Avc *a, Bits *b, Hdr *h, int nal)
{
	Avcslice *s;
	Avcsps *sp;
	Avcpps *pp;
	int i, k, op, first, id;

	if(a->pic.nslice >= Avcmaxslice)
		return fail(a, "too many slices");
	s = &a->slice[a->pic.nslice];
	first = a->pic.nslice == 0;
	memset(s, 0, sizeof *s);
	memset(s->ref, 0xff, sizeof s->ref);
	memset(h, 0, sizeof *h);
	h->idr = (nal & 31) == 5;
	h->refidc = nal>>5 & 3;
	s->firstmb = ue(b);
	s->type = uemax(b, 9) % 5;
	if(s->type > AvcI)
		return fail(a, "switching slices");
	id = uemax(b, nelem(a->pps)-1);
	pp = &a->pps[id];
	if(b->bad || !pp->ok)
		return fail(a, "no picture header");
	sp = &a->sps[pp->sps];
	if(!sp->ok || !first && sp != a->cur)
		return fail(a, "no sequence header");
	if(s->firstmb >= sp->mbw*sp->mbh)
		return fail(a, "bad slice header");
	h->framenum = get(b, sp->lframenum);
	if(h->idr)
		ue(b);
	if(sp->poctype == 0){
		h->poclsb = get(b, sp->lpoclsb);
		if(pp->bottompoc)
			h->deltabottom = se(b);
	}else if(sp->poctype == 1 && !sp->deltazero){
		h->delta[0] = se(b);
		if(pp->bottompoc)
			h->delta[1] = se(b);
	}
	if(pp->redundant && ue(b) != 0)
		return 0;	/* a spare copy */
	if(s->type == AvcB)
		s->spatial = get(b, 1);
	if(s->type != AvcI){
		s->nref[0] = pp->nref[0];
		if(s->type == AvcB)
			s->nref[1] = pp->nref[1];
		if(get(b, 1)){
			s->nref[0] = uemax(b, 31) + 1;
			if(s->type == AvcB)
				s->nref[1] = uemax(b, 31) + 1;
		}
		for(k = 0; k <= (s->type == AvcB); k++){
			if(!get(b, 1))
				continue;
			for(i = 0;; i++){
				op = uemax(b, 3);
				if(op == 3 || b->bad)
					break;
				if(i == nelem(h->mod[k]))
					return fail(a, "bad slice header");
				h->mod[k][i][0] = op;
				h->mod[k][i][1] = uemax(b, 1<<17);
			}
			h->nmod[k] = i;
		}
		if(s->type == AvcP ? pp->wpred : pp->wbipred == 1)
			weights(b, s, sp->chroma == 0);
	}
	if(h->refidc)
		marking(b, h);
	if(pp->cabac && s->type != AvcI)
		s->cabacidc = uemax(b, 2);
	s->qp = pp->qp + se(b);
	if(pp->deblock){
		s->nodeblock = uemax(b, 2);
		if(s->nodeblock != 1){
			s->alpha = semax(b, -6, 6);
			s->beta = semax(b, -6, 6);
		}
	}
	if(b->bad || s->qp < 0 || s->qp > 51)
		return fail(a, "bad slice header");
	s->bit = b->i;
	if(first && begin(a, pp, h) < 0)
		return -1;
	if(reflists(a, s, h, a->pic.poc[0] < a->pic.poc[1] ? a->pic.poc[0] : a->pic.poc[1]) < 0)
		return -1;
	a->pic.nslice++;
	return 0;
}

/* the next start code (00 00 01) in p, or e */
static uchar*
startcode(uchar *p, uchar *e)
{
	for(; p+3 <= e; p++)
		if(p[0] == 0 && p[1] == 0 && p[2] == 1)
			return p;
	return e;
}

/*
 * The length of the first coded frame in a byte stream, with the
 * headers before it: up to the next frame's first slice, or a header
 * after a slice. n if no end is there.
 */
ulong
avcunit(uchar *p, ulong n)
{
	uchar *q, *e;
	int slice;

	e = p+n;
	slice = 0;
	for(q = startcode(p, e); q+4 < e; q = startcode(q+3, e))
		switch(q[3] & 31){
		case 1:
		case 5:
			if(slice && q[4] & 0x80)	/* first_mb_in_slice is 0 */
				return q-p;
			slice = 1;
			break;
		case 6:
		case 7:
		case 8:
		case 9:
			if(slice)
				return q-p;
		}
	return n;
}

/* read the sequence header in p, if there is one; or nil */
Avcsps*
avcsps(Avc *a, uchar *p, ulong n)
{
	uchar buf[Hdrmax], *e;
	Bits b;
	int id;

	e = p+n;
	for(p = startcode(p, e); p+4 < e; p = startcode(p+3, e)){
		if((p[3] & 31) != 7)
			continue;
		b.p = buf;
		b.n = 8*unescape(buf, sizeof buf, p+3, e-(p+3));
		b.i = 8;
		b.bad = 0;
		id = readsps(a, &b);
		return id < 0 ? nil : &a->sps[id];
	}
	return nil;
}

/*
 * Read one coded frame, from a byte stream (avcunit). 1: a->pic and
 * a->slice describe it; 0: only headers were there; -1: a->err says
 * why it cannot be decoded. Either way a->show is what to show, after
 * the frame is decoded.
 */
int
avcdecode(Avc *a, uchar *p, ulong n)
{
	uchar buf[Hdrmax], *q, *e, *next;
	Bits b;
	Hdr h, h0;
	int k, r;

	a->nshow = 0;
	a->pic.nslice = 0;
	a->err = nil;
	e = p+n;
	for(q = startcode(p, e); q < e; q = next){
		q += 3;
		next = startcode(q, e);
		n = next-q;
		while(n > 0 && q[n-1] == 0)	/* trailing zeros, or the next start code's */
			n--;
		if(n < 2)
			continue;
		k = unescape(buf, sizeof buf, q, n);
		b.p = buf;
		b.n = k*8;
		b.i = 8;
		b.bad = 0;
		r = 0;
		switch(q[0] & 31){
		case 1:
		case 5:
			k = a->pic.nslice;
			r = readslice(a, &b, &h, q[0]);
			if(r == 0 && a->pic.nslice > k){
				a->slice[k].off = q-p;
				a->slice[k].n = n;
				if(k == 0)
					h0 = h;
			}
			break;
		case 2:
			r = fail(a, "data partitions");
			break;
		case 7:
			r = readsps(a, &b);
			break;
		case 8:
			r = readpps(a, &b);
			break;
		}
		if(r < 0)
			return -1;
	}
	if(a->pic.nslice == 0)
		return 0;
	finish(a, &h0);
	return 1;
}

static uchar*
put2(uchar *p, int v)
{
	p[0] = v;
	p[1] = v>>8;
	return p+2;
}

static uchar*
put4(uchar *p, ulong v)
{
	return put2(put2(p, v), v>>16);
}

/* the frame's parameters as the video file takes them (avc.h), at most Avcparamsz bytes */
int
avcpack(Avc *a, uchar *p)
{
	uchar *p0;
	Avcpic *f;
	Avcslice *s;
	int i, j, k, w;

	p0 = p;
	f = &a->pic;
	*p++ = f->surf;
	*p++ = (f->isref ? Avcfisref : 0) | (f->grey ? Avcfgrey : 0)
		| (f->cabac ? Avcfcabac : 0) | (f->transform8 ? Avcftransform8 : 0)
		| (f->direct8 ? Avcfdirect8 : 0) | (f->constrintra ? Avcfconstrintra : 0)
		| (f->wpred ? Avcfwpred : 0);
	*p++ = f->wbipred;
	*p++ = f->chromaqp[0];
	*p++ = f->chromaqp[1];
	p = put4(p, f->poc[0]);
	p = put4(p, f->poc[1]);
	for(i = 0; i < Avcmaxref; i++){
		*p++ = f->ref[i].ref;
		*p++ = f->ref[i].surf;
		p = put4(p, f->ref[i].poc[0]);
		p = put4(p, f->ref[i].poc[1]);
	}
	memmove(p, f->scale4, sizeof f->scale4);
	p += sizeof f->scale4;
	memmove(p, f->scale8, sizeof f->scale8);
	p += sizeof f->scale8;
	p = put2(p, f->nslice);
	for(s = a->slice; s < a->slice+f->nslice; s++){
		w = s->type == AvcP && f->wpred || s->type == AvcB && f->wbipred == 1;
		p = put4(p, s->off);
		p = put4(p, s->n);
		p = put2(p, s->bit);
		p = put2(p, s->firstmb);
		*p++ = s->type;
		*p++ = s->qp;
		*p++ = s->cabacidc;
		*p++ = (s->spatial ? Avcfspatial : 0) | (w ? Avcweights : 0);
		*p++ = s->nodeblock;
		*p++ = s->alpha;
		*p++ = s->beta;
		*p++ = s->lumadenom;
		*p++ = s->chromadenom;
		*p++ = s->nref[0];
		*p++ = s->nref[1];
		for(k = 0; k < 2; k++)
			for(i = 0; i < s->nref[k]; i++)
				*p++ = s->ref[k][i];
		if(w)
			for(k = 0; k < 2; k++)
				for(i = 0; i < s->nref[k]; i++)
					for(j = 0; j < 6; j++)
						*p++ = s->weight[k][i][j];
	}
	return p - p0;
}
