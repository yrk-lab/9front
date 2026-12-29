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

/* a second u, v, which follow a vertex's c for builtin/mul */
uchar*
putuv(uchar *p, Point uv)
{
	p = putl(p, uv.x);
	return putl(p, uv.y);
}

/*
 * The program in the n bytes at a, in the format of drawprog(6), for
 * drawtris ('B'). Where they come from is the caller's business.
 */
Image*
allocprog(Display *d, uchar *a, int n)
{
	Image *i;
	Rectangle r;
	int rc;

	if(n <= 0 || n%4 != 0){
		werrstr("bad program: not a whole number of words");
		return nil;
	}
	r = Rect(0, 0, 4, n/4);
	i = allocimage(d, r, BUF8, 0, DNofill);
	if(i == nil)
		return nil;
	if(loadimage(i, r, a, n) == n){
		_lockdisplay(d);
		/* what is refused must be this */
		_flushimage(d);
		rc = drawcmd(d, "bl", 'B', i->id);
		if(rc >= 0)
			rc = _flushimage(d);
		_unlockdisplay(d);
		if(rc >= 0)
			return i;
	}
	freeimage(i);
	return nil;
}

/*
 * Set n of a program's args, from number first on ('U'). They hold
 * for the drawtris calls after it, until they are set again.
 */
int
progargs(Image *prog, int first, float *arg, int n)
{
	Display *d;
	uchar *a, *p;
	u32int v;
	int i, rc;

	if(n < 0 || n > 4096){
		werrstr("bad program args");
		return -1;
	}
	a = malloc(4*n+1);
	if(a == nil)
		return -1;
	p = a;
	for(i=0; i<n; i++){
		memmove(&v, &arg[i], sizeof v);
		p = putl(p, v);
	}
	d = prog->display;
	_lockdisplay(d);
	rc = drawcmd(d, "blll<", 'U', prog->id, first, n, 4*n, a);
	_unlockdisplay(d);
	free(a);
	return rc;
}

static uchar*
putstencil(uchar *p, Stencil *s)
{
	*p++ = s->ref;
	*p++ = s->rmask;
	*p++ = s->wmask;
	*p++ = 0;
	*p++ = s->front.func;
	*p++ = s->front.fail;
	*p++ = s->front.zfail;
	*p++ = s->front.pass;
	*p++ = s->back.func;
	*p++ = s->back.fail;
	*p++ = s->back.zfail;
	*p++ = s->back.pass;
	return p;
}

/*
 * Triangles from buffers ('G'): the n vertices that the indices of
 * ibuf from first on name, plus base; without ibuf, those of vbuf
 * from base+first on. Without a program, vertices are putvertex's;
 * prog is one that namedimage found, or nil. St, if not nil, tests and
 * changes zbuf's stencil.
 */
int
stenciltris(Image *dst, Image *zbuf, Image *prog, ulong mode, Stencil *st, Image *vbuf, Image *ibuf, ulong base, ulong first, ulong n, Drawsrc *src, int nsrc, Drawop op)
{
	Display *d;
	uchar a[255*8+Stencilsize], *p;	/* as many as the message can count */
	int i, rc;

	if(nsrc < 0 || nsrc > 255){
		werrstr("bad source count");
		return -1;
	}
	p = a;
	for(i=0; i<nsrc; i++){
		p = putl(p, src[i].i->id);
		p = putl(p, src[i].how);
	}
	if(st != nil){
		mode |= Gstencil;
		p = putstencil(p, st);
	}
	d = dst->display;
	_lockdisplay(d);
	rc = drawcmd(d, "Oblllllllllb<", op, 'G', dst->id, zbuf ? zbuf->id : 0, prog ? prog->id : 0,
		mode, vbuf ? vbuf->id : 0, ibuf ? ibuf->id : 0, base, first, n, nsrc, p-a, a);
	_unlockdisplay(d);
	return rc;
}

int
drawtris(Image *dst, Image *zbuf, Image *prog, ulong mode, Image *vbuf, Image *ibuf, ulong base, ulong first, ulong n, Drawsrc *src, int nsrc, Drawop op)
{
	return stenciltris(dst, zbuf, prog, mode, nil, vbuf, ibuf, base, first, n, src, nsrc, op);
}
