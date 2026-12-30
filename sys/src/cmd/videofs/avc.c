/*
 * codec.h's decoder: the frame's parameters taken apart,
 * its slices decoded one after the other.
 */
#include <u.h>
#include <libc.h>
#include <thread.h>
#include <avc.h>
#include "codec.h"
#include <h264.h>
#include "dec.h"

enum {
	Pad	= 4096,	/* zeros after a slice: more than a macroblock's bits */
	Edge	= 16,	/* before and after a line */
};

#define	G2(p)	((p)[0] | (p)[1]<<8)
#define	G4(p)	((p)[0] | (p)[1]<<8 | (p)[2]<<16 | (ulong)(p)[3]<<24)

static uchar	norm4[6][3] = {
	{10, 16, 13}, {11, 18, 14}, {13, 20, 16}, {14, 23, 18}, {16, 25, 20}, {18, 29, 23},
};
static uchar	norm8[6][6] = {
	{20, 18, 32, 19, 25, 24}, {22, 19, 35, 21, 28, 26}, {26, 23, 42, 24, 33, 31},
	{28, 25, 45, 26, 35, 33}, {32, 28, 51, 30, 40, 38}, {36, 32, 58, 34, 46, 43},
};
static uchar	chromaqp[52] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
	21, 22, 23, 24, 25, 26, 27, 28, 29, 29, 30, 31, 32, 32, 33, 34, 34, 35, 35,
	36, 36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39,
};

/*
 * The filter runs beside the rest, a row behind it at least: what it
 * changes the rows to come don't need.
 */
static void
filterproc(void *a)
{
	Dec *d;
	int y;

	d = a;
	threadsetname("filter");
	for(;;){
		for(y = 0; y < d->mbh; y++){
			semacquire(&d->ready, 1);
			if(d->quit){
				semrelease(&d->filtered, 1);
				threadexits(nil);
			}
			filterrow(d, y);
		}
		semrelease(&d->filtered, 1);
	}
}

Codec*
codecopen(int mbw, int mbh)
{
	Codec *c;
	Dec *d;
	uchar *p;
	int i, n;

	c = mallocz(sizeof *c, 1);
	d = mallocz(sizeof *d, 1);
	n = mbw*mbh;
	if(c == nil || d == nil)
		goto Err;
	c->mbw = mbw;
	c->mbh = mbh;
	c->dec = d;
	d->mbw = mbw;
	d->mbh = mbh;
	d->w = mbw*16;
	d->cw = mbw*8;
	d->mbs = mallocz(n*sizeof d->mbs[0], 1);
	p = mallocz(d->w + 2*d->cw + 6*Edge, 1);
	if(d->mbs == nil || p == nil)
		goto Err;
	d->line[0] = p+Edge;
	d->line[1] = d->line[0] + d->w + 2*Edge;
	d->line[2] = d->line[1] + d->cw + 2*Edge;
	for(i = 0; i < Avcmaxsurf; i++)
		d->frame[i].id = ~0;
	parseinit();
	if(proccreate(filterproc, d, 8192) < 0)
		goto Err;
	d->proc = 1;
	return c;
Err:
	if(c != nil && d != nil){
		c->dec = d;
		codecclose(c);
	}else{
		free(c);
		free(d);
	}
	return nil;
}

void
codecclose(Codec *c)
{
	Dec *d;
	int i;

	d = c->dec;
	if(d->proc){
		d->quit = 1;
		semrelease(&d->ready, 1);
		semacquire(&d->filtered, 1);
	}
	for(i = 0; i < Avcmaxsurf; i++)
		free(d->frame[i].mot);
	free(d->mbs);
	if(d->line[0] != nil)
		free(d->line[0]-Edge);
	free(d->buf);
	free(d);
	free(c);
}

/* the parameters, of n bytes, for a frame of ndata; -1 if they are bad */
static int
unpack(Dec *d, uchar *p, ulong n, ulong ndata)
{
	uchar *e;
	Avcpic *pic;
	Avcslice *s;
	Avcref *r;
	int i, j, k, v, any, last;

	if(n < Avcpicsz)
		return -1;
	e = p+n;
	pic = &d->pic;
	pic->surf = p[0];
	pic->isref = (p[1] & Avcfisref) != 0;
	pic->grey = (p[1] & Avcfgrey) != 0;
	pic->cabac = (p[1] & Avcfcabac) != 0;
	pic->transform8 = (p[1] & Avcftransform8) != 0;
	pic->direct8 = (p[1] & Avcfdirect8) != 0;
	pic->constrintra = (p[1] & Avcfconstrintra) != 0;
	pic->wpred = (p[1] & Avcfwpred) != 0;
	pic->wbipred = p[2];
	pic->chromaqp[0] = (schar)p[3];
	pic->chromaqp[1] = (schar)p[4];
	pic->poc[0] = G4(p+5);
	pic->poc[1] = G4(p+9);
	p += 13;
	if(pic->surf >= Avcmaxsurf || pic->wbipred > 2)
		return -1;
	for(i = 0; i < 2; i++)
		if(pic->chromaqp[i] < -12 || pic->chromaqp[i] > 12)
			return -1;
	any = 0;
	for(i = 0; i < Avcmaxref; i++, p += 10){
		r = &pic->ref[i];
		r->ref = p[0];
		r->surf = p[1];
		r->poc[0] = G4(p+2);
		r->poc[1] = G4(p+6);
		if(r->ref == 0)
			continue;
		if(r->ref > Avclong || r->surf >= Avcmaxsurf || r->surf == pic->surf
		|| d->frame[r->surf].mot == nil)
			return -1;
		any = 1;
	}
	memmove(pic->scale4, p, sizeof pic->scale4);
	p += sizeof pic->scale4;
	memmove(pic->scale8, p, sizeof pic->scale8);
	p += sizeof pic->scale8;
	pic->nslice = G2(p);
	p += 2;
	if(pic->nslice == 0 || pic->nslice > Avcmaxslice)
		return -1;

	last = -1;
	for(s = d->slice; s < d->slice+pic->nslice; s++){
		if(e-p < Avcslicesz)
			return -1;
		s->off = G4(p);
		s->n = G4(p+4);
		s->bit = G2(p+8);
		s->firstmb = G2(p+10);
		s->type = p[12];
		s->qp = p[13];
		s->cabacidc = p[14];
		s->spatial = p[15] & Avcfspatial;
		v = p[15] & Avcweights;
		s->nodeblock = p[16];
		s->alpha = (schar)p[17];
		s->beta = (schar)p[18];
		s->lumadenom = p[19];
		s->chromadenom = p[20];
		s->nref[0] = p[21];
		s->nref[1] = p[22];
		p += Avcslicesz;
		if(s->off > ndata || s->n > ndata - s->off || s->bit/8 >= s->n
		|| s->firstmb <= last || s->firstmb >= d->mbw*d->mbh
		|| s->type > AvcI || s->qp > 51 || s->cabacidc > 2 || s->nodeblock > 2
		|| s->alpha < -6 || s->alpha > 6 || s->beta < -6 || s->beta > 6
		|| s->lumadenom > 7 || s->chromadenom > 7
		|| s->nref[0] > 32 || s->nref[1] > 32
		|| (s->nref[0] != 0) != (s->type != AvcI)
		|| (s->nref[1] != 0) != (s->type == AvcB)
		|| s->type != AvcI && !any)
			return -1;
		last = s->firstmb;
		n = s->nref[0] + s->nref[1];
		if(e-p < n + (v ? 6*n : 0))
			return -1;
		for(k = 0; k < 2; k++)
			for(i = 0; i < s->nref[k]; i++){
				if(*p >= Avcmaxref || pic->ref[*p].ref == 0)
					return -1;
				s->ref[k][i] = *p++;
			}
		for(k = 0; k < 2; k++)
			for(i = 0; i < s->nref[k]; i++)
				for(j = 0; j < 6; j++){
					s->weight[k][i][j] = 0;
					if(!v)
						continue;
					s->weight[k][i][j] = (schar)*p++;
					if(s->weight[k][i][j] == -128 && (j&1) == 0
					&& (j == 0 ? s->lumadenom : s->chromadenom) == 7)
						s->weight[k][i][j] = 128;
				}
	}
	return p == e ? 0 : -1;
}

/* the coefficients' factors, if the matrices are not the last frame's */
static void
scales(Dec *d)
{
	int i, j, q, x, y;

	if(memcmp(d->scale4, d->pic.scale4, sizeof d->scale4) != 0){
		memmove(d->scale4, d->pic.scale4, sizeof d->scale4);
		for(i = 0; i < 6; i++)
			for(q = 0; q < 52; q++)
				for(j = 0; j < 16; j++){
					x = j&3;
					y = j>>2;
					d->dq4[i][q][j] = d->scale4[i][j]
						* norm4[q%6][x&y&1 ? 1 : (x|y)&1 ? 2 : 0] << q/6;
				}
	}
	if(memcmp(d->scale8, d->pic.scale8, sizeof d->scale8) != 0){
		memmove(d->scale8, d->pic.scale8, sizeof d->scale8);
		for(i = 0; i < 2; i++)
			for(q = 0; q < 52; q++)
				for(j = 0; j < 64; j++){
					x = j&7;
					y = j>>3;
					if(x&y&1)
						x = 1;
					else if((x|y)&1)
						x = (x&3) == 0 || (y&3) == 0 ? 3 : 5;
					else if(x&y&2)
						x = 2;
					else
						x = (x|y)&2 ? 4 : 0;
					d->dq8[i][q][j] = d->scale8[i][j] * norm8[q%6][x] << q/6;
				}
	}
	for(i = 0; i < 2; i++)
		for(q = 0; q < 52; q++){
			x = q + d->pic.chromaqp[i];
			d->qpctab[i][q] = chromaqp[x < 0 ? 0 : x > 51 ? 51 : x];
		}
}

/* DistScaleFactor for a frame at time c between those at a and b; 256 if b is no later */
static int
timescale(int a, int b, int c)
{
	int tb, td, tx;

	td = b-a;
	tb = c-a;
	td = td < -128 ? -128 : td > 127 ? 127 : td;
	tb = tb < -128 ? -128 : tb > 127 ? 127 : tb;
	if(td == 0)
		return 256;
	tx = (16384 + ((td < 0 ? -td : td)>>1)) / td;
	tx = tb*tx + 32 >> 6;
	return tx < -1024 ? -1024 : tx > 1023 ? 1023 : tx;
}

static void
references(Dec *d)
{
	Avcslice *s;
	Avcref *r;
	int i, j, k, t;

	s = d->s;
	for(k = 0; k < 2; k++)
		for(i = 0; i < s->nref[k]; i++){
			r = &d->pic.ref[s->ref[k][i]];
			d->ref[k][i].poc = r->poc[0] < r->poc[1] ? r->poc[0] : r->poc[1];
			d->ref[k][i].islong = r->ref == Avclong;
			d->ref[k][i].surf = r->surf;
		}
	if(s->type != AvcB)
		return;
	for(i = 0; i < s->nref[0]; i++){
		d->tscale[i] = 256;
		if(!d->ref[0][i].islong)
			d->tscale[i] = timescale(d->ref[0][i].poc, d->ref[1][0].poc, d->poc);
		for(j = 0; j < s->nref[1]; j++){
			t = 128;
			if(!d->ref[0][i].islong && !d->ref[1][j].islong)
				t = timescale(d->ref[0][i].poc, d->ref[1][j].poc, d->poc);
			t >>= 2;
			if(t < -64 || t > 128 || d->ref[0][i].poc == d->ref[1][j].poc)
				t = 32;
			d->impl[i][j] = t;
		}
	}
}

/* the slice without its emulation bytes, and zeros after it */
static int
unescape(Dec *d, uchar *p, ulong n)
{
	uchar *q, *e;
	int z;

	if(n+Pad > d->nbuf){
		free(d->buf);
		d->nbuf = 0;
		if((d->buf = malloc(n+n/2+Pad)) == nil)
			return -1;
		d->nbuf = n+n/2+Pad;
	}
	q = d->buf;
	z = 0;
	for(e = p+n; p < e; p++){
		if(z >= 2 && *p == 3){
			z = 0;
			continue;
		}
		z = *p == 0 ? z+1 : 0;
		*q++ = *p;
	}
	d->n = q-d->buf;
	memset(q, 0, Pad);
	return 0;
}

/* what no slice brought: as in the first reference, or grey */
static void
conceal(Dec *d)
{
	int i, k, n, w, x, y;
	uchar *p, *q;
	Frame *f;

	f = nil;
	for(i = 0; i < Avcmaxref && f == nil; i++)
		if(d->pic.ref[i].ref != 0)
			f = &d->frame[d->pic.ref[i].surf];
	for(i = 0; i < d->mbw*d->mbh; i++){
		if(d->mbs[i].slice != 0)
			continue;
		memset(&d->cur->mot[i], 0, sizeof(Mot));
		memset(d->cur->mot[i].ref, -1, sizeof d->cur->mot[i].ref);
		x = i%d->mbw;
		y = i/d->mbw;
		for(k = 0; k < (d->pic.grey ? 1 : 3); k++){
			w = k == 0 ? d->w : d->cw;
			n = k == 0 ? 16 : 8;
			p = d->cur->p[k] + y*n*w + x*n;
			for(q = p; q < p+n*w; q += w)
				if(f != nil)
					memmove(q, f->p[k] + (q - d->cur->p[k]), n);
				else
					memset(q, 128, n);
		}
	}
}

char*
codecdecode(Codec *c, uchar *param, ulong nparam, uchar *data, ulong n, uchar *surf, Codecpic *pic)
{
	Dec *d;
	Frame *f;
	Avcsps *s;
	int i, bad, size;

	d = c->dec;
	if(unpack(d, param, nparam, n) < 0)
		return "bad video frame";
	size = d->mbw*d->mbh;
	f = &d->frame[d->pic.surf];
	if(f->mot == nil && (f->mot = malloc(size*sizeof f->mot[0])) == nil)
		return "no memory";
	f->p[0] = surf;
	f->p[1] = surf + size*256;
	f->p[2] = surf + size*320;
	if(++d->id == ~0)
		d->id = 0;
	f->id = d->id;
	for(i = 0; i < Avcmaxsurf; i++)
		f->refid[i] = d->frame[i].id;
	if((s = avcsps(&d->hdr, data, n)) != nil && s->mbw == d->mbw && s->mbh == d->mbh)
		memmove(d->crop, s->crop, sizeof d->crop);
	d->cur = f;
	d->poc = d->pic.poc[0] < d->pic.poc[1] ? d->pic.poc[0] : d->pic.poc[1];
	scales(d);
	for(i = 0; i < size; i++)
		d->mbs[i].slice = 0;
	if(d->pic.grey)
		memset(f->p[1], 128, size*128);
	memset(d->coef, 0, sizeof d->coef);

	d->nready = 0;
	bad = 0;
	for(i = 0; i < d->pic.nslice; i++){
		d->s = &d->slice[i];
		d->nslice = i+1;
		references(d);
		if(unescape(d, data+d->s->off, d->s->n) < 0 || !parseslice(d)){
			memset(d->coef, 0, sizeof d->coef);
			bad = 1;
		}
	}
	if(d->nready < d->mbh)
		semrelease(&d->ready, d->mbh - d->nready);
	semacquire(&d->filtered, 1);
	for(i = 0; i < size; i++)
		if(d->mbs[i].slice == 0)
			bad = 1;
	if(bad)
		conceal(d);
	pic->bad = bad;
	pic->dx = d->mbw*16 - d->crop[0] - d->crop[1];
	pic->dy = d->mbh*16 - d->crop[2] - d->crop[3];
	return nil;
}
