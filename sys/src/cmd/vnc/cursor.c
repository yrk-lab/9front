#include "vnc.h"
#include "vncv.h"
#include <cursor.h>
#include <flate.h>

/*
 * the pointer has the shape of the server's cursor, if the server
 * sends that.  ours has 16x16 pixels, black, white or clear: a
 * bigger one is shrunk to fit.
 */

enum {
	Dim	= 16,
	Maxdim	= 1024,
};

typedef struct Cursor Cursor;

static Cursor dotcursor = {
	{-7, -7},
	{0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00, 
	 0x03, 0xc0,
	 0x07, 0xe0,
	 0x0f, 0xf0, 
	 0x0f, 0xf0,
	 0x0f, 0xf0,
	 0x07, 0xe0,
	 0x03, 0xc0,
	 0x00, 0x00, 
	 0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00, },
	{0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00, 
	 0x00, 0x00,
	 0x03, 0xc0,
	 0x07, 0xe0, 
	 0x07, 0xe0,
	 0x07, 0xe0,
	 0x03, 0xc0,
	 0x00, 0x00,
	 0x00, 0x00, 
	 0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00,
	 0x00, 0x00, }
};

static	int	cursorfd = -1;

static void
setcursor(Cursor *c)
{
	uchar curs[2*4+2*2*Dim];

	BPLONG(curs+0*4, c->offset.x);
	BPLONG(curs+1*4, c->offset.y);
	memmove(curs+2*4, c->clr, 2*2*Dim);
	write(cursorfd, curs, sizeof curs);
}

void
initcursor(void)
{
	char buf[128];

	snprint(buf, sizeof buf, "%s/cursor", display->devdir);
	if((cursorfd = open(buf, OWRITE)) < 0)
		sysfatal("open %s: %r", buf);
	setcursor(&dotcursor);
}

/* brightness of a pixel as the server sends it, 0 to 255 */
static int
bright(Vnc *v, uchar *p)
{
	ulong c;
	int i, r, g, b;

	c = 0;
	for(i = 0; i < vpixb; i++)
		c |= (ulong)p[i] << 8*i;
	r = ((c>>v->red.shift) & v->red.max)*255/v->red.max;
	g = ((c>>v->green.shift) & v->green.max)*255/v->green.max;
	b = ((c>>v->blue.shift) & v->blue.max)*255/v->blue.max;
	return (r*3 + g*6 + b)/10;
}

/*
 * make a cursor of w by h pixels, with its hot spot at hot.
 * a pixel is 0 if it's clear, or 1 (black) to 255 (white).
 */
static void
mkcursor(Cursor *c, uchar *pix, int w, int h, Point hot)
{
	enum { None, Black, White };
	uchar t[Dim+2][Dim+2];
	int x, y, dx, dy, n, nb, area, size, dim, m, line;
	int black, white;
	Rectangle b, s;

	/* the part of it that isn't empty */
	black = white = 0;
	b = Rect(w, h, 0, 0);
	for(y = 0; y < h; y++)
		for(x = 0; x < w; x++)
			if((n = pix[y*w + x]) != 0){
				combinerect(&b, Rect(x, y, x+1, y+1));
				if(n < 128)
					black++;
				else
					white++;
			}
	if(black+white == 0){
		/* hidden.  don't lose the pointer */
		*c = dotcursor;
		return;
	}

	/*
	 * one that is too big loses its outline, and one of a
	 * single colour has none: leave a margin to draw it in
	 */
	size = Dx(b) > Dy(b) ? Dx(b) : Dy(b);
	m = 0;
	dim = Dim;
	if(size > Dim || black == 0 || white == 0){
		m = 1;
		dim = Dim-2;
	}
	if(size < dim)
		size = dim;

	memset(t, None, sizeof t);
	for(dy = 0; dy < dim; dy++)
	for(dx = 0; dx < dim; dx++){
		s.min = Pt(b.min.x + dx*size/dim, b.min.y + dy*size/dim);
		s.max = Pt(b.min.x + ((dx+1)*size+dim-1)/dim, b.min.y + ((dy+1)*size+dim-1)/dim);
		area = Dx(s)*Dy(s);
		if(!rectclip(&s, b))
			continue;
		n = nb = 0;
		for(y = s.min.y; y < s.max.y; y++)
			for(x = s.min.x; x < s.max.x; x++)
				if(pix[y*w + x] != 0){
					n++;
					if(pix[y*w + x] < 128)
						nb++;
				}
		/* less than half will do, to keep thin lines */
		if(n > 0 && 3*n >= area)
			t[dy+m+1][dx+m+1] = 3*nb >= n ? Black : White;
	}

	line = black > 0 ? White : Black;
	memset(c, 0, sizeof *c);
	for(dy = 0; dy < Dim; dy++)
	for(dx = 0; dx < Dim; dx++){
		n = t[dy+1][dx+1];
		if(m && n == None)
			for(y = dy; y <= dy+2; y++)
				for(x = dx; x <= dx+2; x++)
					if(t[y][x] != None && t[y][x] != line)
						n = line;
		if(n != None)
			c->clr[dy*2 + dx/8] |= 0x80>>dx%8;
		if(n == Black)
			c->set[dy*2 + dx/8] |= 0x80>>dx%8;
	}
	c->offset.x = -(hot.x - b.min.x)*dim/size - m;
	c->offset.y = -(hot.y - b.min.y)*dim/size - m;
}

static uchar*
cursorbuf(ulong n)
{
	uchar *p;

	p = malloc(n + 1);	/* may be empty */
	if(p == nil)
		sysfatal("malloc: %r");
	return p;
}

static void
checksize(int w, int h)
{
	if(w < 0 || h < 0 || w > Maxdim || h > Maxdim)
		sysfatal("bad cursor from server: %dx%d", w, h);
}

/*
 * a cursor of r's size, with its hot spot at r.min:
 * the pixels, then a bit for each that says if it's there.
 */
void
docursor(Vnc *v, Rectangle r)
{
	uchar *buf, *mask, *pix;
	int w, h, bpl, x, y, i;
	Cursor c;

	w = Dx(r);
	h = Dy(r);
	checksize(w, h);
	bpl = (w+7)/8;
	buf = cursorbuf(w*h*vpixb + bpl*h);
	mask = buf + w*h*vpixb;
	vncrdbytes(v, buf, w*h*vpixb + bpl*h);
	pix = cursorbuf(w*h);
	for(y = 0; y < h; y++)
		for(x = 0; x < w; x++){
			i = y*w + x;
			pix[i] = 0;
			if(mask[y*bpl + x/8] & 0x80>>x%8)
				pix[i] = 1 + bright(v, buf + i*vpixb)*254/255;
		}
	mkcursor(&c, pix, w, h, r.min);
	setcursor(&c);
	free(pix);
	free(buf);
}

/*
 * macOS doesn't know that encoding, but has one of its own.
 * each cursor has a number, and comes only once.  its data is a
 * zlib stream without an end: the pixels, blue, green, red and an
 * unused byte, multiplied by alpha; then the alpha of each.
 */
typedef struct Mac Mac;
struct Mac {
	ulong	id;
	Cursor;
	Mac	*next;
};

typedef struct Buf Buf;
struct Buf {
	uchar	*p;
	uchar	*e;
};

static int
bufget(void *a)
{
	Buf *b;

	b = a;
	if(b->p >= b->e)
		return -1;
	return *b->p++;
}

static int
bufwrite(void *a, void *p, int n)
{
	Buf *b;

	b = a;
	if(n > b->e - b->p)
		return -1;
	memmove(b->p, p, n);
	b->p += n;
	return n;
}

void
domaccursor(Vnc *v, Rectangle r)
{
	static Mac *macs;
	uchar *z, *buf, *pix, *p;
	ulong id, n;
	int w, h, i, a;
	Buf in, out;
	Mac *m;

	id = vncrdlong(v);
	n = vncrdlong(v);
	for(m = macs; m != nil; m = m->next)
		if(m->id == id)
			break;
	if(n == 0){
		if(m != nil)
			setcursor(m);
		else if(verbose)
			fprint(2, "unknown cursor %lud from server\n", id);
		return;
	}
	w = Dx(r);
	h = Dy(r);
	checksize(w, h);
	if(n > 16*1024*1024)
		sysfatal("bad cursor from server: %lud bytes", n);
	z = cursorbuf(n);
	vncrdbytes(v, z, n);
	buf = cursorbuf(w*h*5);
	in.p = z;
	in.e = z + n;
	out.p = buf;
	out.e = buf + w*h*5;
	if(inflateinit() != FlateOk)
		sysfatal("inflateinit failed");
	inflatezlib(&out, bufwrite, &in, bufget);	/* fails for want of an end */
	if(verbose > 1)
		fprint(2, "cursor %lud: %R, %lud bytes\n", id, r, n);
	if(out.p != out.e){
		if(verbose)
			fprint(2, "bad cursor from server: %zd bytes of %d\n", out.p - buf, w*h*5);
		goto Done;
	}
	if(m == nil){
		m = mallocz(sizeof *m, 1);
		if(m == nil)
			sysfatal("malloc: %r");
		m->id = id;
		m->next = macs;
		macs = m;
	}
	pix = cursorbuf(w*h);
	for(i = 0; i < w*h; i++){
		pix[i] = 0;
		a = buf[w*h*4 + i];
		if(a < 128)
			continue;
		p = buf + i*4;
		a = (p[2]*3 + p[1]*6 + p[0])*255/(10*a);
		pix[i] = a > 254 ? 255 : 1 + a;
	}
	mkcursor(m, pix, w, h, r.min);
	free(pix);
	setcursor(m);
Done:
	free(buf);
	free(z);
}
