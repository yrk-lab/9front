/*
 * The pixels of a macroblock, before the filter: predicted from the
 * frame or from others, and the coefficients added.
 */
#include <u.h>
#include <libc.h>
#include <avc.h>
#include <h264.h>
#include "dec.h"

/*
 * Transforms
 */

/* idct4 if only the first is not 0 */
static void
idctdc(uchar *p, int w, short *c)
{
	int i, v, x;

	v = c[0] + 32 >> 6;
	c[0] = 0;
	for(i = 0; i < 4; i++){
		x = p[0] + v;
		p[0] = clip(x);
		x = p[1] + v;
		p[1] = clip(x);
		x = p[2] + v;
		p[2] = clip(x);
		x = p[3] + v;
		p[3] = clip(x);
		p += w;
	}
}

/*
 * Intra prediction. The edge e of a block: e[0] is the pixel above
 * and left, those above go on from e[1], those at the left from e[-1]
 * down.
 */
#define	F3(a, b, c)	((a) + 2*(b) + (c) + 2 >> 2)
#define	F2(a, b)	((a) + (b) + 1 >> 1)

static void
fill(uchar *p, int w, int n, int v)
{
	int i;

	for(i = 0; i < n; i++, p += w)
		memset(p, v, n);
}

/* a 4x4 or 8x8 block; above and left, which there is of the edge, matter for DC */
static void
predblock(uchar *p, int w, int n, int mode, uchar *e, int above, int left)
{
	int x, y, k, z, v;
	uchar *q;

	switch(mode){
	case 0:	/* down */
		for(y = 0; y < n; y++, p += w)
			memmove(p, e+1, n);
		break;
	case 1:	/* across */
		for(y = 0; y < n; y++, p += w)
			memset(p, e[-1-y], n);
		break;
	case 2:
		v = 0;
		for(k = 1; k <= n; k++){
			if(above)
				v += e[k];
			if(left)
				v += e[-k];
		}
		if(above && left)
			v = (v+n)/(2*n);
		else if(above || left)
			v = (v+n/2)/n;
		else
			v = 128;
		fill(p, w, n, v);
		break;
	case 3:	/* down and left */
		for(y = 0; y < n; y++, p += w)
			for(x = 0; x < n; x++){
				q = e+1+x+y;
				p[x] = x+y == 2*n-2 ? q[0] + 3*q[1] + 2 >> 2 : F3(q[0], q[1], q[2]);
			}
		break;
	case 4:	/* down and right */
		for(y = 0; y < n; y++, p += w)
			for(x = 0; x < n; x++){
				q = e+x-y;
				p[x] = F3(q[-1], q[0], q[1]);
			}
		break;
	case 5:	/* right of down */
		for(y = 0; y < n; y++, p += w)
			for(x = 0; x < n; x++){
				z = 2*x-y;
				q = e + x-(y>>1);
				if(z < -1){
					q = e - (y-2*x-1);
					p[x] = F3(q[-1], q[0], q[1]);
				}else if(z == -1)
					p[x] = F3(e[-1], e[0], e[1]);
				else if(z & 1)
					p[x] = F3(q[-1], q[0], q[1]);
				else
					p[x] = F2(q[0], q[1]);
			}
		break;
	case 6:	/* below right */
		for(y = 0; y < n; y++, p += w)
			for(x = 0; x < n; x++){
				z = 2*y-x;
				q = e - (y-(x>>1));
				if(z < -1){
					q = e + x-2*y-1;
					p[x] = F3(q[-1], q[0], q[1]);
				}else if(z == -1)
					p[x] = F3(e[-1], e[0], e[1]);
				else if(z & 1)
					p[x] = F3(q[-1], q[0], q[1]);
				else
					p[x] = F2(q[0], q[-1]);
			}
		break;
	case 7:	/* left of down */
		for(y = 0; y < n; y++, p += w)
			for(x = 0; x < n; x++){
				q = e+1 + x+(y>>1);
				p[x] = y&1 ? F3(q[0], q[1], q[2]) : F2(q[0], q[1]);
			}
		break;
	default:	/* up and right */
		for(y = 0; y < n; y++, p += w)
			for(x = 0; x < n; x++){
				z = x+2*y;
				q = e-1 - (y+(x>>1));
				if(z > 2*n-3)
					p[x] = e[-n];
				else if(z == 2*n-3)
					p[x] = e[1-n] + 3*e[-n] + 2 >> 2;
				else if(z & 1)
					p[x] = F3(q[0], q[-1], q[-2]);
				else
					p[x] = F2(q[0], q[-1]);
			}
		break;
	}
}

/* an 8x8 block's edge is smoothed first; corner, whether there is e[0] */
static void
smooth(uchar *e, int above, int left, int corner)
{
	uchar t[25], *o;
	int i;

	o = t+8;
	memmove(t, e-8, sizeof t);
	if(above){
		e[1] = corner ? F3(o[0], o[1], o[2]) : 3*o[1] + o[2] + 2 >> 2;
		for(i = 2; i < 16; i++)
			e[i] = F3(o[i-1], o[i], o[i+1]);
		e[16] = o[15] + 3*o[16] + 2 >> 2;
	}
	if(left){
		e[-1] = corner ? F3(o[0], o[-1], o[-2]) : 3*o[-1] + o[-2] + 2 >> 2;
		for(i = 2; i < 8; i++)
			e[-i] = F3(o[1-i], o[-i], o[-1-i]);
		e[-8] = o[-7] + 3*o[-8] + 2 >> 2;
	}
	if(corner){
		if(above && left)
			e[0] = F3(o[1], o[0], o[-1]);
		else if(above)
			e[0] = 3*o[0] + o[1] + 2 >> 2;
		else if(left)
			e[0] = 3*o[0] + o[-1] + 2 >> 2;
	}
}

/* 16x16 luma's or 8x8 chroma's plane */
static void
plane(uchar *p, int w, int n, uchar *top)
{
	int i, x, y, h, v, a, b, c, m, t;

	m = n/2;
	h = v = 0;
	for(i = 1; i <= m; i++){
		h += i*(top[m-1+i] - top[m-1-i]);
		v += i*(p[(m-1+i)*w-1] - (i == m ? top[-1] : p[(m-1-i)*w-1]));
	}
	a = 16*(p[(n-1)*w-1] + top[n-1]);
	if(n == 16){
		b = 5*h + 32 >> 6;
		c = 5*v + 32 >> 6;
	}else{
		b = 34*h + 32 >> 6;
		c = 34*v + 32 >> 6;
	}
	for(y = 0; y < n; y++, p += w){
		t = a - (m-1)*b + (y-(m-1))*c + 16;
		for(x = 0; x < n; x++){
			i = t>>5;
			p[x] = clip(i);
			t += b;
		}
	}
}

static void
intrachroma(Dec *d, uchar *p, uchar *top, int above, int left)
{
	int i, w, l0, l1, t0, t1;

	w = d->cw;
	switch(d->m->cmode){
	case 0:
		l0 = l1 = t0 = t1 = 0;
		for(i = 0; i < 4; i++){
			if(left){
				l0 += p[i*w-1];
				l1 += p[(4+i)*w-1];
			}
			if(above){
				t0 += top[i];
				t1 += top[4+i];
			}
		}
		if(above && left){
			fill(p, w, 4, l0+t0+4 >> 3);
			fill(p+4, w, 4, t1+2 >> 2);
			fill(p+4*w, w, 4, l1+2 >> 2);
			fill(p+4*w+4, w, 4, l1+t1+4 >> 3);
		}else if(above){
			fill(p, w, 4, t0+2 >> 2);
			fill(p+4, w, 4, t1+2 >> 2);
			fill(p+4*w, w, 4, t0+2 >> 2);
			fill(p+4*w+4, w, 4, t1+2 >> 2);
		}else if(left){
			fill(p, w, 4, l0+2 >> 2);
			fill(p+4, w, 4, l0+2 >> 2);
			fill(p+4*w, w, 4, l1+2 >> 2);
			fill(p+4*w+4, w, 4, l1+2 >> 2);
		}else
			fill(p, w, 8, 128);
		break;
	case 1:
		for(i = 0; i < 8; i++)
			memset(p+i*w, p[i*w-1], 8);
		break;
	case 2:
		for(i = 0; i < 8; i++)
			memmove(p+i*w, top, 8);
		break;
	case 3:
		plane(p, w, 8, top);
		break;
	}
}

static uchar	blkx[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
static uchar	blky[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
static uchar	rightdone[4] = {0, 5, 7, 5};	/* rows: bits of the blocks whose right above is there */

static void
intra(Dec *d, uchar *p, uchar *line, int above, int left, int right, int corner)
{
	int i, j, k, w, n, x, y, a, l, r, c;
	uchar buf[8+1+16], *e, *q, *t;
	Mb *m;

	m = d->m;
	w = d->w;
	if(m->type & Mi16){
		switch(d->i16mode){
		case 0:
			for(i = 0; i < 16; i++)
				memmove(p+i*w, line, 16);
			break;
		case 1:
			for(i = 0; i < 16; i++)
				memset(p+i*w, p[i*w-1], 16);
			break;
		case 2:
			k = 0;
			for(i = 0; i < 16; i++){
				if(above)
					k += line[i];
				if(left)
					k += p[i*w-1];
			}
			if(above && left)
				k = k+16 >> 5;
			else if(above || left)
				k = k+8 >> 4;
			else
				k = 128;
			fill(p, w, 16, k);
			break;
		case 3:
			plane(p, w, 16, line);
			break;
		}
		return;
	}
	n = m->type & Mi8 ? 8 : 4;
	e = buf+8;
	for(i = 0; i < 16; i += n == 8 ? 4 : 1){
		x = blkx[i];
		y = blky[i];
		q = p + y*4*w + x*4;
		t = y > 0 ? q-w : line + x*4;
		a = y > 0 || above;
		l = x > 0 || left;
		if(y > 0)
			c = x > 0 || left;
		else
			c = x > 0 ? above : corner;
		if(n == 8)
			r = y > 0 ? x == 0 : x == 0 ? above : right;
		else
			r = y > 0 ? rightdone[y]>>x & 1 : x < 3 ? above : right;
		if(a){
			memmove(e+1, t, n);
			if(r)
				memmove(e+1+n, t+n, n);
			else
				memset(e+1+n, t[n-1], n);
		}
		if(l)
			for(j = 0; j < n; j++)
				e[-1-j] = q[j*w-1];
		if(c)
			e[0] = y > 0 ? q[-w-1] : t[-1];
		if(n == 8)
			smooth(e, a, l, c);
		predblock(q, w, n, m->mode[y*4+x], e, a, l);
		if(n == 8){
			if(m->cbp & 1<<(i>>2))
				idct8(q, w, d->coef+i*16);
		}else if(m->nz[y*4+x])
			idct4(q, w, d->coef+(y*4+x)*16);
	}
}

/*
 * Inter prediction
 */

/* w by h pixels at s and fx, fy quarters further */
static void
luma(uchar *d, int dw, uchar *s, int sw, int fx, int fy, int w, int h)
{
	uchar t[16*16];
	short q[21*16];

	if(fx == 0 && fy == 0){
		copy(d, dw, s, sw, w, h);
		return;
	}
	if(fy == 0){
		half(d, dw, s, sw, w, h, 1);
		if(fx != 2)
			average(d, dw, s+(fx>>1), sw, w, h);
		return;
	}
	if(fx == 0){
		half(d, dw, s, sw, w, h, sw);
		if(fy != 2)
			average(d, dw, s+(fy>>1)*sw, sw, w, h);
		return;
	}
	if(fx == 2 || fy == 2){
		sixrows(q, s-2*sw, sw, w, h+5);
		sixcols(d, dw, q, w, h);
		if(fy != 2)
			half(t, 16, s+(fy>>1)*sw, sw, w, h, 1);
		else if(fx != 2)
			half(t, 16, s+(fx>>1), sw, w, h, sw);
		else
			return;
	}else{
		half(d, dw, s+(fy>>1)*sw, sw, w, h, 1);
		half(t, 16, s+(fx>>1), sw, w, h, sw);
	}
	average(d, dw, t, 16, w, h);
}

/* w by h pixels at x, y of a plane, some of them beyond its edges */
static void
border(uchar *d, int dw, uchar *p, int pw, int ph, int stride, int x, int y, int w, int h)
{
	int i, j, k;
	uchar *s;

	for(j = 0; j < h; j++){
		k = y+j;
		if(k < 0)
			k = 0;
		if(k >= ph)
			k = ph-1;
		s = p + k*stride;
		for(i = 0; i < w; i++){
			k = x+i;
			if(k < 0)
				k = 0;
			if(k >= pw)
				k = pw-1;
			d[i] = s[k];
		}
		d += dw;
	}
}

/* explicit or implicit weights: the prediction in d, or in d and s */
static void
weigh1(uchar *d, int dw, int w, int h, int log, int wt, int o)
{
	int x, v, r;

	r = log > 0 ? 1<<log-1 : 0;
	for(; h > 0; h--){
		for(x = 0; x < w; x++){
			v = ((int)(d[x]*wt) + r >> log) + o;
			d[x] = clip(v);
		}
		d += dw;
	}
}

static void
weigh2(uchar *d, int dw, uchar *s, int sw, int w, int h, int log, int w0, int w1, int o)
{
	int x, v, r;

	r = 1<<log;
	for(; h > 0; h--){
		for(x = 0; x < w; x++){
			v = ((int)(d[x]*w0 + s[x]*w1) + r >> log+1) + o;
			d[x] = clip(v);
		}
		d += dw;
		s += sw;
	}
}

/* the block at x, y in the macroblock, in 4x4s, whose motion is one */
void
inter(Dec *d, int x, int y, int w, int h)
{
	uchar *p[3], *o, buf[21*24], t[16*16], *s;
	Mot *m;
	Frame *f;
	Avcslice *sl;
	int l, i, k, b8, r[2], px, py, mx, my, n, sw, tw, log, w0, w1, o0;

	m = d->mot;
	k = y*4+x;
	b8 = (y&2) + (x>>1);
	i = d->x*16 + x*4;
	n = d->y*16 + y*4;
	p[0] = d->cur->p[0] + n*d->w + i;
	p[1] = d->cur->p[1] + n/2*d->cw + i/2;
	p[2] = d->cur->p[2] + n/2*d->cw + i/2;
	w *= 4;
	h *= 4;
	sl = d->s;
	n = 0;
	for(l = 0; l < 2; l++){
		r[l] = m->ref[l][b8];
		if(r[l] < 0)
			continue;
		f = &d->frame[m->surf[l][b8]];
		mx = m->mv[l][k][0];
		my = m->mv[l][k][1];
		px = d->x*16 + x*4 + (mx>>2);
		py = d->y*16 + y*4 + (my>>2);
		/* far outside it is all the edge */
		if(px < -40)
			px = -40;
		if(px > d->mbw*16+20)
			px = d->mbw*16+20;
		if(py < -40)
			py = -40;
		if(py > d->mbh*16+20)
			py = d->mbh*16+20;
		for(i = 0; i < (d->pic.grey ? 1 : 3); i++){
			if(n == 0){
				o = p[i];
				tw = i == 0 ? d->w : d->cw;
			}else{
				o = t;
				tw = 16;
			}
			if(i == 0){
				if(px < 2 || py < 2 || px+w+3 > d->mbw*16 || py+h+3 > d->mbh*16){
					border(buf, 24, f->p[0], d->mbw*16, d->mbh*16, d->w, px-2, py-2, w+5, h+5);
					s = buf+2*24+2;
					sw = 24;
				}else{
					s = f->p[0] + py*d->w + px;
					sw = d->w;
				}
				luma(o, tw, s, sw, mx&3, my&3, w, h);
			}else{
				if(px < 0 || py < 0 || (px>>1)+w/2+1 > d->mbw*8 || (py>>1)+h/2+1 > d->mbh*8){
					border(buf, 24, f->p[i], d->mbw*8, d->mbh*8, d->cw,
						(d->x*16+x*4)*4+mx >> 3, (d->y*16+y*4)*4+my >> 3, w/2+1, h/2+1);
					s = buf;
					sw = 24;
				}else{
					s = f->p[i] + (py>>1)*d->cw + (px>>1);
					sw = d->cw;
				}
				if((mx|my) & 7)
					blend(o, tw, s, sw, mx&7, my&7, w/2, h/2);
				else
					copy(o, tw, s, sw, w/2, h/2);
			}
			if(n == 0)
				continue;

			/* the second prediction joins the first */
			tw = i == 0 ? d->w : d->cw;
			o0 = 0;
			if(d->pic.wbipred == 1){
				log = i == 0 ? sl->lumadenom : sl->chromadenom;
				w0 = sl->weight[0][r[0]][i*2];
				w1 = sl->weight[1][r[1]][i*2];
				o0 = sl->weight[0][r[0]][i*2+1] + sl->weight[1][r[1]][i*2+1] + 1 >> 1;
			}else if(d->pic.wbipred == 2){
				log = 5;
				w1 = d->impl[r[0]][r[1]];
				w0 = 64-w1;
			}else{
				average(p[i], tw, t, 16, i ? w/2 : w, i ? h/2 : h);
				continue;
			}
			if(w0 == 1<<log && w1 == 1<<log && o0 == 0)
				average(p[i], tw, t, 16, i ? w/2 : w, i ? h/2 : h);
			else
				weigh2(p[i], tw, t, 16, i ? w/2 : w, i ? h/2 : h, log, w0, w1, o0);
		}
		n++;
	}
	if(n == 1 && (sl->type == AvcP ? d->pic.wpred : d->pic.wbipred == 1)){
		l = r[0] < 0;
		for(i = 0; i < (d->pic.grey ? 1 : 3); i++){
			log = i == 0 ? sl->lumadenom : sl->chromadenom;
			w0 = sl->weight[l][r[l]][i*2];
			o0 = sl->weight[l][r[l]][i*2+1];
			if(w0 != 1<<log || o0 != 0)
				weigh1(p[i], i ? d->cw : d->w, i ? w/2 : w, i ? h/2 : h, log, w0, o0);
		}
	}
}

/* a macroblock's motion, in blocks as large as have the same */
static int
same(Mot *m, int x, int y, int w, int h)
{
	int l, i, j, k, k0, b, b0;

	k0 = y*4+x;
	b0 = (y&2) + (x>>1);
	for(l = 0; l < 2; l++)
		for(j = y; j < y+h; j++)
			for(i = x; i < x+w; i++){
				k = j*4+i;
				b = (j&2) + (i>>1);
				if(m->ref[l][b] != m->ref[l][b0]
				|| m->mv[l][k][0] != m->mv[l][k0][0] || m->mv[l][k][1] != m->mv[l][k0][1])
					return 0;
			}
	return 1;
}

static void
interblocks(Dec *d, int x, int y, int w, int h)
{
	if(w*h == 1 || same(d->mot, x, y, w, h)){
		inter(d, x, y, w, h);
		return;
	}
	if(w == h && w > 1){
		if(same(d->mot, x, y, w, h/2) && same(d->mot, x, y+h/2, w, h/2)){
			inter(d, x, y, w, h/2);
			inter(d, x, y+h/2, w, h/2);
			return;
		}
		if(same(d->mot, x, y, w/2, h) && same(d->mot, x+w/2, y, w/2, h)){
			inter(d, x, y, w/2, h);
			inter(d, x+w/2, y, w/2, h);
			return;
		}
	}
	interblocks(d, x, y, w/2, h/2);
	interblocks(d, x+w/2, y, w/2, h/2);
	interblocks(d, x, y+h/2, w/2, h/2);
	interblocks(d, x+w/2, y+h/2, w/2, h/2);
}

static int
usable(Dec *d, Mb *m)
{
	return m != nil && (!d->pic.constrintra || m->type & Mintra);
}

void
recon(Dec *d)
{
	Mb *m;
	uchar *p[3], *q;
	short *c;
	int i, j, k, a, l, n;

	m = d->m;
	p[0] = d->cur->p[0] + d->y*16*d->w + d->x*16;
	p[1] = d->cur->p[1] + d->y*8*d->cw + d->x*8;
	p[2] = d->cur->p[2] + d->y*8*d->cw + d->x*8;
	if(m->type & Mpcm){
		c = d->coef;
		for(k = 0; k < (d->pic.grey ? 1 : 3); k++){
			n = k == 0 ? 16 : 8;
			for(j = 0; j < n; j++){
				q = p[k] + j*(k == 0 ? d->w : d->cw);
				for(i = 0; i < n; i++)
					q[i] = *c++;
			}
		}
		memset(d->coef, 0, sizeof d->coef);
		return;
	}
	if(m->type & Mintra){
		a = usable(d, d->B);
		l = usable(d, d->A);
		intra(d, p[0], d->line[0]+d->x*16, a, l, usable(d, d->C), usable(d, d->D));
		if(!d->pic.grey)
			for(k = 1; k < 3; k++)
				intrachroma(d, p[k], d->line[k]+d->x*8, a, l);
	}else if(m->still = same(d->mot, 0, 0, 4, 4))
		inter(d, 0, 0, 4, 4);
	else
		interblocks(d, 0, 0, 4, 4);

	if((m->type & (Mi4|Mi8)) == 0 && (m->cbp & 15 || m->dc & 1)){
		if(m->type & Mt8){
			for(i = 0; i < 4; i++)
				if(m->cbp & 1<<i)
					idct8(p[0] + (i&2)*4*d->w + (i&1)*8, d->w, d->coef+i*64);
		}else
			for(i = 0; i < 16; i++){
				c = d->coef+i*16;
				if(m->nz[i])
					idct4(p[0] + (i>>2)*4*d->w + (i&3)*4, d->w, c);
				else if(c[0])
					idctdc(p[0] + (i>>2)*4*d->w + (i&3)*4, d->w, c);
			}
	}
	if(m->cbp>>4)
		for(k = 1; k < 3; k++)
			for(i = 0; i < 4; i++){
				c = d->coef + 192+64*k + i*16;
				q = p[k] + (i&2)*2*d->cw + (i&1)*4;
				if(m->nz[12+4*k+i])
					idct4(q, d->cw, c);
				else if(c[0])
					idctdc(q, d->cw, c);
			}
}

/* row y is decoded: keep its last line for the next, and let it be filtered */
void
reconrow(Dec *d, int y)
{
	memmove(d->line[0], d->cur->p[0] + (y*16+15)*d->w, d->mbw*16);
	if(!d->pic.grey){
		memmove(d->line[1], d->cur->p[1] + (y*8+7)*d->cw, d->mbw*8);
		memmove(d->line[2], d->cur->p[2] + (y*8+7)*d->cw, d->mbw*8);
	}
	semrelease(&d->ready, y+1 - d->nready);
	d->nready = y+1;
}
