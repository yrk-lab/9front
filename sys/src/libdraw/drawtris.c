#include <u.h>
#include <libc.h>
#include <draw.h>

static uchar*
putl(uchar *p, u32int v)
{
	*p++ = v;
	*p++ = v>>8;
	*p++ = v>>16;
	*p++ = v>>24;
	return p;
}

/* v as a row of a vertex buffer; returns where the next goes */
uchar*
putvertex(uchar *p, Vertex *v)
{
	p = putl(p, v->xy.x);
	p = putl(p, v->xy.y);
	p = putl(p, v->z);
	p = putl(p, v->q);
	p = putl(p, v->uv.x);
	p = putl(p, v->uv.y);
	return putl(p, v->c);
}

/*
 * Triangles from buffers ('G'): the n vertices that the indices of
 * ibuf from first on name, plus base; without ibuf, those of vbuf
 * from base+first on. Without a program, vertices are putvertex's.
 */
int
drawtris(Image *dst, Image *zbuf, Image *prog, ulong mode, Image *vbuf, Image *ibuf, ulong base, ulong first, ulong n, Drawsrc *src, int nsrc, Drawop op)
{
	Display *d;
	uchar a[8*8], *p;
	int i, rc;

	if(nsrc < 0 || nsrc > sizeof a/8){
		werrstr("bad source count");
		return -1;
	}
	p = a;
	for(i=0; i<nsrc; i++){
		p = putl(p, src[i].i->id);
		p = putl(p, src[i].how);
	}
	d = dst->display;
	_lockdisplay(d);
	rc = drawcmd(d, "Oblllllllllb<", op, 'G', dst->id, zbuf ? zbuf->id : 0, prog ? prog->id : 0,
		mode, vbuf ? vbuf->id : 0, ibuf ? ibuf->id : 0, base, first, n, nsrc, p-a, a);
	_unlockdisplay(d);
	return rc;
}
