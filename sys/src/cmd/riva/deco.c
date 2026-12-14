#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <cursor.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <fcall.h>
#include "dat.h"
#include "fns.h"

/*
 * the look: window borders, focus marks, the status bar
 */

static Channel	*barc;	/* chan(ulong): redraw the status bar */

/*
 * fill r with gradient g, in bands over the height of span
 */
void
gradfill(Image *dst, Rectangle r, int g, Rectangle span)
{
	int k, h, y0, y1;
	Rectangle b;

	h = Dy(span);
	if(h <= 0)
		return;
	for(k=0; k<Nband; k++){
		y0 = span.min.y + h*k/Nband;
		y1 = span.min.y + h*(k+1)/Nband;
		b = Rect(r.min.x, max(y0, r.min.y), r.max.x, min(y1, r.max.y));
		if(b.min.y < b.max.y)
			draw(dst, b, grad[g][k], nil, ZP);
	}
}

int
wgrad(Window *w)
{
	if(w->holding)
		return Ghold;
	if(w == input)
		return Gcur;
	return Gother;
}

/*
 * the 4 pixel border: a dark line, two pixels of gradient, a dark line;
 * the current window has focus marks at its bottom corners
 */
void
wborder(Window *w)
{
	Rectangle r, s;
	int g;

	if(w->i == nil)
		return;
	r = w->i->r;
	g = wgrad(w);
	border(w->i, r, 1, role[DBorder], ZP);
	s = insetrect(r, 1);
	gradfill(w->i, Rect(s.min.x, s.min.y, s.max.x, s.min.y+2), g, r);
	gradfill(w->i, Rect(s.min.x, s.max.y-2, s.max.x, s.max.y), g, r);
	gradfill(w->i, Rect(s.min.x, s.min.y, s.min.x+2, s.max.y), g, r);
	gradfill(w->i, Rect(s.max.x-2, s.min.y, s.max.x, s.max.y), g, r);
	border(w->i, insetrect(r, Selborder-1), 1, role[DBorder], ZP);
	if(w != input)
		return;
	draw(w->i, Rect(r.min.x, r.max.y-Focuswid, r.min.x+Focuslen, r.max.y), role[DFocus], nil, ZP);
	draw(w->i, Rect(r.min.x, r.max.y-Focusup, r.min.x+Focuswid, r.max.y), role[DFocus], nil, ZP);
	draw(w->i, Rect(r.max.x-Focuslen, r.max.y-Focuswid, r.max.x, r.max.y), role[DFocus], nil, ZP);
	draw(w->i, Rect(r.max.x-Focuswid, r.max.y-Focusup, r.max.x, r.max.y), role[DFocus], nil, ZP);
}

/*
 * the status bar
 */
static char *days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static char *months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static Rectangle
barrect(void)
{
	Rectangle r;

	r = screen->r;
	r.max.y = r.min.y+Barheight;
	return r;
}

static Rectangle
minirect(Rectangle m, Rectangle r)
{
	r = rectsubpt(r, deskr.min);
	r.min.x = m.min.x + r.min.x*Dx(m)/Dx(deskr);
	r.max.x = m.min.x + r.max.x*Dx(m)/Dx(deskr);
	r.min.y = m.min.y + r.min.y*Dy(m)/Dy(deskr);
	r.max.y = m.min.y + r.max.y*Dy(m)/Dy(deskr);
	if(r.max.x <= r.min.x)
		r.max.x = r.min.x+1;
	if(r.max.y <= r.min.y)
		r.max.y = r.min.y+1;
	rectclip(&r, m);
	return r;
}

/* the desktop in little: the windows that show, the current one lit */
static void
drawmini(Image *b, Rectangle m)
{
	Window *w;
	int i;

	draw(b, m, role[DDesk], nil, ZP);
	for(i=0; i<nwindow; i++){
		w = window[i];
		if(w == input || w->deleted || w == wkeyboard || Dx(w->screenr) <= 0)
			continue;
		draw(b, minirect(m, w->screenr), role[DOutline], nil, ZP);
	}
	if(input != nil && !input->deleted && Dx(input->screenr) > 0)
		draw(b, minirect(m, input->screenr), role[DOutlinehi], nil, ZP);
	border(b, insetrect(m, -1), 1, role[DFocus], ZP);
}

static void
drawbar(void)
{
	Rectangle r, m;
	Point p;
	int x, cy, n, wid;
	char clock[32], *s;
	Tm *tm;

	if(bar == nil)
		return;
	r = bar->r;
	draw(bar, r, role[DBar], nil, ZP);
	draw(bar, Rect(r.min.x, r.max.y-1, r.max.x, r.max.y), role[DBorder], nil, ZP);
	cy = r.min.y + (Barheight-1)/2;

	/* an eye */
	x = r.min.x+10;
	fillellipse(bar, Pt(x+8, cy), 8, 5, role[DTextdim], ZP);
	fillellipse(bar, Pt(x+8, cy), 7, 4, role[DBar], ZP);
	fillellipse(bar, Pt(x+8, cy), 3, 3, role[DText], ZP);
	fillellipse(bar, Pt(x+8, cy), 1, 1, role[DBar], ZP);
	x += 16+12;

	/* one desktop */
	n = Barheight-12;
	wid = n*Dx(deskr)/Dy(deskr);
	m = Rect(x, cy-n/2, x+wid, cy-n/2+n);
	drawmini(bar, m);
	x = m.max.x+12;

	/* the clock, at the right */
	tm = localtime(time(0));
	snprint(clock, sizeof clock, "%s %d %s  %.2d:%.2d",
		days[tm->wday], tm->mday, months[tm->mon], tm->hour, tm->min);
	p = Pt(r.max.x-12-stringwidth(font, clock), cy-font->height/2);
	string(bar, p, role[DTextdim], ZP, font, clock);

	/* the current window's label, between */
	if(input == nil || input->deleted || input->label == nil)
		return;
	s = input->label;
	n = strlen(s);
	wid = p.x-24-x;
	while(n > 0 && stringnwidth(font, s, n) > wid)
		n--;
	stringn(bar, Pt(x, cy-font->height/2), role[DTextdim], ZP, font, s, n);
}

static void
barthread(void*)
{
	threadsetname("barthread");
	for(;;){
		recvul(barc);
		drawbar();
		flushimage(display, 1);
	}
}

static void
clockproc(void*)
{
	threadsetname("clockproc");
	for(;;){
		sleep(30*1000);
		nbsendul(barc, 1);
	}
}

/* (re)make the status bar for the screen as it is now */
void
barinit(void)
{
	deskr = screen->r;
	deskr.min.y += Barheight;
	freeimage(bar);
	bar = allocwindow(wscreen, barrect(), Refbackup, DNofill);
	if(bar == nil)
		error("can't allocate status bar");
	if(barc == nil){
		barc = chancreate(sizeof(ulong), 1);
		threadcreate(barthread, nil, STACK);
		proccreate(clockproc, nil, STACK);
	}
	drawbar();
	flushimage(display, 1);
}

/* windows are never over the bar: keep it on top */
void
bartop(void)
{
	if(bar != nil)
		topwindow(bar);
}

/* something the bar shows has changed */
void
barchanged(void)
{
	if(barc != nil)
		nbsendul(barc, 1);
}
