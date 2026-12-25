#include "vnc.h"
#include "vncv.h"
#include <cursor.h>

/*
 * the pointer has the shape of the server's cursor, if the server
 * sends that.  ours has 16x16 pixels, black, white or clear: for a
 * bigger one the standard cursor stands in.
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

/* nil: the standard one */
static void
setcursor(Cursor *c)
{
	uchar curs[2*4+2*2*Dim];

	if(c == nil){
		/* what is too short for a cursor resets it */
		write(cursorfd, "", 1);
		return;
	}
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

static int
getbit(uchar *a, int x, int y)
{
	if(x < 0 || y < 0 || x >= Dim || y >= Dim)
		return 0;
	return a[y*2 + x/8]>>(7 - x%8) & 1;
}

static void
setpixel(Cursor *c, int x, int y, int black)
{
	c->clr[y*2 + x/8] |= 0x80>>x%8;
	if(black)
		c->set[y*2 + x/8] |= 0x80>>x%8;
}

/*
 * a cursor of r's size, with its hot spot at r.min:
 * the pixels, then a bit for each that says if it's there.
 */
void
docursor(Vnc *v, Rectangle r)
{
	uchar *pix, *mask;
	int w, h, bpl, x, y, i, m, black, nblack, nwhite;
	Rectangle b;
	Cursor c, o;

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
	nblack = nwhite = 0;
	b = Rect(w, h, 0, 0);
	for(y = 0; y < h; y++)
		for(x = 0; x < w; x++)
			if(mask[y*bpl + x/8] & 0x80>>x%8){
				combinerect(&b, Rect(x, y, x+1, y+1));
				if(bright(v, pix + (y*w + x)*vpixb) < 128)
					nblack++;
				else
					nwhite++;
			}
	if(nblack+nwhite == 0){
		/* hidden.  don't lose the pointer */
		setcursor(&dotcursor);
		goto Done;
	}

	/* one of a single colour needs an outline, to be seen on it */
	m = nblack == 0 || nwhite == 0;
	if(Dx(b)+2*m > Dim || Dy(b)+2*m > Dim){
		setcursor(nil);
		goto Done;
	}
	memset(&c, 0, sizeof c);
	for(y = b.min.y; y < b.max.y; y++)
		for(x = b.min.x; x < b.max.x; x++)
			if(mask[y*bpl + x/8] & 0x80>>x%8){
				black = bright(v, pix + (y*w + x)*vpixb) < 128;
				setpixel(&c, x-b.min.x+m, y-b.min.y+m, black);
			}
	if(m){
		o = c;
		for(y = 0; y < Dim; y++)
			for(x = 0; x < Dim; x++)
				for(i = 0; i < 9 && !getbit(o.clr, x, y); i++)
					if(getbit(o.clr, x-1+i%3, y-1+i/3)){
						setpixel(&c, x, y, nblack == 0);
						break;
					}
	}
	c.offset.x = b.min.x - r.min.x - m;
	c.offset.y = b.min.y - r.min.y - m;
	setcursor(&c);
Done:
	free(pix);
}
