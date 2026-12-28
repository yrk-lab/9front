/*
 * The commands that have the video engine (MFX) of Sandy Bridge or
 * Skylake decode a frame, as Intel's VA-API driver (gen6_mfd.c,
 * gen8_mfd.c) gives them. Skylake's differ in the first ones, and in
 * their addresses: 64 bits, then how the memory is cached.
 */
#include "u.h"
#include "../port/lib.h"
#include <avc.h>
#include "mfx.h"

enum {
	Miflush	= 0x26<<23 | 1<<7 | 2,	/* MI_FLUSH_DW, video caches invalidated */
	Mibatchend	= 0x0A<<23,

	Pipemode	= 0x70000000,
	Surface	= 0x70010000,
	Pipebuf	= 0x70020000,
	Indobj	= 0x70030000,
	Bspbuf	= 0x70040000,
	Imgstate	= 0x71000000,
	Qmstate	= 0x71010000,
	Directmode	= 0x71020000,
	Slicestate	= 0x71030000,
	Refidx	= 0x71040000,
	Weights	= 0x71050000,
	Bsdobject	= 0x71280000,

	/* Gen9's own */
	Qmone	= 0x70070000,	/* one matrix */
	Picid	= 0x71250000,
	Mcached	= 1<<1,		/* memory object control: igfx9.c's */
};

static u32int*
cmd(u32int *b, u32int op, int n)
{
	memset(b, 0, n*4);
	b[0] = op | n-2;
	return b;
}

/* bytes, four to a dword, the first lowest */
static void
bytes(u32int *b, uchar *p, int n)
{
	for(; n > 0; n -= 4, p += 4)
		*b++ = p[0] | p[1]<<8 | p[2]<<16 | (u32int)p[3]<<24;
}

static u32int*
image(u32int *b, Avcpic *p, Avcslice *s, Mfxaddr *a)
{
	int i, deblock;

	deblock = 0;
	for(i = 0; i < p->nslice; i++)
		if(s[i].nodeblock != 1)
			deblock = 1;

	cmd(b, Miflush, 4)[0] = Miflush;
	b += 4;

	cmd(b, Pipemode, 4);
	b[1] = (deblock ? 1<<9 : 1<<8) | 2;	/* output after the filter or before; AVC */
	b[2] = 1<<6 | 1;
	b += 4;

	cmd(b, Surface, 6);
	b[2] = p->mbh*16-1<<19 | p->mbw*16-1<<6;
	b[3] = 4<<28 | 1<<27 | a->pitch-1<<3 | 3;	/* 4:2:0, U and V interleaved, Y-tiled */
	b[4] = a->uvrow;
	b += 6;

	cmd(b, Pipebuf, 24);
	b[deblock ? 2 : 1] = a->surf[p->surf];
	b[5] = a->intra;
	b[6] = a->deblock;
	for(i = 0; i < Avcmaxref; i++)
		if(p->ref[i].ref)
			b[7+i] = a->surf[p->ref[i].surf];
	b += 24;

	cmd(b, Bspbuf, 4);
	b[1] = a->bsd;
	b[2] = a->mpr;
	b += 4;

	cmd(b, Imgstate, 13);
	b[1] = p->mbw*p->mbh;
	b[2] = p->mbh<<16 | p->mbw;
	b[3] = (p->chromaqp[1] & 0x1f)<<24 | (p->chromaqp[0] & 0x1f)<<16
		| 1<<12 | 1<<10 | 16;		/* matrices given */
	b[4] = !p->grey<<10 | p->cabac<<7 | !p->isref<<6 | p->constrintra<<5
		| p->direct8<<4 | p->transform8<<3 | 1<<2;	/* frames only */
	b += 13;

	i = 2 + 6*4 + (p->transform8 ? 2*16 : 0);
	cmd(b, Qmstate, i);
	b[1] = p->transform8 ? 0xff : 0x3f;
	bytes(b+2, p->scale4[0], 6*16);
	if(p->transform8)
		bytes(b+2+6*4, p->scale8[0], 2*64);
	b += i;

	cmd(b, Indobj, 11);
	b[1] = a->data;
	return b + 11;
}

/* a Gen9 address */
static void
addr(u32int *b, ulong ga)
{
	b[0] = ga;
	b[1] = 0;
	b[2] = Mcached;
}

static u32int*
matrix(u32int *b, int which, uchar *p, int n)
{
	cmd(b, Qmone, 18);
	b[1] = which;
	bytes(b+2, p, n);
	return b + 18;
}

static u32int*
image9(u32int *b, Avcpic *p, Avcslice *s, Mfxaddr *a)
{
	int i, deblock;

	deblock = 0;
	for(i = 0; i < p->nslice; i++)
		if(s[i].nodeblock != 1)
			deblock = 1;

	cmd(b, Miflush, 4)[0] = Miflush;
	b += 4;

	cmd(b, Pipemode, 5);
	b[1] = 1<<17 | (deblock ? 1<<9 : 1<<8) | 2;	/* slices parsed by us; as Gen6 */
	b += 5;

	cmd(b, Surface, 6);
	b[2] = p->mbh*16-1<<18 | p->mbw*16-1<<4;
	b[3] = (p->grey ? 12U : 4)<<28 | 1<<27 | a->pitch-1<<3 | 3;
	b[4] = p->grey ? 0 : a->uvrow;
	b += 6;

	cmd(b, Pipebuf, 61);
	addr(b + (deblock ? 4 : 1), a->surf[p->surf]);
	addr(b+13, a->intra);
	addr(b+16, a->deblock);
	for(i = 0; i < Avcmaxref; i++)
		if(p->ref[i].ref)
			b[19+2*i] = a->surf[p->ref[i].surf];
	b[51] = Mcached;
	b += 61;

	cmd(b, Bspbuf, 10);
	addr(b+1, a->bsd);
	addr(b+4, a->mpr);
	b += 10;

	b = matrix(b, 0, p->scale4[0], 3*16);
	b = matrix(b, 1, p->scale4[3], 3*16);
	if(p->transform8){
		b = matrix(b, 2, p->scale8[0], 64);
		b = matrix(b, 3, p->scale8[1], 64);
	}

	cmd(b, Picid, 10);
	b[1] = 1;	/* references are by index, not number */
	b += 10;

	cmd(b, Imgstate, 17);
	b[1] = p->mbw*p->mbh - 1;
	b[2] = p->mbh-1<<16 | p->mbw-1;
	b[3] = (p->chromaqp[1] & 0x1f)<<24 | (p->chromaqp[0] & 0x1f)<<16
		| p->wpred<<12 | p->wbipred<<10;
	b[4] = !p->grey<<10 | p->cabac<<7 | !p->isref<<6 | p->constrintra<<5
		| p->direct8<<4 | p->transform8<<3 | 1<<2;	/* frames only */
	b += 17;

	cmd(b, Indobj, 26);
	addr(b+1, a->data);
	return b + 26;
}

/* where the motion vectors are, and each frame's place in time */
static u32int*
direct(u32int *b, Avcpic *p, Mfxaddr *a)
{
	int i, n, poc;

	if(a->gen == 9){
		n = 71;
		poc = 37;
		cmd(b, Directmode, n);
		addr(b+34, a->mv[p->surf]);
		b[33] = Mcached;
	}else{
		n = 69;
		poc = 35;
		cmd(b, Directmode, n);
		b[33] = b[34] = a->mv[p->surf];
	}
	for(i = 0; i < Avcmaxref; i++)
		if(p->ref[i].ref){
			b[1+2*i] = a->mv[p->ref[i].surf];
			if(a->gen != 9)
				b[2+2*i] = b[1+2*i];
			b[poc+2*i] = p->ref[i].poc[0];
			b[poc+1+2*i] = p->ref[i].poc[1];
		}
	b[poc+32] = p->poc[0];
	b[poc+33] = p->poc[1];
	return b + n;
}

/* where slices start and end: the macroblock's place, column and row */
static u32int
place(Avcpic *p, int mb)
{
	return mb/p->mbw<<8 | mb%p->mbw;
}

/* a slice of no data, for macroblocks from the end on, or before the first slice */
static u32int*
phantom(u32int *b, Avcpic *p, int mb, int next)
{
	cmd(b, Slicestate, 11);
	b[4] = place(p, mb)<<16 | mb;
	b[5] = next/p->mbw<<16 | next%p->mbw;
	b += 11;
	cmd(b, Bsdobject, 6);
	return b + 6;
}

static u32int*
slice(u32int *b, Avcpic *p, Avcslice *s, int last, Mfxaddr *a)
{
	uchar w[32*6*2];
	int i, j, k, nref, next, wp, dl, dc;

	nref = 0;
	for(i = 0; i < Avcmaxref; i++)
		nref += p->ref[i].ref != 0;
	b = direct(b, p, a);

	wp = s->type == AvcP ? p->wpred : s->type == AvcB ? p->wbipred : 0;
	dl = s->lumadenom;
	dc = s->chromadenom;
	if(wp == 2 && a->gen != 9)
		dl = dc = 5;
	next = last ? p->mbw*p->mbh : s[1].firstmb;
	cmd(b, Slicestate, 11);
	b[1] = s->type;
	b[2] = dc<<8 | dl;
	if(nref > 0)		/* the engine hangs on a frame that is not there */
		b[2] |= s->nref[1]<<24 | s->nref[0]<<16;
	b[3] = s->spatial<<29 | s->nodeblock<<27 | s->cabacidc<<24
		| s->qp<<16 | (s->beta & 0xf)<<8 | s->alpha & 0xf;
	if(a->gen != 9)		/* there it is in the image's state */
		b[3] |= (u32int)wp<<30;
	b[4] = place(p, s->firstmb)<<16 | s->firstmb;
	b[5] = next/p->mbw<<16 | next%p->mbw;
	b[6] = last<<19;
	b += 11;

	for(k = 0; k < 2 && s->nref[k] > 0; k++){
		cmd(b, Refidx, 10);
		b[1] = k;
		for(i = 0; i < 32; i++){
			j = s->ref[k][i];
			w[i] = j == 0xff ? j : (p->ref[j].ref == Avclong)<<6 | 1<<5 | j<<1;
		}
		bytes(b+2, w, 32);
		b += 10;
	}
	if(wp == 1)
		for(k = 0; k < 2 && s->nref[k] > 0; k++){
			cmd(b, Weights, 98);
			b[1] = k;
			for(i = 0; i < 32*6; i++){
				w[2*i] = s->weight[k][i/6][i%6];
				w[2*i+1] = s->weight[k][i/6][i%6]>>8;
			}
			bytes(b+2, w, sizeof w);
			b += 98;
		}

	i = s->bit;
	if(p->cabac)
		i = i+7 & ~7;
	cmd(b, Bsdobject, 6);
	b[1] = s->n;
	b[2] = s->off;
	if(a->gen == 9)
		b[4] = i>>3<<16 | 1<<7 | last<<3 | i&7;
	else
		b[4] = i>>3<<16 | 1<<7 | 1<<6 | 7 - (i&7);
	return b + 6;
}

/*
 * The batch for frame p with its slices: how many dwords, an even
 * number, or -1 if max is too few.
 */
int
mfxavc(u32int *b, int max, Avcpic *p, Avcslice *s, Mfxaddr *a)
{
	u32int *b0;
	int i;

	if(max < Mfxlen(p->nslice))
		return -1;
	b0 = b;
	b = a->gen == 9 ? image9(b, p, s, a) : image(b, p, s, a);
	if(s->firstmb != 0)
		b = phantom(b, p, 0, s->firstmb);
	for(i = 0; i < p->nslice; i++)
		b = slice(b, p, s+i, i == p->nslice-1, a);
	if(a->gen != 9)
		b = phantom(b, p, p->mbw*p->mbh, 0);
	*b++ = Mibatchend;
	if((b-b0) & 1)
		*b++ = 0;
	return b-b0;
}

#define	G2(p)	((p)[0] | (p)[1]<<8)
#define	G4(p)	((p)[0] | (p)[1]<<8 | (p)[2]<<16 | (u32int)(p)[3]<<24)

/*
 * A 'D' message's parameters (avc.h), for a frame of ndata bytes and
 * nsurf surfaces, with pic's mbw and mbh set: 0, or -1 if a number
 * is out of its range. The commands are safe to run for what passes:
 * every address in them is a surface's that is there, or within the
 * frame's data.
 */
int
avcunpack(uchar *p, ulong np, ulong ndata, Avcpic *pic, Avcslice *s, int nsurf)
{
	uchar *e;
	int i, j, k, n, any, v, last;
	Avcref *r;

	if(np < Avcpicsz)
		return -1;
	e = p+np;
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
	if(pic->surf >= nsurf || pic->wbipred > 2)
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
		if(r->ref > Avclong || r->surf >= nsurf || r->surf == pic->surf)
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
	for(i = 0; i < pic->nslice; i++, s++){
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
		if(s->off > ndata || s->n > ndata - s->off || s->bit/8 >= s->n || s->bit > 0x7fff
		|| s->firstmb <= last || s->firstmb >= pic->mbw*pic->mbh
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
		memset(s->ref, 0xff, sizeof s->ref);
		for(k = 0; k < 2; k++)
			for(j = 0; j < s->nref[k]; j++){
				if(*p >= Avcmaxref || pic->ref[*p].ref == 0)
					return -1;
				s->ref[k][j] = *p++;
			}
		memset(s->weight, 0, sizeof s->weight);
		if(v)
			for(k = 0; k < 2; k++)
				for(j = 0; j < s->nref[k]*6; j++){
					v = (schar)*p++;
					n = j%6;
					if(v == -128 && (n&1) == 0 && (n == 0 ? s->lumadenom : s->chromadenom) == 7)
						v = 128;
					s->weight[k][j/6][n] = v;
				}
	}
	return p == e ? 0 : -1;
}
