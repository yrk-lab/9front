#include <u.h>
#include <libc.h>
#include <draw.h>

/*
 * Triangles that are sent anew each time: a vertex buffer that lives
 * for one drawtris. The server keeps it until it has drawn from it.
 */
int
trianglesop(Image *dst, Image *zbuf, Image *src, Point sp, Vertex *v, int n, ulong mode, Drawop op)
{
	Image *b;
	Drawsrc s;
	Vertex t;
	uchar *a, *p;
	int i, rc;

	if(n < 0 || n%3 != 0){
		werrstr("bad vertex count");
		return -1;
	}
	s.i = src;
	s.how = mode & Gsmooth;
	mode &= ~Gsmooth;
	if(n == 0)
		return drawtris(dst, zbuf, nil, mode, nil, nil, 0, 0, 0, &s, 1, op);
	a = malloc(n*Vertexsize);
	if(a == nil)
		return -1;
	p = a;
	for(i=0; i<n; i++){
		t = v[i];
		/* 'G' has no sp */
		t.uv.x += (u32int)sp.x<<16;
		t.uv.y += (u32int)sp.y<<16;
		p = putvertex(p, &t);
	}
	rc = -1;
	b = allocimage(dst->display, Rect(0, 0, Vertexsize, n), BUF8, 0, DNofill);
	if(b != nil){
		if(loadimage(b, b->r, a, p-a) == p-a)
			rc = drawtris(dst, zbuf, nil, mode, b, nil, 0, 0, n, &s, 1, op);
		if(freeimage(b) < 0)
			rc = -1;
	}
	free(a);
	return rc;
}

int
triangles(Image *dst, Image *zbuf, Image *src, Point sp, Vertex *v, int n, ulong mode)
{
	return trianglesop(dst, zbuf, src, sp, v, n, mode, SoverD);
}
