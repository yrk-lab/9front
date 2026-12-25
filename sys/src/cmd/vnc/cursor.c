#include "vnc.h"
#include "vncv.h"
#include <cursor.h>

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
 * a cursor of r's size, with its hot spot at r.min:
 * the pixels, then a bit for each that says if it's there.
 */
void
docursor(Vnc *v, Rectangle r)
{
	enum { None, Black, White };
	uchar *pix, *mask, t[Dim+2][Dim+2];
	int w, h, bpl, x, y, dx, dy, n, sum, area, size, dim, m, line;
	int black, white;
	Rectangle b, s;
	Cursor c;

	w = Dx(r);
	h = Dy(r);
	if(w < 0 || h < 0 || w > Maxdim || h > Maxdim)
		sysfatal("bad cursor from server: %dx%d", w, h);
	bpl = (w+7)/8;
	pix = malloc(w*h*vpixb + bpl*h + 1);
	if(pix == nil)
		sysfatal("malloc: %r");
	mask = pix + w*h*vpixb;
	vncrdbytes(v, pix, w*h*vpixb + bpl*h);

	/* the part of it that isn't empty */
	black = white = 0;
	b = Rect(w, h, 0, 0);
	for(y = 0; y < h; y++)
		for(x = 0; x < w; x++)
			if(mask[y*bpl + x/8] & 0x80>>x%8){
				combinerect(&b, Rect(x, y, x+1, y+1));
				if(bright(v, pix + (y*w + x)*vpixb) < 128)
					black++;
				else
					white++;
			}
	if(black+white == 0){
		/* hidden.  don't lose the pointer */
		setcursor(&dotcursor);
		free(pix);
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
		n = sum = 0;
		for(y = s.min.y; y < s.max.y; y++)
			for(x = s.min.x; x < s.max.x; x++)
				if(mask[y*bpl + x/8] & 0x80>>x%8){
					n++;
					sum += bright(v, pix + (y*w + x)*vpixb);
				}
		/* less than half will do, to keep thin lines */
		if(n > 0 && 3*n >= area)
			t[dy+m+1][dx+m+1] = sum < 128*n ? Black : White;
	}

	line = None;
	if(m)
		line = black > white ? White : Black;
	memset(&c, 0, sizeof c);
	for(dy = 0; dy < Dim; dy++)
	for(dx = 0; dx < Dim; dx++){
		n = t[dy+1][dx+1];
		if(n == None)
			for(y = dy; y <= dy+2; y++)
				for(x = dx; x <= dx+2; x++)
					if(t[y][x] != None)
						n = line;
		if(n != None)
			c.clr[dy*2 + dx/8] |= 0x80>>dx%8;
		if(n == Black)
			c.set[dy*2 + dx/8] |= 0x80>>dx%8;
	}
	c.offset.x = -(r.min.x - b.min.x)*dim/size - m;
	c.offset.y = -(r.min.y - b.min.y)*dim/size - m;
	setcursor(&c);
	free(pix);
}
