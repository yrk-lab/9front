/*
 * The macroblocks' syntax: CAVLC and CABAC, and the motion vectors
 * predicted.
 */
#include <u.h>
#include <libc.h>
#include <avc.h>
#include <h264.h>
#include "dec.h"

uchar	zigzag4[16], zigzag8[64];
static uchar	dcscan[4] = {0, 1, 2, 3};	/* chroma's */
static uchar	zigzag8v[4][16];	/* CAVLC deals an 8x8 block out to four */

/* codes looked up: value<<8 | length, 0 for none */
static ushort	tokens[3][16*8];	/* by the leading zeros and 3 bits after the 1 */
static ushort	dctokens[256];
static ushort	zeros[16][512];
static ushort	dczeros[4][8];
static ushort	runs[8][8];

static uchar	nextmps[128], nextlps[128], renorm[256];

/* where 4x4 block i of the stream is */
static uchar	blkx[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
static uchar	blky[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};

static uchar cbpintra[48] = {
	47, 31, 15, 0, 23, 27, 29, 30, 7, 11, 13, 14, 39, 43, 45, 46,
	16, 3, 5, 10, 12, 19, 21, 26, 28, 35, 37, 42, 44, 1, 2, 4,
	8, 17, 18, 20, 24, 6, 9, 22, 25, 32, 33, 34, 36, 40, 38, 41,
};
static uchar cbpinter[48] = {
	0, 16, 1, 2, 4, 8, 32, 3, 5, 10, 12, 15, 47, 7, 11, 13,
	14, 6, 9, 31, 35, 37, 42, 44, 33, 34, 36, 40, 39, 43, 45, 46,
	17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41,
};
static uchar cbpintragrey[16] = {15, 0, 7, 11, 13, 14, 3, 5, 10, 12, 1, 2, 4, 8, 6, 9};
static uchar cbpintergrey[16] = {0, 1, 2, 4, 8, 3, 5, 10, 12, 15, 7, 11, 13, 14, 6, 9};

/* the partitions of a macroblock and of an 8x8 block of it */
enum {
	P16x16,
	P16x8,
	P8x16,
	P8x8,

	/* which lists: bits */
	L0	= 1,
	L1	= 2,
	Bi	= L0|L1,
};

/* B macroblock types 1 to 21: shape, and the lists of its one or two parts */
static uchar bmb[23][3] = {
	{0}, {P16x16, L0}, {P16x16, L1}, {P16x16, Bi},
	{P16x8, L0, L0}, {P8x16, L0, L0}, {P16x8, L1, L1}, {P8x16, L1, L1},
	{P16x8, L0, L1}, {P8x16, L0, L1}, {P16x8, L1, L0}, {P8x16, L1, L0},
	{P16x8, L0, Bi}, {P8x16, L0, Bi}, {P16x8, L1, Bi}, {P8x16, L1, Bi},
	{P16x8, Bi, L0}, {P8x16, Bi, L0}, {P16x8, Bi, L1}, {P8x16, Bi, L1},
	{P16x8, Bi, Bi}, {P8x16, Bi, Bi},
};
/* its 8x8 blocks' types: shape (in halves) and lists, 0 for direct */
static uchar bsub[13][2] = {
	{P16x16, 0}, {P16x16, L0}, {P16x16, L1}, {P16x16, Bi},
	{P16x8, L0}, {P8x16, L0}, {P16x8, L1}, {P8x16, L1},
	{P16x8, Bi}, {P8x16, Bi}, {P8x8, L0}, {P8x8, L1}, {P8x8, Bi},
};
static uchar	psub[4] = {P16x16, P16x8, P8x16, P8x8};
static uchar	nsub[4] = {1, 2, 2, 4};

static void
zigzag(uchar *z, int n)
{
	int s, i, k;

	k = 0;
	for(s = 0; s < 2*n-1; s++)
		for(i = 0; i <= s; i++)
			if(i < n && s-i < n)
				z[k++] = s&1 ? i*n + s-i : (s-i)*n + i;
}

/* the entries of a table of nbit-bit numbers that begin with the code */
static void
code(ushort *t, int nbit, uchar *c, int val)
{
	int i, n;

	n = nbit - c[1];
	if(c[1] == 0 || n < 0)
		return;
	for(i = 0; i < 1<<n; i++)
		t[(c[0]<<n) + i] = val<<8 | c[1];
}

void
parseinit(void)
{
	static Lock l;
	static int done;
	int i, j, k, z, n, v;
	uchar *c;

	lock(&l);
	if(done){
		unlock(&l);
		return;
	}
	zigzag(zigzag4, 4);
	zigzag(zigzag8, 8);
	for(i = 0; i < 64; i++)
		zigzag8v[i&3][i>>2] = zigzag8[i];
	for(i = 0; i < 5; i++)
		for(j = 0; j < 17; j++)
			for(k = 0; k < 4; k++){
				if(i == 3)	/* 6 bits each */
					continue;
				c = tokencode[i][j][k];
				if(c[1] == 0)
					continue;
				v = j<<2 | k;
				if(i == 4){
					code(dctokens, 8, c, v);
					continue;
				}
				for(n = 0; c[0]>>n > 1; n++)
					;
				z = c[1] - 1 - n;	/* leading zeros */
				n = 3 - n;	/* bits not said */
				for(v = 0; v < 1<<n; v++)
					tokens[i][z*8 + ((c[0]<<n & 7) | v)] = (j<<2|k)<<8 | c[1];
			}
	for(i = 1; i < 16; i++)
		for(j = 0; j < 16; j++)
			code(zeros[i], 9, zeroscode[i][j], j);
	for(i = 1; i < 4; i++)
		for(j = 0; j < 4; j++)
			code(dczeros[i], 3, dczeroscode[i][j], j);
	for(i = 1; i < 8; i++)
		for(j = 0; j < 7; j++)
			code(runs[i], 3, runcode[i][j], j);

	for(i = 0; i < 64; i++)
		for(j = 0; j < 2; j++){
			nextmps[i<<1|j] = (i < 62 ? i+1 : i)<<1 | j;
			nextlps[i<<1|j] = lpsnext[i]<<1 | (i == 0 ? !j : j);
		}
	for(i = 1; i < 256; i++)
		for(n = i; n < 256; n <<= 1)
			renorm[i]++;
	done = 1;
	unlock(&l);
}

/*
 * Bits. The buffer goes on with zeros after its end for longer than a
 * macroblock can be.
 */

/* the next 25 bits at least, at the top */
static u32int
peek(Bits *b)
{
	uchar *p;

	p = b->p + (b->i>>3);
	return ((u32int)p[0]<<24 | p[1]<<16 | p[2]<<8 | p[3]) << (b->i&7);
}

static int
get(Bits *b, int n)
{
	u32int v;

	if(n == 0)
		return 0;
	v = peek(b) >> 32-n;
	b->i += n;
	return v;
}

static int
lead(u32int v)
{
	int n;

	if(v == 0)
		return 32;
	n = 0;
	if((v & 0xffff0000) == 0){
		n += 16;
		v <<= 16;
	}
	if((v & 0xff000000) == 0){
		n += 8;
		v <<= 8;
	}
	return n + renorm[v>>24] - 1;
}

static ulong
ue(Bits *b)
{
	int n;

	n = lead(peek(b));
	if(n > 16){
		b->i = b->n+1;	/* no such number here */
		return 0;
	}
	b->i += n;
	return get(b, n+1) - 1;
}

static int
se(Bits *b)
{
	ulong v;

	v = ue(b);
	return v&1 ? (v+1)>>1 : -(int)(v>>1);
}

/*
 * The coefficients of a block, max of them at most, to out where scan
 * says, scaled by dq unless that is nil. The number of them.
 */
static int
cavlc(Dec *d, int nc, short *out, uchar *scan, int max, int *dq, int shift)
{
	int level[16];
	Bits *b;
	u32int v;
	int t, n, ones, i, lc, pre, sl, k, left, pos, round;

	b = &d->b;
	v = peek(b);
	if(nc < 0)
		t = dctokens[v>>24];
	else if(nc >= 8){
		t = v>>26;
		t = (t == 3 ? 0 : (t>>2)+1<<2 | t&3)<<8 | 6;
	}else{
		k = lead(v);
		if(k > 15)
			k = 15;
		if(k == 15)
			t = tokens[nc>>1 > 1 ? 2 : nc>>1][15*8];
		else
			t = tokens[nc>>1 > 1 ? 2 : nc>>1][k*8 + (v<<k+1>>29)];
	}
	b->i += t & 0xff;
	n = t>>10;
	ones = t>>8 & 3;
	if(t != 0 && n == 0)
		return 0;
	if(t == 0 || n > max){
		d->bad = 1;
		return 0;
	}

	v = peek(b);
	for(i = 0; i < ones; i++){
		level[i] = v & 1U<<31 ? -1 : 1;
		v <<= 1;
	}
	b->i += ones;
	sl = n > 10 && ones < 3;
	for(; i < n; i++){
		v = peek(b);
		pre = lead(v);
		if(pre > 24){
			d->bad = 1;
			return 0;
		}
		b->i += pre+1;
		lc = (pre < 15 ? pre : 15) << sl;
		if(pre >= 15)
			lc += get(b, pre-3);
		else if(pre == 14 && sl == 0)
			lc += get(b, 4);
		else
			lc += get(b, sl);
		if(pre >= 15 && sl == 0)
			lc += 15;
		if(pre >= 16)
			lc += (1<<pre-3) - 4096;
		if(i == ones && ones < 3)
			lc += 2;
		level[i] = lc&1 ? -lc-1 >> 1 : lc+2 >> 1;
		if(sl == 0)
			sl = 1;
		if(sl < 6 && lc+2>>1 > 3<<sl-1)
			sl++;
	}

	left = 0;
	if(n < max){
		v = peek(b);
		if(max == 4)
			t = dczeros[n][v>>29];
		else
			t = zeros[n][v>>23];
		b->i += t&0xff;
		left = t>>8;
		if(t == 0 || left+n > max){
			d->bad = 1;
			return 0;
		}
	}
	pos = left+n-1;
	round = 1<<shift>>1;
	for(i = 0;; i++){
		k = scan[pos];
		out[k] = dq == nil ? level[i] : level[i]*dq[k] + round >> shift;
		if(i == n-1)
			break;
		pos--;
		if(left > 0){
			v = peek(b);
			t = runs[left > 6 ? 7 : left][v>>29];
			if(t == 0){	/* 0001 and on */
				t = lead(v);
				if(t > 10){
					d->bad = 1;
					return 0;
				}
				t = t+4<<8 | t+1;
			}
			b->i += t&0xff;
			t >>= 8;
			if(t > left){
				d->bad = 1;
				return 0;
			}
			left -= t;
			pos -= t;
		}
	}
	return n;
}

/*
 * CABAC
 */
static void
refill(Cabac *c)
{
	c->val <<= 16;
	if(c->p < c->e)
		c->val |= c->p[0]<<8 | c->p[1];
	c->p += 2;
	c->nb += 16;
}

static void
arith(Cabac *c, uchar *p, uchar *e)
{
	c->val = p[0]<<16 | p[1]<<8 | p[2];
	c->p = p+3;
	c->e = e;
	c->nb = 15;
	c->range = 510;
}

static void
contexts(Cabac *c, int col, int qp)
{
	int i, v;
	schar *t;

	for(i = 0; i < Nctx; i++){
		t = ctxinit[i][col];
		v = (t[0]*qp >> 4) + t[1];
		if(v < 1)
			v = 1;
		if(v > 126)
			v = 126;
		c->ctx[i] = v <= 63 ? 63-v<<1 : v-64<<1 | 1;
	}
}

static int
bin(Cabac *c, uchar *ctx)
{
	u32int r, v;
	int s, l, n;

	s = *ctx;
	r = c->range;
	l = lpsrange[s>>1][r>>6 & 3];
	r -= l;
	v = r << c->nb;
	if(c->val < v){
		*ctx = nextmps[s];
		if(r >= 256){
			c->range = r;
			return s&1;
		}
		c->range = r<<1;
		c->nb--;
		if(c->nb < 8)
			refill(c);
		return s&1;
	}
	c->val -= v;
	n = renorm[l];
	c->range = l<<n;
	c->nb -= n;
	*ctx = nextlps[s];
	if(c->nb < 8)
		refill(c);
	return ~s&1;
}

static int
bypass(Cabac *c)
{
	u32int v;

	c->nb--;
	v = c->range << c->nb;
	if(c->val >= v){
		c->val -= v;
		if(c->nb < 8)
			refill(c);
		return 1;
	}
	if(c->nb < 8)
		refill(c);
	return 0;
}

static int
terminate(Cabac *c)
{
	c->range -= 2;
	if(c->val >= c->range << c->nb)
		return 1;
	if(c->range < 256){
		c->range <<= 1;
		c->nb--;
		if(c->nb < 8)
			refill(c);
	}
	return 0;
}

/* the kinds of block, ctxBlockCat; the tables are by them */
enum {
	Kdc16,
	Kac16,
	K4,
	Kdcc,
	Kacc,
	K8,
};
static ushort	kcoded[] = {85, 89, 93, 97, 101};
static ushort	ksig[] = {105, 120, 134, 149, 152, 402};
static ushort	klast[] = {166, 181, 195, 210, 213, 417};
static ushort	kabs[] = {227, 237, 247, 257, 266, 426};

/* as cavlc, of kind k; that there are any is known */
static int
cabac(Dec *d, int k, short *out, uchar *scan, int max, int *dq, int shift)
{
	Cabac *c;
	uchar pos[64], *sig, *last, *ab;
	int i, n, one, gt, v, z, m, round;

	c = &d->c;
	sig = c->ctx + ksig[k];
	last = c->ctx + klast[k];
	n = 0;
	if(k == K8){
		for(i = 0; i < 63; i++)
			if(bin(c, sig+sig8[i])){
				pos[n++] = i;
				if(bin(c, last+last8[i]))
					break;
			}
	}else if(k == Kdcc){
		for(i = 0; i < 3; i++)
			if(bin(c, sig+i)){
				pos[n++] = i;
				if(bin(c, last+i))
					break;
			}
	}else
		for(i = 0; i < max-1; i++)
			if(bin(c, sig+i)){
				pos[n++] = i;
				if(bin(c, last+i))
					break;
			}
	if(i == max-1)
		pos[n++] = i;

	ab = c->ctx + kabs[k];
	one = 1;
	gt = 0;
	m = k == Kdcc ? 8 : 9;	/* the last context for more than 1 */
	round = 1<<shift>>1;
	for(i = n-1; i >= 0; i--){
		v = 1;
		if(bin(c, ab+(gt ? 0 : one))){
			z = 5+gt < m ? 5+gt : m;
			for(v = 2; v < 15 && bin(c, ab+z); v++)
				;
			if(v == 15){
				for(z = 0; z < 16 && bypass(c); z++)
					v += 1<<z;
				while(--z >= 0)
					v += bypass(c)<<z;
			}
			gt++;
		}else if(one < 4)
			one++;
		if(bypass(c))
			v = -v;
		z = scan[pos[i]];
		out[z] = dq == nil ? v : v*dq[z] + round >> shift;
	}
	return n;
}

/*
 * A macroblock's coefficients
 */

/* coefficients in the 4x4 block left of or above block x, y of plane k; -1 unknown */
static int
nzleft(Dec *d, int k, int x, int y)
{
	if(k == 0)
		return x > 0 ? d->m->nz[y*4+x-1] : d->A != nil ? d->A->nz[y*4+3] : -1;
	k = 12 + 4*k;
	return x > 0 ? d->m->nz[k+y*2] : d->A != nil ? d->A->nz[k+y*2+1] : -1;
}

static int
nzabove(Dec *d, int k, int x, int y)
{
	if(k == 0)
		return y > 0 ? d->m->nz[y*4-4+x] : d->B != nil ? d->B->nz[12+x] : -1;
	k = 12 + 4*k;
	return y > 0 ? d->m->nz[k+x] : d->B != nil ? d->B->nz[k+2+x] : -1;
}

/* a block of plane k at x, y, of those that are counted; or luma's DC */
static int
block(Dec *d, int kind, int k, int x, int y, short *out, uchar *scan, int max, int *dq, int shift)
{
	int a, b, miss;

	a = nzleft(d, k, x, y);
	b = nzabove(d, k, x, y);
	if(!d->pic.cabac){
		if(a < 0)
			a = b < 0 ? 0 : b;
		else if(b >= 0)
			a = a+b+1 >> 1;
		return cavlc(d, a, out, scan, max, dq, shift);
	}
	miss = (d->m->type & Mintra) != 0;
	a = a < 0 ? miss : a != 0;
	b = b < 0 ? miss : b != 0;
	if(!bin(&d->c, d->c.ctx + kcoded[kind] + a + 2*b))
		return 0;
	return cabac(d, kind, out, scan, max, dq, shift);
}

/* whether DC block k (luma, Cb, Cr) is coded, for CABAC */
static int
dccoded(Dec *d, int k)
{
	int a, b, miss;

	miss = (d->m->type & Mintra) != 0;
	a = d->A == nil ? miss : d->A->dc>>k & 1;
	b = d->B == nil ? miss : d->B->dc>>k & 1;
	if(!bin(&d->c, d->c.ctx + kcoded[k == 0 ? Kdc16 : Kdcc] + a + 2*b))
		return 0;
	d->m->dc |= 1<<k;
	return 1;
}

static void
residual(Dec *d)
{
	Mb *m;
	short dc[16], *co;
	int i, j, k, n, x, y, qp, list, intra;
	int a, b, e, f, *dq, t[16], *o;

	m = d->m;
	intra = (m->type & Mintra) != 0;
	qp = d->qp;
	if(m->type & Mi16){
		memset(dc, 0, sizeof dc);
		if(d->pic.cabac)
			n = dccoded(d, 0) ? cabac(d, Kdc16, dc, zigzag4, 16, nil, 0) : 0;
		else
			n = block(d, Kdc16, 0, 0, 0, dc, zigzag4, 16, nil, 0);
		if(n > 0){
			for(i = 0; i < 4; i++){
				a = dc[i*4] + dc[i*4+1];
				b = dc[i*4] - dc[i*4+1];
				e = dc[i*4+2] + dc[i*4+3];
				f = dc[i*4+2] - dc[i*4+3];
				t[i*4] = a+e;
				t[i*4+1] = a-e;
				t[i*4+2] = b-f;
				t[i*4+3] = b+f;
			}
			k = d->dq4[0][qp][0];
			for(i = 0; i < 4; i++){
				a = t[i] + t[4+i];
				b = t[i] - t[4+i];
				e = t[8+i] + t[12+i];
				f = t[8+i] - t[12+i];
				o = t+i;
				o[0] = a+e;
				o[4] = a-e;
				o[8] = b-f;
				o[12] = b+f;
			}
			for(i = 0; i < 16; i++)
				d->coef[i*16] = t[i]*k + 32 >> 6;
			m->dc |= 1;	/* so that the pixels are made */
		}
	}
	for(i = 0; i < 16; i++){
		if((m->cbp & 1<<(i>>2)) == 0){
			i |= 3;
			continue;
		}
		x = blkx[i];
		y = blky[i];
		j = y*4+x;
		if(m->type & Mt8){
			dq = d->dq8[!intra][qp];
			co = d->coef + (i>>2)*64;
			if(d->pic.cabac){
				n = cabac(d, K8, co, zigzag8, 64, dq, 6);
				m->nz[j] = m->nz[j+1] = m->nz[j+4] = m->nz[j+5] = n;
				i |= 3;
			}else
				m->nz[j] = block(d, K4, 0, x, y, co, zigzag8v[i&3], 16, dq, 6);
			continue;
		}
		dq = d->dq4[intra ? 0 : 3][qp];
		if(m->type & Mi16)
			m->nz[j] = block(d, Kac16, 0, x, y, d->coef+j*16, zigzag4+1, 15, dq, 4);
		else
			m->nz[j] = block(d, K4, 0, x, y, d->coef+j*16, zigzag4, 16, dq, 4);
	}
	for(i = 0; i < 16; i++)
		if(m->nz[i])
			m->coded |= m->type & Mt8 ? 0x33<<(i&10) : 1<<i;
	if(m->cbp>>4 == 0)
		return;
	for(k = 1; k < 3; k++){
		if(d->pic.cabac && !dccoded(d, k))
			continue;
		memset(dc, 0, 4*sizeof dc[0]);
		if(d->pic.cabac)
			cabac(d, Kdcc, dc, dcscan, 4, nil, 0);
		else
			cavlc(d, -1, dc, dcscan, 4, nil, 0);
		a = dc[0] + dc[1];
		b = dc[0] - dc[1];
		e = dc[2] + dc[3];
		f = dc[2] - dc[3];
		n = d->dq4[(intra ? 0 : 3) + k][m->qpc[k-1]][0];
		co = d->coef + 192+64*k;
		co[0] = (a+e)*n >> 5;
		co[16] = (b+f)*n >> 5;
		co[32] = (a-e)*n >> 5;
		co[48] = (b-f)*n >> 5;
	}
	if(m->cbp>>4 == 1)
		return;
	for(k = 1; k < 3; k++){
		list = (intra ? 0 : 3) + k;
		for(i = 0; i < 4; i++)
			m->nz[12+4*k+i] = block(d, Kacc, k, i&1, i>>1,
				d->coef + 192+64*k+16*i, zigzag4+1, 15, d->dq4[list][m->qpc[k-1]], 4);
	}
}

/*
 * Motion
 */

/* the motion around the macroblock, of list l, and none known in it */
static void
loadmotion(Dec *d, int l)
{
	Mot *n;
	schar *r;
	short (*v)[2];
	int i;

	r = d->refc[l];
	v = d->mvc[l];
	memset(r, Unavail, Ncache);
	memset(v, 0, Ncache*sizeof v[0]);
	if(d->B != nil){
		n = d->mot - d->mbw;
		for(i = 0; i < 4; i++){
			r[Cat(i, -1)] = n->ref[l][2+(i>>1)];
			v[Cat(i, -1)][0] = n->mv[l][12+i][0];
			v[Cat(i, -1)][1] = n->mv[l][12+i][1];
		}
	}
	if(d->A != nil){
		n = d->mot - 1;
		for(i = 0; i < 4; i++){
			r[Cat(-1, i)] = n->ref[l][(i&2)+1];
			v[Cat(-1, i)][0] = n->mv[l][i*4+3][0];
			v[Cat(-1, i)][1] = n->mv[l][i*4+3][1];
		}
	}
	if(d->C != nil){
		n = d->mot - d->mbw + 1;
		r[Cat(4, -1)] = n->ref[l][2];
		v[Cat(4, -1)][0] = n->mv[l][12][0];
		v[Cat(4, -1)][1] = n->mv[l][12][1];
	}
	if(d->D != nil){
		n = d->mot - d->mbw - 1;
		r[Cat(-1, -1)] = n->ref[l][3];
		v[Cat(-1, -1)][0] = n->mv[l][15][0];
		v[Cat(-1, -1)][1] = n->mv[l][15][1];
	}
}

static void
loadmvd(Dec *d, int l)
{
	uchar (*v)[2];
	int i;

	v = d->mvdc[l];
	memset(v, 0, Ncache*sizeof v[0]);
	for(i = 0; i < 4; i++){
		if(d->B != nil){
			v[Cat(i, -1)][0] = d->B->mvd[l][12+i][0];
			v[Cat(i, -1)][1] = d->B->mvd[l][12+i][1];
		}
		if(d->A != nil){
			v[Cat(-1, i)][0] = d->A->mvd[l][i*4+3][0];
			v[Cat(-1, i)][1] = d->A->mvd[l][i*4+3][1];
		}
	}
}

static int
median(int a, int b, int c)
{
	if(a > b){
		if(b > c)
			return b;
		return a < c ? a : c;
	}
	if(a > c)
		return a;
	return b < c ? b : c;
}

/* the vector to expect for the block at x, y, w wide, that refers to ref */
static void
predict(Dec *d, int l, int x, int y, int w, int ref, short *mv)
{
	schar *r;
	short (*v)[2];
	int a, b, c, n;

	r = d->refc[l];
	v = d->mvc[l];
	a = Cat(x-1, y);
	b = Cat(x, y-1);
	c = Cat(x+w, y-1);
	if(r[c] == Unavail)
		c = Cat(x-1, y-1);
	if(r[b] == Unavail && r[c] == Unavail && r[a] != Unavail){
		mv[0] = v[a][0];
		mv[1] = v[a][1];
		return;
	}
	n = (r[a] == ref) + (r[b] == ref) + (r[c] == ref);
	if(n == 1){
		if(r[b] == ref)
			a = b;
		else if(r[c] == ref)
			a = c;
		mv[0] = v[a][0];
		mv[1] = v[a][1];
		return;
	}
	mv[0] = median(v[a][0], v[b][0], v[c][0]);
	mv[1] = median(v[a][1], v[b][1], v[c][1]);
}

/* the same for a part of a 16x8 or 8x16 macroblock */
static void
predictpart(Dec *d, int l, int shape, int i, int ref, short *mv)
{
	schar *r;
	int n;

	r = d->refc[l];
	if(shape == P16x8)
		n = i == 0 ? Cat(0, -1) : Cat(-1, 2);
	else if(i == 0)
		n = Cat(-1, 0);
	else{
		n = Cat(4, -1);
		if(r[n] == Unavail)
			n = Cat(1, -1);
	}
	if(r[n] == ref){
		mv[0] = d->mvc[l][n][0];
		mv[1] = d->mvc[l][n][1];
		return;
	}
	if(shape == P16x8)
		predict(d, l, 0, i*2, 4, ref, mv);
	else
		predict(d, l, i*2, 0, 2, ref, mv);
}

/* a block's motion to the cache */
static void
setmotion(Dec *d, int l, int x, int y, int w, int h, int ref, int mx, int my)
{
	int i, j, k;

	for(j = 0; j < h; j++)
		for(i = 0; i < w; i++){
			k = Cat(x+i, y+j);
			d->refc[l][k] = ref;
			d->mvc[l][k][0] = mx;
			d->mvc[l][k][1] = my;
		}
}

/* from the cache to the frame */
static void
keepmotion(Dec *d, int l)
{
	Mot *m;
	int i, k, r;

	m = d->mot;
	for(i = 0; i < 16; i++){
		k = Cat(i&3, i>>2);
		m->mv[l][i][0] = d->mvc[l][k][0];
		m->mv[l][i][1] = d->mvc[l][k][1];
	}
	for(i = 0; i < 4; i++){
		r = d->refc[l][Cat((i&1)*2, i&2)];
		m->ref[l][i] = r;
		m->surf[l][i] = r < 0 ? None : d->ref[l][r].surf;
	}
}

static void
nomotion(Dec *d, int l)
{
	memset(d->mot->mv[l], 0, sizeof d->mot->mv[l]);
	memset(d->mot->ref[l], -1, sizeof d->mot->ref[l]);
	memset(d->mot->surf[l], None, sizeof d->mot->surf[l]);
}

static int
mvdpart(Cabac *c, uchar *ctx, int sum)
{
	int v, k, n;

	if(!bin(c, ctx + (sum < 3 ? 0 : sum > 32 ? 2 : 1)))
		return 0;
	k = 3;
	for(v = 1; v < 9 && bin(c, ctx+k); v++)
		if(k < 6)
			k++;
	if(v == 9){
		for(n = 3; n < 16 && bypass(c); n++)
			v += 1<<n;
		while(--n >= 0)
			v += bypass(c)<<n;
	}
	return bypass(c) ? -v : v;
}

/* read the difference of a block's vector from mv, and keep the block's motion */
static void
readmv(Dec *d, int l, int x, int y, int w, int h, int ref, short *mv)
{
	int dx, dy, a, b, i, j;
	uchar (*v)[2];

	if(d->pic.cabac){
		v = d->mvdc[l];
		a = Cat(x-1, y);
		b = Cat(x, y-1);
		dx = mvdpart(&d->c, d->c.ctx+40, v[a][0]+v[b][0]);
		dy = mvdpart(&d->c, d->c.ctx+47, v[a][1]+v[b][1]);
		a = dx < 0 ? -dx : dx;
		b = dy < 0 ? -dy : dy;
		if(a > 127)
			a = 127;
		if(b > 127)
			b = 127;
		for(j = 0; j < h; j++)
			for(i = 0; i < w; i++){
				v[Cat(x+i, y+j)][0] = a;
				v[Cat(x+i, y+j)][1] = b;
			}
	}else{
		dx = se(&d->b);
		dy = se(&d->b);
	}
	setmotion(d, l, x, y, w, h, ref, mv[0]+dx, mv[1]+dy);
}

/* the reference of the 8x8 block i, and of its part */
static int
readref(Dec *d, int l, int i)
{
	Bits *b;
	Cabac *c;
	int n, k, v;

	n = d->s->nref[l];
	if(n == 1)
		return 0;
	if(!d->pic.cabac){
		b = &d->b;
		v = n == 2 ? !get(b, 1) : ue(b);
	}else{
		c = &d->c;
		k = 0;
		if(i&1 ? d->m->refgt[l]>>i-1 & 1 : d->A != nil && d->A->refgt[l]>>i+1 & 1)
			k++;
		if(i&2 ? d->m->refgt[l]>>i-2 & 1 : d->B != nil && d->B->refgt[l]>>i+2 & 1)
			k += 2;
		for(v = 0; v < 32 && bin(c, c->ctx+54+k); v++)
			k = v == 0 ? 4 : 5;
	}
	if(v < 0 || v >= n){
		d->bad = 1;
		return 0;
	}
	return v;
}

/*
 * Direct motion, of the 8x8 blocks in mask, to the caches. Blocks take
 * their neighbour's motion or that of the same block of the first
 * frame of list 1.
 */
static void
direct(Dec *d, int mask)
{
	Frame *col;
	Mot *m;
	schar *r;
	short mv[2][2], *cv;
	int ref[2], i, j, k, l, n, x, y, still, cl, cr, a, b, c, s, step;

	col = &d->frame[d->ref[1][0].surf];
	m = &col->mot[d->mbw*d->y + d->x];
	ref[0] = ref[1] = 0;
	memset(mv, 0, sizeof mv);
	if(d->s->spatial){
		for(l = 0; l < 2; l++){
			r = d->refc[l];
			a = r[Cat(-1, 0)];
			b = r[Cat(0, -1)];
			c = r[Cat(4, -1)];
			if(c == Unavail)
				c = r[Cat(-1, -1)];
			/* the least that is not negative */
			if(b >= 0 && (a < 0 || b < a))
				a = b;
			if(c >= 0 && (a < 0 || c < a))
				a = c;
			ref[l] = a < 0 ? -1 : a;
			if(a >= 0)
				predict(d, l, 0, 0, 4, a, mv[l]);
		}
	}
	step = d->pic.direct8 ? 2 : 1;
	for(i = 0; i < 4; i++){
		if((mask & 1<<i) == 0)
			continue;
		cl = m->ref[0][i] < 0;
		cr = m->ref[cl][i];
		for(n = 0; n < 4; n += step*step){
			x = (i&1)*2 + (n&1);
			y = (i&2) + (n>>1);
			if(step == 2)	/* the corner's */
				cv = m->mv[cl][(i>>1)*12 + (i&1)*3];
			else
				cv = m->mv[cl][y*4+x];
			if(d->s->spatial){
				still = !d->ref[1][0].islong && cr == 0
					&& cv[0] >= -1 && cv[0] <= 1 && cv[1] >= -1 && cv[1] <= 1;
				for(l = 0; l < 2; l++)
					if(ref[0] < 0 && ref[1] < 0)
						setmotion(d, l, x, y, step, step, 0, 0, 0);
					else if(ref[l] == 0 && still)
						setmotion(d, l, x, y, step, step, 0, 0, 0);
					else
						setmotion(d, l, x, y, step, step, ref[l], mv[l][0], mv[l][1]);
				continue;
			}
			k = 0;
			if(cr >= 0){
				/* the same frame in our list */
				s = m->surf[cl][i];
				for(j = 0; j < d->s->nref[0]; j++)
					if(d->frame[d->ref[0][j].surf].id == col->refid[s]){
						k = j;
						break;
					}
			}
			s = d->tscale[k];
			a = cv[0];
			b = cv[1];
			if(cr < 0)
				a = b = 0;
			mv[0][0] = s*a + 128 >> 8;
			mv[0][1] = s*b + 128 >> 8;
			mv[1][0] = mv[0][0] - a;
			mv[1][1] = mv[0][1] - b;
			setmotion(d, 0, x, y, step, step, k, mv[0][0], mv[0][1]);
			setmotion(d, 1, x, y, step, step, 0, mv[1][0], mv[1][1]);
		}
	}
}

/* a P macroblock of nothing but its predicted motion */
static void
skipp(Dec *d)
{
	short mv[2];
	int a, b;

	loadmotion(d, 0);
	mv[0] = mv[1] = 0;
	a = Cat(-1, 0);
	b = Cat(0, -1);
	if(d->A != nil && d->B != nil
	&& (d->refc[0][a] != 0 || d->mvc[0][a][0] != 0 || d->mvc[0][a][1] != 0)
	&& (d->refc[0][b] != 0 || d->mvc[0][b][0] != 0 || d->mvc[0][b][1] != 0))
		predict(d, 0, 0, 0, 4, 0, mv);
	setmotion(d, 0, 0, 0, 4, 4, 0, mv[0], mv[1]);
	keepmotion(d, 0);
	nomotion(d, 1);
}

static void
directmb(Dec *d)
{
	loadmotion(d, 0);
	loadmotion(d, 1);
	direct(d, 15);
	keepmotion(d, 0);
	keepmotion(d, 1);
}

static int
subtype(Dec *d)
{
	Cabac *c;
	uchar *x;
	int v;

	if(!d->pic.cabac)
		return ue(&d->b);
	c = &d->c;
	if(d->s->type == AvcP){
		x = c->ctx+21;
		if(bin(c, x))
			return 0;
		if(!bin(c, x+1))
			return 1;
		return bin(c, x+2) ? 2 : 3;
	}
	x = c->ctx+36;
	if(!bin(c, x))
		return 0;
	if(!bin(c, x+1))
		return 1 + bin(c, x+3);
	v = 3;
	if(bin(c, x+2)){
		if(bin(c, x+3))
			return 11 + bin(c, x+3);
		v += 4;
	}
	v += 2*bin(c, x+3);
	v += bin(c, x+3);
	return v;
}

/*
 * The motion of an inter macroblock: its shape, and which lists its
 * parts use. Whether an 8x8 transform is allowed.
 */
static int
motion(Dec *d, int shape, uchar *lists, int ref0)
{
	int i, j, k, l, t, n, x, y, px, py, w, h, mask, ok8, nl;
	int ref[2][4], sub[4], use[4];
	schar keep[2][Ncache];
	short keepv[2][Ncache][2];
	short mv[2];

	ok8 = 1;
	mask = 0;
	nl = d->s->type == AvcB ? 2 : 1;
	for(l = 0; l < nl; l++){
		loadmotion(d, l);
		if(d->pic.cabac)
			loadmvd(d, l);
	}
	if(shape == P8x8){
		for(i = 0; i < 4; i++){
			t = subtype(d);
			if(t < 0 || t >= (nl == 2 ? nelem(bsub) : nelem(psub))){
				d->bad = 1;
				t = 0;
			}
			if(nl == 1){
				sub[i] = psub[t];
				use[i] = L0;
			}else{
				sub[i] = bsub[t][0];
				use[i] = bsub[t][1];
			}
			if(use[i] == 0){
				mask |= 1<<i;
				if(!d->pic.direct8)
					ok8 = 0;
			}else if(sub[i] != P16x16)
				ok8 = 0;
		}
		if(mask){
			/* worked out now, but not known to the blocks before them */
			direct(d, mask);
			memmove(keep, d->refc, sizeof keep);
			memmove(keepv, d->mvc, sizeof keepv);
			for(l = 0; l < 2; l++)
				for(i = 0; i < 16; i++)
					d->refc[l][Cat(i&3, i>>2)] = Unavail;
		}
		for(l = 0; l < nl; l++){
			for(i = 0; i < 4; i++){
				ref[l][i] = -1;
				if(use[i] & 1<<l){
					ref[l][i] = ref0 ? 0 : readref(d, l, i);
					if(ref[l][i] > 0)
						d->m->refgt[l] |= 1<<i;
				}
			}
		}
		for(l = 0; l < nl; l++)
			for(i = 0; i < 4; i++){
				x = (i&1)*2;
				y = i&2;
				if(use[i] == 0){
					for(j = 0; j < 4; j++){
						k = Cat(x+(j&1), y+(j>>1));
						d->refc[l][k] = keep[l][k];
						d->mvc[l][k][0] = keepv[l][k][0];
						d->mvc[l][k][1] = keepv[l][k][1];
					}
					continue;
				}
				t = ref[l][i];
				setmotion(d, l, x, y, 2, 2, t, 0, 0);
				if(t < 0)
					continue;
				k = sub[i];
				w = k == P16x16 || k == P16x8 ? 2 : 1;
				h = k == P16x16 || k == P8x16 ? 2 : 1;
				n = nsub[k];
				for(j = 0; j < n; j++){
					px = x + (w == 1 ? j&1 : 0);
					py = y + (w == 1 ? j>>1 : j);
					predict(d, l, px, py, w, t, mv);
					readmv(d, l, px, py, w, h, t, mv);
				}
			}
	}else{
		n = shape == P16x16 ? 1 : 2;
		w = shape == P8x16 ? 2 : 4;
		h = shape == P16x8 ? 2 : 4;
		for(l = 0; l < nl; l++)
			for(i = 0; i < n; i++){
				k = -1;
				if(lists[i] & 1<<l){
					k = readref(d, l, shape == P16x8 ? i*2 : i);
					if(k > 0)
						d->m->refgt[l] |= shape == P16x16 ? 15 :
							shape == P16x8 ? 3<<i*2 : 5<<i;
				}
				ref[l][i] = k;
			}
		for(l = 0; l < nl; l++)
			for(i = 0; i < n; i++){
				x = shape == P8x16 ? i*2 : 0;
				y = shape == P16x8 ? i*2 : 0;
				k = ref[l][i];
				if(k < 0){
					setmotion(d, l, x, y, w, h, -1, 0, 0);
					continue;
				}
				if(shape == P16x16)
					predict(d, l, 0, 0, 4, k, mv);
				else
					predictpart(d, l, shape, i, k, mv);
				readmv(d, l, x, y, w, h, k, mv);
			}
	}
	for(l = 0; l < nl; l++){
		keepmotion(d, l);
		if(d->pic.cabac)
			for(i = 0; i < 16; i++){
				k = Cat(i&3, i>>2);
				d->m->mvd[l][i][0] = d->mvdc[l][k][0];
				d->m->mvd[l][i][1] = d->mvdc[l][k][1];
			}
	}
	if(nl == 1)
		nomotion(d, 1);
	return ok8;
}

/*
 * Macroblocks
 */

/* I macroblock types, after the first bin: 1 to 25 */
static int
intratype(Cabac *c, uchar *x, int inslice)
{
	int v;

	if(terminate(c))
		return 25;
	v = 1;
	v += 12*bin(c, x);
	if(bin(c, x+1))
		v += 4 + 4*bin(c, x+1+inslice);
	v += 2*bin(c, x+2+inslice);
	v += bin(c, x+2+2*inslice);
	return v;
}

/* mb_type, with 100 added to an intra one's in P and B slices */
static int
mbtype(Dec *d)
{
	Cabac *c;
	uchar *x;
	int v, k;

	if(!d->pic.cabac){
		v = ue(&d->b);
		if(d->s->type == AvcP)
			return v < 5 ? v : v-5+100;
		if(d->s->type == AvcB)
			return v < 23 ? v : v-23+100;
		return v+100;
	}
	c = &d->c;
	switch(d->s->type){
	case AvcI:
		k = 0;
		if(d->A != nil && (d->A->type & (Mi4|Mi8)) == 0)
			k++;
		if(d->B != nil && (d->B->type & (Mi4|Mi8)) == 0)
			k++;
		if(!bin(c, c->ctx+3+k))
			return 100;
		return 100 + intratype(c, c->ctx+3+3, 1);
	case AvcP:
		x = c->ctx+14;
		if(!bin(c, x)){
			if(!bin(c, x+1))
				return 3*bin(c, x+2);
			return 2 - bin(c, x+3);
		}
		if(!bin(c, c->ctx+17))
			return 100;
		return 100 + intratype(c, c->ctx+17+1, 0);
	}
	x = c->ctx+27;
	k = 0;
	if(d->A != nil && (d->A->type & Mdirect) == 0)
		k++;
	if(d->B != nil && (d->B->type & Mdirect) == 0)
		k++;
	if(!bin(c, x+k))
		return 0;
	if(!bin(c, x+3))
		return 1 + bin(c, x+5);
	v = bin(c, x+4);
	for(k = 0; k < 3; k++)
		v = v<<1 | bin(c, x+5);
	if(v < 8)
		return v+3;
	if(v == 13){
		if(!bin(c, c->ctx+32))
			return 100;
		return 100 + intratype(c, c->ctx+32+1, 0);
	}
	if(v == 14)
		return 11;
	if(v == 15)
		return 22;
	return (v<<1 | bin(c, x+5)) - 4;
}

static int
codedpattern(Dec *d, int intra)
{
	Cabac *c;
	int v, i, a, b;
	uchar *x;

	if(!d->pic.cabac){
		v = ue(&d->b);
		if(d->pic.grey){
			if(v < 16)
				return intra ? cbpintragrey[v] : cbpintergrey[v];
		}else if(v < 48)
			return intra ? cbpintra[v] : cbpinter[v];
		d->bad = 1;
		return 0;
	}
	c = &d->c;
	v = 0;
	for(i = 0; i < 4; i++){
		if(i&1)
			a = v>>i-1 & 1;
		else
			a = d->A == nil || d->A->cbp>>i+1 & 1;
		if(i&2)
			b = v>>i-2 & 1;
		else
			b = d->B == nil || d->B->cbp>>i+2 & 1;
		v |= bin(c, c->ctx+73 + !a + 2*!b)<<i;
	}
	if(d->pic.grey)
		return v;
	x = c->ctx+77;
	a = d->A == nil ? 0 : d->A->cbp>>4;
	b = d->B == nil ? 0 : d->B->cbp>>4;
	if(bin(c, x + (a != 0) + 2*(b != 0)))
		v |= 16<<bin(c, x+4 + (a == 2) + 2*(b == 2));
	return v;
}

static void
readqp(Dec *d)
{
	Cabac *c;
	int v, k;

	if(!d->pic.cabac)
		v = se(&d->b);
	else{
		c = &d->c;
		v = 0;
		k = d->lastdqp != 0;
		while(bin(c, c->ctx+60+k)){
			k = v == 0 ? 2 : 3;
			if(++v > 104)
				break;
		}
		v = v&1 ? v+1>>1 : -(v>>1);
	}
	if(v < -26 || v > 25){
		d->bad = 1;
		v = 0;
	}
	d->lastdqp = v;
	d->qp = (d->qp + v + 52) % 52;
}

static void
setqp(Dec *d)
{
	d->m->qp = d->qp;
	d->m->qpc[0] = d->qpctab[0][d->qp];
	d->m->qpc[1] = d->qpctab[1][d->qp];
}

/* whether the macroblock has an 8x8 transform */
static int
transform8(Dec *d)
{
	int k;

	if(!d->pic.cabac)
		return get(&d->b, 1);
	k = d->A != nil && d->A->type & Mt8;
	k += d->B != nil && d->B->type & Mt8;
	return bin(&d->c, d->c.ctx+399+k);
}

static void
intramodes(Dec *d)
{
	Mb *m;
	Cabac *c;
	int i, j, x, y, a, b, v, step;

	m = d->m;
	c = &d->c;
	step = m->type & Mi8 ? 4 : 1;
	for(i = 0; i < 16; i += step){
		x = blkx[i];
		y = blky[i];
		j = y*4+x;
		if(x > 0)
			a = m->mode[j-1];
		else
			a = d->A != nil ? d->A->mode[j+3] : -1;
		if(y > 0)
			b = m->mode[j-4];
		else
			b = d->B != nil ? d->B->mode[j+12] : -1;
		if(a < 0 || b < 0)
			a = 2;
		else if(b < a)
			a = b;
		if(d->pic.cabac){
			if(!bin(c, c->ctx+68)){
				v = bin(c, c->ctx+69);
				v |= bin(c, c->ctx+69)<<1;
				v |= bin(c, c->ctx+69)<<2;
				a = v < a ? v : v+1;
			}
		}else if(!get(&d->b, 1)){
			v = get(&d->b, 3);
			a = v < a ? v : v+1;
		}
		m->mode[j] = a;
		if(step == 4)
			m->mode[j+1] = m->mode[j+4] = m->mode[j+5] = a;
	}
}

static int
chromamode(Dec *d)
{
	Cabac *c;
	int v;

	if(!d->pic.cabac){
		v = ue(&d->b);
		if(v > 3){
			d->bad = 1;
			v = 0;
		}
		return v;
	}
	c = &d->c;
	v = d->A != nil && d->A->cmode != 0;
	v += d->B != nil && d->B->cmode != 0;
	if(!bin(c, c->ctx+64+v))
		return 0;
	if(!bin(c, c->ctx+64+3))
		return 1;
	return 2 + bin(c, c->ctx+64+3);
}

/* pixels as they are */
static void
pcm(Dec *d)
{
	uchar *p, *e;
	Bits *b;
	Cabac *c;
	int i, n;

	n = d->pic.grey ? 256 : 384;
	b = &d->b;
	c = &d->c;
	if(d->pic.cabac)
		b->i = (c->p - b->p)*8 - c->nb;
	b->i = b->i+7 & ~7;
	p = b->p + (b->i>>3);
	e = b->p + (b->n+7>>3);
	if(p > e || e-p < n){
		d->bad = 1;
		return;
	}
	for(i = 0; i < n; i++)
		d->coef[i] = p[i];
	b->i += n*8;
	if(d->pic.cabac)
		arith(c, p+n, e);
	memset(d->m->nz, 16, sizeof d->m->nz);
	d->m->dc = 7;
	d->m->cbp = 0x2f;
	d->m->qp = 0;
	d->m->qpc[0] = d->qpctab[0][0];
	d->m->qpc[1] = d->qpctab[1][0];
	d->lastdqp = 0;
}

static void
macroblock(Dec *d)
{
	Mb *m;
	uchar lists[2];
	int t, shape, ok8, intra;

	m = d->m;
	t = mbtype(d);
	intra = t >= 100;
	ok8 = 1;
	if(intra){
		t -= 100;
		nomotion(d, 0);
		nomotion(d, 1);
		if(t > 25){
			d->bad = 1;
			return;
		}
		if(t == 25){
			m->type = Mpcm;
			memset(m->mode, 2, sizeof m->mode);
			pcm(d);
			return;
		}
		if(t == 0){
			m->type = Mi4;
			if(d->pic.transform8 && transform8(d))
				m->type = Mi8|Mt8;
			intramodes(d);
		}else{
			m->type = Mi16;
			memset(m->mode, 2, sizeof m->mode);
			t--;
			d->i16mode = t&3;
			m->cbp = (t >= 12 ? 15 : 0) | (t/4 % 3)<<4;
		}
		if(!d->pic.grey)
			m->cmode = chromamode(d);
	}else{
		m->type = 0;
		memset(m->mode, d->pic.constrintra ? -1 : 2, sizeof m->mode);
		if(d->s->type == AvcB && t == 0){
			m->type = Mdirect;
			directmb(d);
			ok8 = d->pic.direct8;
		}else if(d->s->type == AvcB){
			shape = P8x8;
			lists[0] = lists[1] = 0;
			if(t < 22){
				shape = bmb[t][0];
				lists[0] = bmb[t][1];
				lists[1] = bmb[t][2];
			}else if(t > 22){
				d->bad = 1;
				return;
			}
			ok8 = motion(d, shape, lists, 0);
		}else{
			lists[0] = lists[1] = L0;
			shape = t < 3 ? t : P8x8;
			ok8 = motion(d, shape, lists, t == 4);
		}
	}
	if((m->type & Mi16) == 0){
		m->cbp = codedpattern(d, intra);
		if(!intra && ok8 && m->cbp&15 && d->pic.transform8 && transform8(d))
			m->type |= Mt8;
	}
	if(m->cbp != 0 || m->type & Mi16)
		readqp(d);
	else
		d->lastdqp = 0;
	setqp(d);
	if(d->bad)
		return;
	if(m->cbp != 0 || m->type & Mi16)
		residual(d);
}

/* the macroblock at n and its neighbours */
static void
place(Dec *d, int n)
{
	Mb *m;

	d->x = n%d->mbw;
	d->y = n/d->mbw;
	m = &d->mbs[n];
	d->m = m;
	d->mot = &d->cur->mot[n];
	d->A = d->x > 0 && m[-1].slice == d->nslice ? m-1 : nil;
	d->B = d->C = d->D = nil;
	if(d->y > 0){
		m -= d->mbw;
		if(m->slice == d->nslice)
			d->B = m;
		if(d->x < d->mbw-1 && m[1].slice == d->nslice)
			d->C = m+1;
		if(d->x > 0 && m[-1].slice == d->nslice)
			d->D = m-1;
	}
	m = d->m;
	memset(m, 0, sizeof *m);
	m->slice = d->nslice;
}

/* the macroblock is not in the stream: predicted, or in P where the last was */
static void
skip(Dec *d)
{
	d->m->type = Mskip;
	memset(d->m->mode, d->pic.constrintra ? -1 : 2, sizeof d->m->mode);
	if(d->s->type == AvcB){
		d->m->type |= Mdirect;
		directmb(d);
	}else
		skipp(d);
	d->lastdqp = 0;
	setqp(d);
}

int
parseslice(Dec *d)
{
	Bits *b;
	Cabac *c;
	int n, e, k, end, nmb;

	b = &d->b;
	c = &d->c;
	d->qp = d->s->qp;
	d->lastdqp = 0;
	d->bad = 0;

	/* the slice ends with a 1 and zeros */
	for(e = d->n; e > 0 && d->buf[e-1] == 0; e--)
		;
	if(e == 0)
		return 0;
	for(k = 0; (d->buf[e-1] & 1<<k) == 0; k++)
		;
	b->p = d->buf;
	b->i = d->s->bit;
	b->n = e*8 - k - 1;
	if(d->pic.cabac){
		b->i = b->i+7 & ~7;
		contexts(c, d->s->type == AvcI ? 0 : d->s->cabacidc+1, d->qp);
		arith(c, b->p + (b->i>>3), b->p+e);
	}

	nmb = d->mbw*d->mbh;
	end = 0;
	d->skiprun = -1;
	for(n = d->s->firstmb; !end; n++){
		if(n >= nmb)
			return 0;
		if(n%d->mbw == 0 && n > d->s->firstmb)
			reconrow(d, n/d->mbw - 1);
		place(d, n);
		if(d->pic.cabac){
			k = 0;
			if(d->s->type != AvcI){
				if(d->A != nil && (d->A->type & Mskip) == 0)
					k++;
				if(d->B != nil && (d->B->type & Mskip) == 0)
					k++;
				k = bin(c, c->ctx + (d->s->type == AvcP ? 11 : 24) + k);
			}
			if(k)
				skip(d);
			else
				macroblock(d);
			end = terminate(c);
			if(c->p > c->e + 8)
				d->bad = 1;
		}else{
			if(d->s->type != AvcI && d->skiprun < 0)
				d->skiprun = ue(b);
			if(d->skiprun > 0){
				d->skiprun--;
				skip(d);
				end = d->skiprun == 0 && b->i >= b->n;
			}else{
				d->skiprun = -1;
				macroblock(d);
				end = b->i >= b->n;
			}
			if(b->i > b->n)
				d->bad = 1;
		}
		if(d->bad){
			d->m->slice = 0;
			return 0;
		}
		recon(d);
	}
	if(n%d->mbw == 0)
		reconrow(d, n/d->mbw - 1);
	return 1;
}
