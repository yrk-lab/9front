/*
 * A decoder for the JPEG frames of a camera: baseline, 8 bits, one
 * scan, into planes, with the chroma as it was coded.  Cameras leave
 * out the Huffman tables where they are the usual ones.
 */
#include <u.h>
#include <libc.h>
#include "planes.h"

enum {
	Look	= 9,	/* bits decoded at once */
	Lookmask = (1<<Look)-1,

	/* 2048*sqrt(2)*cos(k*pi/16) */
	W1	= 2841,
	W2	= 2676,
	W3	= 2408,
	W5	= 1609,
	W6	= 1108,
	W7	= 565,
	R2	= 181,	/* 256/sqrt(2) */
};

typedef struct Huff Huff;
typedef struct Comp Comp;
typedef struct Jpeg Jpeg;

struct Huff {
	uchar	len[1<<Look];	/* of the code these bits start with, or 0 */
	uchar	look[1<<Look];	/* its value */
	int	max[17];	/* last code of a length, or -1 */
	int	off[17];	/* from a code to the index of its value */
	uchar	val[256];
};

struct Comp {
	int	id;
	int	h, v;
	int	tq;
	Huff	*dc, *ac;
	int	pred;
	uchar	*p;
	int	stride;
};

struct Jpeg {
	int	ready;		/* the usual tables are in */
	Huff	dc[4], ac[4];
	int	q[4][64];
	int	ri;		/* MCUs between restarts, or 0 */
	Comp	comp[3];
	int	ncomp;
	int	w, h;

	uchar	*p, *e;
	u32int	acc;		/* the next cnt bits, from the top */
	int	cnt;
	int	over;		/* bits in acc that were not in the frame */
	int	b[64];
};

static uchar zig[64] = {
	0, 1, 8, 16, 9, 2, 3, 10,
	17, 24, 32, 25, 18, 11, 4, 5,
	12, 19, 26, 33, 40, 48, 41, 34,
	27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36,
	29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63,
};

/* the usual tables, as DHT carries them: 16 counts, then the values */
static uchar dclum[] = {
	0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
};
static uchar dcchrom[] = {
	0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
};
static uchar aclum[] = {
	0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d,
	0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
	0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
	0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1,
	0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
	0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25,
	0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37,
	0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
	0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
	0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a,
	0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83,
	0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93,
	0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
	0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3,
	0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
	0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3,
	0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
	0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1,
	0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};
static uchar acchrom[] = {
	0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77,
	0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31,
	0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
	0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1,
	0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
	0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18,
	0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36,
	0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47,
	0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
	0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
	0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
	0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a,
	0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
	0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa,
	0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
	0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
	0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
	0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
	0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

static Jpeg jpeg;

/* makes h from a table of DHT in at most n bytes; returns its size, or -1 */
static int
mkhuff(Huff *h, uchar *p, int n)
{
	int i, j, k, l, code, nval;

	if(n < 16)
		goto Bad;
	nval = 0;
	for(l = 1; l <= 16; l++)
		nval += p[l-1];
	if(nval > 256 || n < 16+nval)
		goto Bad;
	memset(h, 0, sizeof *h);
	memmove(h->val, p+16, nval);
	code = 0;
	k = 0;
	for(l = 1; l <= 16; l++){
		h->off[l] = k - code;
		for(i = 0; i < p[l-1]; i++){
			if(code >= 1<<l)
				goto Bad;
			if(l <= Look)
				for(j = 0; j < 1<<(Look-l); j++){
					h->len[code<<(Look-l) | j] = l;
					h->look[code<<(Look-l) | j] = h->val[k];
				}
			code++;
			k++;
		}
		h->max[l] = p[l-1] != 0 ? code-1 : -1;
		code <<= 1;
	}
	return 16+nval;
Bad:
	werrstr("bad Huffman table");
	return -1;
}

/* have more than 24 bits in acc; past a marker or the end they are 0 */
static void
fill(Jpeg *j)
{
	int c;

	while(j->cnt <= 24){
		c = 0;
		if(j->p < j->e && (j->p[0] != 0xFF || j->p+1 < j->e && j->p[1] == 0)){
			c = *j->p++;
			if(c == 0xFF)
				j->p++;
		}else
			j->over += 8;
		j->acc |= c << 24-j->cnt;
		j->cnt += 8;
	}
}

static int
decode(Jpeg *j, Huff *h)
{
	int c, l;

	if(j->cnt < 16)
		fill(j);
	c = j->acc >> 32-Look;
	l = h->len[c];
	if(l != 0){
		j->acc <<= l;
		j->cnt -= l;
		return h->look[c];
	}
	for(l = Look+1; l <= 16; l++){
		c = j->acc >> 32-l;
		if(c <= h->max[l]){
			j->acc <<= l;
			j->cnt -= l;
			return h->val[c + h->off[l] & 0xFF];
		}
	}
	/* no such code: take bits, so that this ends */
	j->acc <<= 16;
	j->cnt -= 16;
	return 0;
}

/* the next n bits, 1 to 15, as a difference or coefficient */
static int
receive(Jpeg *j, int n)
{
	int v;

	if(j->cnt < n)
		fill(j);
	v = j->acc >> 32-n;
	j->acc <<= n;
	j->cnt -= n;
	if(v < 1<<n-1)
		v += 1 - (1<<n);
	return v;
}

/* a block's coefficients into j->b; returns the index of the last */
static int
block(Jpeg *j, Comp *c)
{
	int *b, *q, k, rs, s, last;

	b = j->b;
	q = j->q[c->tq];
	memset(b, 0, sizeof j->b);
	s = decode(j, c->dc) & 0xF;
	if(s != 0)
		c->pred += receive(j, s);
	b[0] = (s16int)(c->pred*q[0]);
	last = 0;
	for(k = 1; k < 64; k++){
		rs = decode(j, c->ac);
		s = rs & 0xF;
		k += rs>>4;
		if(s == 0){
			if(rs != 0xF0)
				break;
			continue;
		}
		s = receive(j, s);
		if(k > 63)
			break;
		b[zig[k]] = (s16int)(s*q[k]);
		last = k;
	}
	return last;
}

static void
idct(int *b, uchar *d, int stride)
{
	int x0, x1, x2, x3, x4, x5, x6, x7, x8, i;
	int *p;

	for(p = b; p < b+64; p += 8){
		if((p[1]|p[2]|p[3]|p[4]|p[5]|p[6]|p[7]) == 0){
			x0 = p[0]<<3;
			for(i = 0; i < 8; i++)
				p[i] = x0;
			continue;
		}
		x0 = (p[0]<<11) + 128;
		x1 = p[4]<<11;
		x2 = p[6];
		x3 = p[2];
		x4 = p[1];
		x5 = p[7];
		x6 = p[5];
		x7 = p[3];

		x8 = W7*(x4+x5);
		x4 = x8 + (W1-W7)*x4;
		x5 = x8 - (W1+W7)*x5;
		x8 = W3*(x6+x7);
		x6 = x8 - (W3-W5)*x6;
		x7 = x8 - (W3+W5)*x7;

		x8 = x0 + x1;
		x0 -= x1;
		x1 = W6*(x3+x2);
		x2 = x1 - (W2+W6)*x2;
		x3 = x1 + (W2-W6)*x3;
		x1 = x4 + x6;
		x4 -= x6;
		x6 = x5 + x7;
		x5 -= x7;

		x7 = x8 + x3;
		x8 -= x3;
		x3 = x0 + x2;
		x0 -= x2;
		x2 = (R2*(x4+x5)+128)>>8;
		x4 = (R2*(x4-x5)+128)>>8;

		p[0] = (x7+x1)>>8;
		p[1] = (x3+x2)>>8;
		p[2] = (x0+x4)>>8;
		p[3] = (x8+x6)>>8;
		p[4] = (x8-x6)>>8;
		p[5] = (x0-x4)>>8;
		p[6] = (x3-x2)>>8;
		p[7] = (x7-x1)>>8;
	}
	for(p = b; p < b+8; p++, d++){
		/* the sum has 128 added, to make the samples unsigned */
		x0 = (p[8*0]<<8) + 8192 + (128<<14);
		x1 = p[8*4]<<8;
		x2 = p[8*6];
		x3 = p[8*2];
		x4 = p[8*1];
		x5 = p[8*7];
		x6 = p[8*5];
		x7 = p[8*3];

		x8 = W7*(x4+x5) + 4;
		x4 = (x8+(W1-W7)*x4)>>3;
		x5 = (x8-(W1+W7)*x5)>>3;
		x8 = W3*(x6+x7) + 4;
		x6 = (x8-(W3-W5)*x6)>>3;
		x7 = (x8-(W3+W5)*x7)>>3;

		x8 = x0 + x1;
		x0 -= x1;
		x1 = W6*(x3+x2) + 4;
		x2 = (x1-(W2+W6)*x2)>>3;
		x3 = (x1+(W2-W6)*x3)>>3;
		x1 = x4 + x6;
		x4 -= x6;
		x6 = x5 + x7;
		x5 -= x7;

		x7 = x8 + x3;
		x8 -= x3;
		x3 = x0 + x2;
		x0 -= x2;
		x2 = (R2*(x4+x5)+128)>>8;
		x4 = (R2*(x4-x5)+128)>>8;

		d[0] = clamp((x7+x1)>>14);
		d[stride] = clamp((x3+x2)>>14);
		d[2*stride] = clamp((x0+x4)>>14);
		d[3*stride] = clamp((x8+x6)>>14);
		d[4*stride] = clamp((x8-x6)>>14);
		d[5*stride] = clamp((x0-x4)>>14);
		d[6*stride] = clamp((x3-x2)>>14);
		d[7*stride] = clamp((x7-x1)>>14);
	}
}

static void
flat(int dc, uchar *d, int stride)
{
	int y;

	dc = clamp((dc+4>>3) + 128);
	for(y = 0; y < 8; y++, d += stride)
		memset(d, dc, 8);
}

/* bits were used that the frame does not have */
static int
cutshort(Jpeg *j)
{
	if(j->over <= j->cnt)
		return 0;
	werrstr("JPEG data cut short");
	return 1;
}

static int
restart(Jpeg *j)
{
	int i;

	if(cutshort(j))
		return -1;
	/* fill stops at a marker, so this is at it, or a few zero bytes before */
	while(j->p+1 < j->e && (j->p[0] != 0xFF || j->p[1] == 0 || j->p[1] == 0xFF))
		j->p++;
	if(j->p+1 >= j->e || (j->p[1] & ~7) != 0xD0){
		werrstr("no JPEG restart marker");
		return -1;
	}
	j->p += 2;
	j->acc = 0;
	j->cnt = 0;
	j->over = 0;
	for(i = 0; i < j->ncomp; i++)
		j->comp[i].pred = 0;
	return 0;
}

static int
scan(Jpeg *j)
{
	Comp *c;
	uchar *d;
	int x, y, nx, ny, bx, by, left;

	nx = (j->w + 8*j->comp[0].h - 1) / (8*j->comp[0].h);
	ny = (j->h + 8*j->comp[0].v - 1) / (8*j->comp[0].v);
	j->acc = 0;
	j->cnt = 0;
	j->over = 0;
	for(c = j->comp; c < j->comp+j->ncomp; c++)
		c->pred = 0;
	left = j->ri;
	for(y = 0; y < ny; y++)
		for(x = 0; x < nx; x++){
			if(j->ri != 0 && left-- == 0){
				if(restart(j) < 0)
					return -1;
				left = j->ri-1;
			}
			for(c = j->comp; c < j->comp+j->ncomp; c++)
				for(by = 0; by < c->v; by++)
					for(bx = 0; bx < c->h; bx++){
						d = c->p + 8*((y*c->v+by)*c->stride + x*c->h+bx);
						if(block(j, c) == 0)
							flat(j->b[0], d, c->stride);
						else
							idct(j->b, d, c->stride);
					}
		}
	return cutshort(j) ? -1 : 0;
}

static int
sof(Jpeg *j, uchar *p, int n, Planes *o)
{
	Comp *c;
	int i, w, h;

	if(n < 6 || p[0] != 8 || p[5] != 1 && p[5] != 3 || n < 6+3*p[5]){
		werrstr("JPEG frame of an unknown kind");
		return -1;
	}
	/* some cameras count the lines that fill the last blocks */
	h = p[1]<<8 | p[2];
	w = p[3]<<8 | p[4];
	if(w < o->w || w > (o->w+15 & ~15) || h < o->h || h > (o->h+15 & ~15)){
		werrstr("JPEG of %dx%d, not %dx%d", w, h, o->w, o->h);
		return -1;
	}
	j->w = w;
	j->h = h;
	j->ncomp = p[5];
	p += 6;
	for(i = 0; i < j->ncomp; i++, p += 3){
		c = &j->comp[i];
		c->id = p[0];
		c->h = p[1]>>4;
		c->v = p[1]&0xF;
		c->tq = p[2]&3;
		if(j->ncomp == 1)
			c->h = c->v = 1;
	}
	c = j->comp;
	if(c[0].h < 1 || c[0].h > 2 || c[0].v < 1 || c[0].v > 2
	|| j->ncomp == 3 && (c[1].h != 1 || c[1].v != 1 || c[2].h != 1 || c[2].v != 1)){
		werrstr("JPEG chroma of an unknown kind");
		return -1;
	}
	o->cw = (o->w+c[0].h-1)/c[0].h;
	o->ch = (o->h+c[0].v-1)/c[0].v;
	o->full = 1;
	c[0].p = o->y;
	c[0].stride = o->stride;
	c[1].p = o->u;
	c[2].p = o->v;
	c[1].stride = c[2].stride = o->stride;
	if(j->ncomp == 1){
		o->cw = (o->w+1)/2;
		o->ch = (o->h+1)/2;
		memset(o->u, 128, o->stride*o->ch);
		memset(o->v, 128, o->stride*o->ch);
	}
	return 0;
}

static int
sos(Jpeg *j, uchar *p, int n)
{
	Comp *c;
	int i;

	if(j->ncomp == 0 || n < 1 || p[0] != j->ncomp || n < 4+2*p[0]){
		werrstr("JPEG scan of an unknown kind");
		return -1;
	}
	p++;
	for(i = 0; i < j->ncomp; i++, p += 2){
		c = &j->comp[i];
		if(p[0] != c->id){
			werrstr("JPEG scan of an unknown kind");
			return -1;
		}
		c->dc = &j->dc[p[1]>>4 & 3];
		c->ac = &j->ac[p[1] & 3];
	}
	return 0;
}

static int
dqt(Jpeg *j, uchar *p, int n)
{
	int i, *q;

	while(n > 0){
		q = j->q[p[0]&3];
		if(p[0]>>4 != 0 || n < 65){
			werrstr("bad JPEG quantization table");
			return -1;
		}
		for(i = 0; i < 64; i++)
			q[i] = p[1+i];
		p += 65;
		n -= 65;
	}
	return 0;
}

static int
dht(Jpeg *j, uchar *p, int n)
{
	int m;

	while(n > 0){
		m = mkhuff(p[0]>>4 ? &j->ac[p[0]&3] : &j->dc[p[0]&3], p+1, n-1);
		if(m < 0)
			return -1;
		p += 1+m;
		n -= 1+m;
	}
	return 0;
}

/* decodes the n bytes at p into o, whose w and h it must have */
int
jpegplanes(uchar *p, int n, Planes *o)
{
	Jpeg *j;
	uchar *e;
	int m, r;

	j = &jpeg;
	if(!j->ready){
		mkhuff(&j->dc[0], dclum, sizeof dclum);
		mkhuff(&j->dc[1], dcchrom, sizeof dcchrom);
		mkhuff(&j->ac[0], aclum, sizeof aclum);
		mkhuff(&j->ac[1], acchrom, sizeof acchrom);
		j->ready = 1;
	}
	j->ri = 0;
	j->ncomp = 0;
	e = p+n;
	if(n < 2 || p[0] != 0xFF || p[1] != 0xD8){
		werrstr("not a JPEG");
		return -1;
	}
	p += 2;
	for(;;){
		while(e-p >= 2 && p[0] == 0xFF && p[1] == 0xFF)
			p++;
		if(e-p < 4 || p[0] != 0xFF)
			break;
		m = p[1];
		n = p[2]<<8 | p[3];
		if(n < 2 || n > e-p-2)
			break;
		n -= 2;
		p += 4;
		r = 0;
		switch(m){
		case 0xC0:
		case 0xC1:
			r = sof(j, p, n, o);
			break;
		case 0xC4:
			r = dht(j, p, n);
			break;
		case 0xDB:
			r = dqt(j, p, n);
			break;
		case 0xDD:
			if(n >= 2)
				j->ri = p[0]<<8 | p[1];
			break;
		case 0xDA:
			if(sos(j, p, n) < 0)
				return -1;
			j->p = p+n;
			j->e = e;
			return scan(j);
		case 0xC2:
			werrstr("progressive JPEG");
			return -1;
		}
		if(r < 0)
			return -1;
		p += n;
	}
	werrstr("bad JPEG");
	return -1;
}
