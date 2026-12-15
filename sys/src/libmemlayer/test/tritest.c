#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include <memlayer.h>

/*
 * Triangles into a window's own screen's window, as getwindow makes
 * one, while something covers the window: they go to the window's
 * backing store, and not onto the screen under the cover.
 */

Memscreen*
newscreen(Memimage *i, Memimage *fill)
{
	Memscreen *s;

	s = mallocz(sizeof *s, 1);
	if(s == nil)
		sysfatal("malloc: %r");
	s->image = i;
	s->fill = fill;
	return s;
}

ulong
pix(Memimage *i, Point p)
{
	return *(u32int*)byteaddr(i, p) & 0xFFFFFF;
}

void
main(void)
{
	Memimage *scr, *win, *cover, *in, *red;
	Memscreen *s, *ws;
	Vertex v[6];
	Rectangle r;
	int i, fail;

	memimageinit();
	scr = allocmemimage(Rect(0, 0, 64, 64), XRGB32);
	red = allocmemimage(Rect(0, 0, 1, 1), XRGB32);
	if(scr == nil || red == nil)
		sysfatal("allocmemimage: %r");
	memfillcolor(scr, DBlack);
	red->flags |= Frepl;
	red->clipr = Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF);
	memfillcolor(red, DRed);
	s = newscreen(scr, memblack);
	win = memlalloc(s, Rect(8, 8, 56, 56), nil, nil, DBlack);
	cover = memlalloc(s, scr->r, memlnorefresh, nil, DNofill);
	if(win == nil || cover == nil)
		sysfatal("memlalloc: %r");
	ws = newscreen(win, memblack);
	in = memlalloc(ws, insetrect(win->r, 4), memlnorefresh, nil, DBlack);
	if(in == nil)
		sysfatal("memlalloc: %r");

	r = in->r;
	memset(v, 0, sizeof v);
	v[0].xy = Pt(16*r.min.x, 16*r.min.y);
	v[1].xy = Pt(16*r.max.x, 16*r.min.y);
	v[2].xy = Pt(16*r.max.x, 16*r.max.y);
	v[3] = v[0];
	v[4] = v[2];
	v[5].xy = Pt(16*r.min.x, 16*r.max.y);
	for(i=0; i<6; i++){
		v[i].q = 0xFFFFFFFF;
		v[i].c = 0xFFFFFFFF;
	}
	memltriangles(in, nil, red, ZP, v, 6, 0, S);

	fail = 0;
	if(pix(win->layer->save, Pt(32, 32)) != DRed>>8){
		fprint(2, "tritest: the window's backing store %06lux, not red\n", pix(win->layer->save, Pt(32, 32)));
		fail = 1;
	}
	if(pix(scr, Pt(32, 32)) != 0){
		fprint(2, "tritest: the screen under the cover %06lux, not black\n", pix(scr, Pt(32, 32)));
		fail = 1;
	}
	if(fail)
		exits("fail");
	print("tritest: ok\n");
	exits(nil);
}
