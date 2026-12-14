#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/*
 * mklogo [-h height] [bunny [subfont]] >logo
 *
 * riva's backdrop mark, a GREY8 alpha mask: Glenda's silhouette,
 * traced from the bunny (what the background around her does not
 * reach), and the word Plan 9 in Lucida Sans.  There is no outline
 * Lucida here, so the word comes from its biggest bitmap, scaled up
 * smoothly; it is softer than the printed one.
 */

typedef struct Gray Gray;
struct Gray
{
	int	w;
	int	h;
	uchar	*p;	/* coverage, 0 to 255 */
};

int	height = 300;

void
usage(void)
{
	fprint(2, "usage: mklogo [-h height] [bunny [subfont]]\n");
	exits("usage");
}

Gray
grayalloc(int w, int h)
{
	Gray g;

	g.w = w;
	g.h = h;
	g.p = mallocz(w*h, 1);
	if(g.p == nil)
		sysfatal("malloc: %r");
	return g;
}

/* the pixels of m as RGB24, 3 bytes a pixel, b g r */
uchar*
rgb(Memimage *m)
{
	Memimage *c;
	uchar *b;
	int n;

	c = allocmemimage(m->r, RGB24);
	if(c == nil)
		sysfatal("allocmemimage: %r");
	memimagedraw(c, c->r, m, m->r.min, nil, ZP, S);
	n = Dx(m->r)*Dy(m->r)*3;
	b = malloc(n);
	if(b == nil)
		sysfatal("malloc: %r");
	unloadmemimage(c, c->r, b, n);
	freememimage(c);
	return b;
}

int
near(uchar *a, uchar *b)
{
	return abs(a[0]-b[0]) + abs(a[1]-b[1]) + abs(a[2]-b[2]) < 60;
}

/*
 * fill from i the pixels with out[] == from, setting them to to;
 * q has room for every pixel; the count filled
 */
int
fill(uchar *out, int w, int h, int i, int from, int to, int *q)
{
	int nq, n, k, x, y;

	nq = 0;
	q[nq++] = i;
	out[i] = to;
	n = 0;
	while(nq > 0){
		i = q[--nq];
		n++;
		x = i%w;
		y = i/w;
		for(k=0; k<4; k++){
			switch(k){
			case 0: if(x == 0) continue; i = y*w+x-1; break;
			case 1: if(x == w-1) continue; i = y*w+x+1; break;
			case 2: if(y == 0) continue; i = (y-1)*w+x; break;
			default: if(y == h-1) continue; i = (y+1)*w+x; break;
			}
			if(out[i] == from){
				out[i] = to;
				q[nq++] = i;
			}
		}
	}
	return n;
}

/* of the parts not out, keep the biggest: Glenda, not the words under her */
void
keepbiggest(uchar *out, int w, int h, int *q)
{
	int i, n, best, besti;

	best = 0;
	besti = -1;
	for(i=0; i<w*h; i++)
		if(out[i] == 0){
			n = fill(out, w, h, i, 0, 2, q);
			if(n > best){
				best = n;
				besti = i;
			}
		}
	if(besti < 0)
		return;
	fill(out, w, h, besti, 2, 0, q);
	for(i=0; i<w*h; i++)
		if(out[i] == 2)
			out[i] = 1;
}

/* glenda: what the background colour, flooding in from the edge, does not reach */
Gray
silhouette(char *file)
{
	Memimage *m;
	uchar *b, *out;
	int fd, w, h, x, y, i, n, *q, nq, x0, y0, x1, y1;
	Gray g;

	fd = open(file, OREAD);
	if(fd < 0)
		sysfatal("open %s: %r", file);
	m = readmemimage(fd);
	if(m == nil)
		sysfatal("readmemimage %s: %r", file);
	close(fd);
	w = Dx(m->r);
	h = Dy(m->r);
	b = rgb(m);
	out = mallocz(w*h, 1);
	q = malloc(w*h*sizeof(int));
	if(out == nil || q == nil)
		sysfatal("malloc: %r");
	nq = 0;
	for(i=0; i<w*h; i++){
		x = i%w;
		y = i/w;
		if((x == 0 || y == 0 || x == w-1 || y == h-1) && near(b+3*i, b)){
			out[i] = 1;
			q[nq++] = i;
		}
	}
	while(nq > 0){
		i = q[--nq];
		x = i%w;
		y = i/w;
		for(n=0; n<4; n++){
			switch(n){
			case 0: if(x == 0) continue; i = y*w+x-1; break;
			case 1: if(x == w-1) continue; i = y*w+x+1; break;
			case 2: if(y == 0) continue; i = (y-1)*w+x; break;
			default: if(y == h-1) continue; i = (y+1)*w+x; break;
			}
			if(!out[i] && near(b+3*i, b)){
				out[i] = 1;
				q[nq++] = i;
			}
		}
	}
	keepbiggest(out, w, h, q);
	x0 = w; y0 = h; x1 = y1 = 0;
	for(i=0; i<w*h; i++)
		if(!out[i]){
			x = i%w;
			y = i/w;
			if(x < x0) x0 = x;
			if(y < y0) y0 = y;
			if(x >= x1) x1 = x+1;
			if(y >= y1) y1 = y+1;
		}
	if(x0 >= x1)
		sysfatal("%s: no glenda", file);
	g = grayalloc(x1-x0, y1-y0);
	for(y=y0; y<y1; y++)
		for(x=x0; x<x1; x++)
			g.p[(y-y0)*g.w + x-x0] = out[y*w+x]? 0 : 255;
	free(b);
	free(out);
	free(q);
	freememimage(m);
	return g;
}

/* the word in the subfont, cut to its ink */
Gray
word(char *file, char *s)
{
	Memsubfont *f;
	Memimage *m;
	Point p;
	uchar *b;
	int x, y, x0, y0, x1, y1, w, h;
	Gray g;

	f = openmemsubfont(file, 0);
	if(f == nil)
		sysfatal("openmemsubfont %s: %r", file);
	p = memsubfontwidth(f, s);
	w = p.x;
	h = f->height;
	m = allocmemimage(Rect(0, 0, w, h), GREY8);
	if(m == nil)
		sysfatal("allocmemimage: %r");
	memfillcolor(m, DBlack);
	memimagestring(m, ZP, memwhite, ZP, f, s);
	b = malloc(w*h);
	if(b == nil)
		sysfatal("malloc: %r");
	unloadmemimage(m, m->r, b, w*h);
	x0 = w; y0 = h; x1 = y1 = 0;
	for(y=0; y<h; y++)
		for(x=0; x<w; x++)
			if(b[y*w+x]){
				if(x < x0) x0 = x;
				if(y < y0) y0 = y;
				if(x >= x1) x1 = x+1;
				if(y >= y1) y1 = y+1;
			}
	if(x0 >= x1)
		sysfatal("%s: no ink", file);
	g = grayalloc(x1-x0, y1-y0);
	for(y=y0; y<y1; y++)
		for(x=x0; x<x1; x++)
			g.p[(y-y0)*g.w + x-x0] = b[y*w+x];
	free(b);
	freememimage(m);
	return g;
}

/* the widest run of blank columns in g: the space between words */
int
blankrun(Gray g)
{
	int x, y, n, best;

	n = best = 0;
	for(x=0; x<g.w; x++){
		for(y=0; y<g.h; y++)
			if(g.p[y*g.w + x] >= 64)
				break;
		if(y < g.h)
			n = 0;
		else if(++n > best)
			best = n;
	}
	return best;
}

/* g at (x, y), between its pixels, 0 outside */
double
at(Gray g, double x, double y)
{
	int i, j, ix, iy;
	double fx, fy, v, p;

	x -= 0.5;
	y -= 0.5;
	ix = floor(x);
	iy = floor(y);
	fx = x - ix;
	fy = y - iy;
	v = 0;
	for(j=0; j<2; j++)
		for(i=0; i<2; i++){
			if(ix+i < 0 || iy+j < 0 || ix+i >= g.w || iy+j >= g.h)
				continue;
			p = g.p[(iy+j)*g.w + ix+i];
			v += p * (i? fx : 1-fx) * (j? fy : 1-fy);
		}
	return v;
}

/* put s scaled to height h at (ox, oy) of d, keeping the brighter */
void
place(Gray d, Gray s, int ox, int oy, int h)
{
	int x, y, i, j, w, v;
	double k, sum;

	k = (double)s.h / h;
	w = s.w * h / s.h;
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			if(ox+x < 0 || oy+y < 0 || ox+x >= d.w || oy+y >= d.h)
				continue;
			sum = 0;
			for(j=0; j<4; j++)
				for(i=0; i<4; i++)
					sum += at(s, (x+(i+0.5)/4)*k, (y+(j+0.5)/4)*k);
			v = sum/16 + 0.5;
			if(v > d.p[(oy+y)*d.w + ox+x])
				d.p[(oy+y)*d.w + ox+x] = v;
		}
}

void
main(int argc, char *argv[])
{
	char *bunny, *font;
	Gray g, t, d;
	Memimage *m;
	int gh, gw, th, tw, tx, gap, half;

	bunny = "/lib/bunny.bit";
	font = "/lib/font/bit/lucidasans/lsr.24";
	ARGBEGIN{
	case 'h':
		height = atoi(EARGF(usage()));
		break;
	default:
		usage();
	}ARGEND
	if(argc > 0)
		bunny = argv[0];
	if(argc > 1)
		font = argv[1];
	if(argc > 2 || height < 16)
		usage();
	memimageinit();
	/*
	 * as the design has it: the word under Glenda, its capitals
	 * 0.19 of her height, its centre 0.12 of it to the right of
	 * hers; between her feet and the word as much space as between
	 * Plan and 9; the image is centred on Glenda, so whoever
	 * centres it centres her
	 */
	g = silhouette(bunny);
	t = word(font, "Plan 9");
	th = height * 19/119;
	gap = (blankrun(t) * th + t.h-1) / t.h;
	gh = (height - gap) * 100/119;
	th = gh * 19/100;
	gw = g.w * gh / g.h;
	tw = t.w * th / t.h;
	tx = gh * 12/100 - tw/2;	/* from Glenda's centre */
	half = gw/2;
	if(tx+tw > half)
		half = tx+tw;
	if(-tx > half)
		half = -tx;
	d = grayalloc(2*half, gh + gap + th);
	place(d, g, half - gw/2, 0, gh);
	place(d, t, half + tx, gh + gap, th);
	m = allocmemimage(Rect(0, 0, d.w, d.h), GREY8);
	if(m == nil)
		sysfatal("allocmemimage: %r");
	loadmemimage(m, m->r, d.p, d.w*d.h);
	if(writememimage(1, m) < 0)
		sysfatal("writememimage: %r");
	exits(nil);
}
