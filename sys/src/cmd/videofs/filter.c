/*
 * The deblocking filter (8.7), a row of macroblocks at a time
 */
#include <u.h>
#include <libc.h>
#include <avc.h>
#include <h264.h>
#include "dec.h"

/*
 * The strongest filter, for an intra macroblock's sides: across an
 * edge of n pixels, next apart; q's are step apart from p.
 */
static void
strongedge(uchar *p, int step, int next, int n, int alpha, int beta, int luma)
{
	int v, p0, p1, p2, q0, q1, q2, t;

	for(; n > 0; n--, p += next){
		p0 = p[-step];
		q0 = p[0];
		v = p0-q0;
		if(v >= alpha || -v >= alpha)
			continue;
		t = luma && v < (alpha>>2)+2 && -v < (alpha>>2)+2;
		p1 = p[-2*step];
		v = p1-p0;
		if(v >= beta || -v >= beta)
			continue;
		q1 = p[step];
		v = q1-q0;
		if(v >= beta || -v >= beta)
			continue;
		p[-step] = 2*p1 + p0 + q1 + 2 >> 2;
		p[0] = 2*q1 + q0 + p1 + 2 >> 2;
		if(!t)
			continue;
		p2 = p[-3*step];
		q2 = p[2*step];
		v = p2-p0;
		if(v < beta && -v < beta){
			v = p0+q0;
			p[-step] = p2 + 2*p1 + 2*v + q1 + 4 >> 3;
			p[-2*step] = p2 + p1 + v + 2 >> 2;
			p[-3*step] = 2*p[-4*step] + 3*p2 + p1 + v + 4 >> 3;
		}
		v = q2-q0;
		if(v < beta && -v < beta){
			v = p0+q0;
			p[0] = p1 + 2*v + 2*q1 + q2 + 4 >> 3;
			p[step] = v + q1 + q2 + 2 >> 2;
			p[2*step] = 2*p[3*step] + 3*q2 + q1 + v + 4 >> 3;
		}
	}
}

/* whether two vectors are a pixel or more apart */
static int
apart(short *a, short *b)
{
	int v;

	v = a[0]-b[0];
	if(v >= 4 || v <= -4)
		return 1;
	v = a[1]-b[1];
	return v >= 4 || v <= -4;
}

/* whether the motion of block i of m and j of n differs enough to show */
static int
moved(Mot *m, int i, Mot *n, int j)
{
	int a0, a1, b0, b1, k, l;

	k = (i>>2&2) + (i>>1&1);
	l = (j>>2&2) + (j>>1&1);
	a0 = m->surf[0][k];
	a1 = m->surf[1][k];
	b0 = n->surf[0][l];
	b1 = n->surf[1][l];
	if(a0 == b0 && a1 == b1){
		if((a0 == None || !apart(m->mv[0][i], n->mv[0][j]))
		&& (a1 == None || !apart(m->mv[1][i], n->mv[1][j])))
			return 0;
		if(a0 != a1)
			return 1;
	}else if(a0 != b1 || a1 != b0)
		return 1;
	return a0 != None && apart(m->mv[0][i], n->mv[1][j])
		|| a1 != None && apart(m->mv[1][i], n->mv[0][j]);
}

/* a plane's edge: bs is the strength for each quarter of its n pixels */
static void
edge(uchar *p, int step, int next, int n, int qp, Avcslice *s, uchar *bs)
{
	int i, a, b;
	schar tc[4];

	a = qp + 2*s->alpha;
	b = qp + 2*s->beta;
	a = a < 0 ? 0 : a > 51 ? 51 : a;
	b = b < 0 ? 0 : b > 51 ? 51 : b;
	if(alphatab[a] == 0 || betatab[b] == 0)
		return;
	if(bs[0] == 4){
		strongedge(p, step, next, n, alphatab[a], betatab[b], n == 16);
		return;
	}
	for(i = 0; i < 4; i++)
		tc[i] = bs[i] == 0 ? -1 : tc0tab[a][bs[i]-1];
	if(n == 16)
		lumaedge(p, step, next, alphatab[a], betatab[b], tc);
	else
		chromaedge(p, step, next, alphatab[a], betatab[b], tc);
}

static void
filtermb(Dec *d, int x, int y)
{
	uchar bs[4], *p[3];
	Mb *m, *n;
	Mot *v, *u;
	Avcslice *s;
	int i, j, k, a, b, down, step, next;

	m = &d->mbs[y*d->mbw+x];
	if(m->slice == 0)
		return;
	s = &d->slice[m->slice-1];
	if(s->nodeblock == 1)
		return;
	v = &d->cur->mot[y*d->mbw+x];
	p[0] = d->cur->p[0] + y*16*d->w + x*16;
	p[1] = d->cur->p[1] + y*8*d->cw + x*8;
	p[2] = d->cur->p[2] + y*8*d->cw + x*8;
	for(down = 0; down < 2; down++){
		for(k = 0; k < 4; k++){
			if(k > 0 && (m->type & Mt8 && k&1 || m->still && m->coded == 0))
				continue;
			n = m;
			u = v;
			if(k == 0){
				if((down ? y : x) == 0)
					continue;
				i = down ? d->mbw : 1;
				n = m-i;
				u = v-i;
				if(n->slice == 0 || s->nodeblock == 2 && n->slice != m->slice)
					continue;
			}
			if((m->type | n->type) & Mintra)
				memset(bs, k == 0 ? 4 : 3, 4);
			else for(j = 0; j < 4; j++){
				if(down){
					a = k*4+j;
					b = k == 0 ? 12+j : a-4;
				}else{
					a = j*4+k;
					b = k == 0 ? j*4+3 : a-1;
				}
				if((m->coded>>a | n->coded>>b) & 1)
					bs[j] = 2;
				else
					bs[j] = moved(v, a, u, b);
			}
			if(bs[0] == 0 && bs[1] == 0 && bs[2] == 0 && bs[3] == 0)
				continue;
			if(down){
				step = d->w;
				next = 1;
			}else{
				step = 1;
				next = d->w;
			}
			edge(p[0] + k*4*step, step, next, 16, m->qp + n->qp + 1 >> 1, s, bs);
			if(k&1 || d->pic.grey)
				continue;
			if(down)
				step = d->cw;
			else
				next = d->cw;
			for(i = 0; i < 2; i++)
				edge(p[1+i] + k*2*step, step, next, 8, m->qpc[i] + n->qpc[i] + 1 >> 1, s, bs);
		}
	}
}

void
filterrow(Dec *d, int y)
{
	int x;

	for(x = 0; x < d->mbw; x++)
		filtermb(d, x, y);
}
