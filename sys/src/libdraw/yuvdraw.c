#include <u.h>
#include <libc.h>
#include <draw.h>

/*
 * A video picture as two triangles, drawn by builtin/yuv ('G'). The
 * server has faster code for a rectangle whose program's args are
 * exactly these matrices, by Yfull and Ybt709 in units of 1/8192.
 */
static struct
{
	int	y0;
	int	y;
	int	rv;
	int	gu;
	int	gv;
	int	bu;
} matrices[] = {
	{16,	9539,	13075,	-3209,	-6660,	16525},
	{16,	9539,	14686,	-1747,	-4366,	17305},
	{0,	8192,	11485,	-2819,	-5850,	14516},
	{0,	8192,	12901,	-1535,	-3835,	15201},
};

/* y*(Y-y0) + u*(Cb-128) + v*(Cr-128) */
static void
row(float *a, int y0, int y, int u, int v)
{
	a[0] = y/8192.0;
	a[1] = u/8192.0;
	a[2] = v/8192.0;
	a[3] = -(y0*y + 128*(u+v))/8192.0;
}

/* a program with the matrix that flags ask for, or nil */
static Image*
yuvprog(Display *d, int flags)
{
	Image *p;
	float a[12];
	int k;

	if((flags&~Yflagmask) != 0)
		return nil;
	k = (flags&Ybt709 ? 1 : 0) + (flags&Yfull ? 2 : 0);
	if(d->yuvprog[k] == nil){
		p = namedimage(d, "builtin/yuv");
		if(p == nil)
			return nil;
		row(a, matrices[k].y0, matrices[k].y, 0, matrices[k].rv);
		row(a+4, matrices[k].y0, matrices[k].y, matrices[k].gu, matrices[k].gv);
		row(a+8, matrices[k].y0, matrices[k].y, matrices[k].bu, 0);
		progargs(p, 0, a, nelem(a));
		d->yuvprog[k] = p;
	}
	return d->yuvprog[k];
}

void
yuvdrawop(Image *dst, Rectangle r, Image *y, Image *u, Image *v, Rectangle sr, int flags, Drawop op)
{
	Display *d;
	Image *b, *prog;
	Drawsrc s[3];
	Vertex t;
	uchar a[6*Vertexsize], *p;
	int i, k, n;

	d = dst->display;
	prog = yuvprog(d, flags);
	n = 0;
	b = nil;
	if(r.min.x < r.max.x && r.min.y < r.max.y){
		if(sr.min.x >= sr.max.x || sr.min.y >= sr.max.y)
			prog = nil;
		n = 6;
		t.z = 0;
		t.q = 1;
		t.c = ~0;
		p = a;
		for(i=0; i<n; i++){
			k = "\0\1\2\2\1\3"[i];
			t.xy.x = (k&1 ? r.max.x : r.min.x)*16;
			t.xy.y = (k&2 ? r.max.y : r.min.y)*16;
			t.uv.x = k&1 ? sr.max.x : sr.min.x;
			t.uv.y = k&2 ? sr.max.y : sr.min.y;
			p = putvertex(p, &t);
		}
		b = allocimage(d, Rect(0, 0, Vertexsize, n), BUF8, 0, DNofill);
		if(b == nil)
			return;
		loadimage(b, b->r, a, sizeof a);
	}
	s[0].i = y;
	s[1].i = u;
	s[2].i = v;
	for(i=0; i<3; i++)
		s[i].how = Gclampu|Gclampv | flags&Gsmooth;
	/* with no program the server refuses three sources: the next flush fails */
	drawtris(dst, nil, prog, 0, b, nil, 0, 0, n, s, 3, op);
	freeimage(b);
}

void
yuvdraw(Image *dst, Rectangle r, Image *y, Image *u, Image *v, Rectangle sr, int flags)
{
	yuvdrawop(dst, r, y, u, v, sr, flags, SoverD);
}
