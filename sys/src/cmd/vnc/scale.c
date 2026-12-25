#include "vnc.h"
#include "vncv.h"

/*
 * scale part of the frame buffer to the window.
 * going down, a pixel is the average of those it covers;
 * going up, it is interpolated between the nearest two.
 */

typedef struct Tap Tap;
struct Tap {
	int	s;	/* first source pixel */
	int	n;	/* how many */
	int	*w;	/* their weights, of 256 */
};

static	Tap	*xtap, *ytap;
static	Point	from, to;

static Tap*
mktap(Tap *old, int ns, int nd)
{
	int i, j, m, *w, sum, prev;
	vlong a, b, e;
	Tap *t;

	free(old);
	m = ns/nd + 2;
	t = malloc(nd*sizeof(Tap) + nd*m*sizeof(int));
	if(t == nil)
		sysfatal("malloc: %r");
	w = (int*)(t + nd);
	for(i = 0; i < nd; i++, w += m){
		t[i].w = w;
		if(ns >= nd){
			/* in units of 1/nd source pixels */
			a = (vlong)i*ns;
			b = a + ns;
			t[i].s = a/nd;
			prev = 0;
			for(j = 0; prev < 256; j++){
				e = (vlong)(t[i].s+j+1)*nd;
				if(e > b)
					e = b;
				sum = (e-a)*256/ns;
				w[j] = sum - prev;
				prev = sum;
			}
			t[i].n = j;
		}else{
			/* in units of 1/(2*nd), from the first pixel's centre */
			a = (vlong)(2*i+1)*ns - nd;
			if(a < 0)
				a = 0;
			t[i].s = a/(2*nd);
			w[1] = a%(2*nd)*256/(2*nd);
			w[0] = 256 - w[1];
			t[i].n = 2;
			if(t[i].s >= ns-1){
				t[i].s = ns-1;
				w[0] = 256;
				t[i].n = 1;
			}
		}
	}
	return t;
}

/* scale frame buffers of size s to d */
void
setscale(Point s, Point d)
{
	if(eqpt(s, from) && eqpt(d, to))
		return;
	from = s;
	to = d;
	xtap = mktap(xtap, s.x, d.x);
	ytap = mktap(ytap, s.y, d.y);
}

/* what r in the frame buffer changes in the window */
Rectangle
scalerect(Rectangle r)
{
	Point m;

	/* interpolation reaches half a source pixel outside r */
	m = Pt(to.x/(2*from.x) + 1, to.y/(2*from.y) + 1);
	r.min.x = (vlong)r.min.x*to.x/from.x - m.x;
	r.min.y = (vlong)r.min.y*to.y/from.y - m.y;
	r.max.x = ((vlong)r.max.x*to.x + from.x-1)/from.x + m.x;
	r.max.y = ((vlong)r.max.y*to.y + from.y-1)/from.y + m.y;
	if(!rectclip(&r, Rpt(ZP, to)))
		return ZR;
	return r;
}

static void
scalerow(ulong *d, ulong *s, int x, int ex)
{
	int i, w;
	ulong lo, hi, p;
	Tap *t;

	for(; x < ex; x++){
		t = &xtap[x];
		lo = hi = 0x800080;
		for(i = 0; i < t->n; i++){
			p = s[t->s+i];
			w = t->w[i];
			lo += (p & 0xff00ff)*w;
			hi += ((p>>8) & 0xff00ff)*w;
		}
		*d++ = ((lo>>8) & 0xff00ff) | (hi & 0xff00ff00);
	}
}

/*
 * make the pixels of r, a rectangle from scalerect.
 */
void
scale(ulong *dst, Rectangle r)
{
	static ulong *row[2], *lo, *hi;
	static int nrow;
	int i, k, x, y, w, n, have[2];
	ulong *p;
	Tap *t;

	n = Dx(r);
	if(n > nrow){
		nrow = n;
		row[0] = realloc(row[0], n*sizeof(ulong));
		row[1] = realloc(row[1], n*sizeof(ulong));
		lo = realloc(lo, n*sizeof(ulong));
		hi = realloc(hi, n*sizeof(ulong));
		if(row[0] == nil || row[1] == nil || lo == nil || hi == nil)
			sysfatal("realloc: %r");
	}

	/* rows next to each other share at most two source rows */
	have[0] = have[1] = -1;
	for(y = r.min.y; y < r.max.y; y++){
		t = &ytap[y];
		for(x = 0; x < n; x++)
			lo[x] = hi[x] = 0x800080;
		for(i = 0; i < t->n; i++){
			w = t->w[i];
			k = (t->s+i) & 1;
			p = row[k];
			if(have[k] != t->s+i){
				have[k] = t->s+i;
				scalerow(p, (ulong*)fbaddr(Pt(0, t->s+i)), r.min.x, r.max.x);
			}
			for(x = 0; x < n; x++){
				lo[x] += (p[x] & 0xff00ff)*w;
				hi[x] += ((p[x]>>8) & 0xff00ff)*w;
			}
		}
		for(x = 0; x < n; x++)
			*dst++ = ((lo[x]>>8) & 0xff00ff) | (hi[x] & 0xff00ff00);
	}
}
