#include "vnc.h"
#include "vncv.h"
#include <cursor.h>

/*
 * the pointer is a dot, for servers that draw their cursor into the
 * screen.  one that sends its cursor's shape doesn't: then the
 * pointer has that shape, if it fits in 16x16 pixels, or else is
 * the usual arrow.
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

static void
setarrow(void)
{
	write(cursorfd, "", 0);
}

void
initcursor(Vnc *v)
{
	char buf[128];

	snprint(buf, sizeof buf, "%s/cursor", display->devdir);
	if((cursorfd = open(buf, OWRITE)) < 0)
		sysfatal("open %s: %r", buf);
	if(v->macos)	/* sends it only when it changes */
		setarrow();
	else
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
	uchar *pix, *mask;
	int w, h, bpl, x, y, dx, dy;
	Rectangle b;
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
	b = Rect(w, h, 0, 0);
	for(y = 0; y < h; y++)
		for(x = 0; x < w; x++)
			if(mask[y*bpl + x/8] & 0x80>>x%8)
				combinerect(&b, Rect(x, y, x+1, y+1));

	/* if it's hidden, don't lose the pointer */
	if(Dx(b) <= 0 || Dx(b) > Dim || Dy(b) > Dim){
		setarrow();
		free(pix);
		return;
	}

	memset(&c, 0, sizeof c);
	c.offset = subpt(b.min, r.min);
	for(y = b.min.y; y < b.max.y; y++)
		for(x = b.min.x; x < b.max.x; x++)
			if(mask[y*bpl + x/8] & 0x80>>x%8){
				dx = x - b.min.x;
				dy = y - b.min.y;
				c.clr[dy*2 + dx/8] |= 0x80>>dx%8;
				if(bright(v, pix + (y*w + x)*vpixb) < 128)
					c.set[dy*2 + dx/8] |= 0x80>>dx%8;
			}
	setcursor(&c);
	free(pix);
}
