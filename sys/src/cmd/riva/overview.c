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
 * Overview: the current desktop's windows as tiles in a grid,
 * the windows gliding to their tiles and back; over them a row of
 * the desktops and fullscreen spaces in little.  A click on a tile
 * makes it current; Esc, Super-Down or the tiles leave.  A click on a desktop on
 * the bar, Super-Left, Super-Right or Super-1 on go to that desktop
 * and show its windows.
 * The keys pick too: Tab and Shift-Tab move the focus ring down and
 * up the stack, the arrows move it across the grid, and Return, or
 * letting go of Super after Super-Tab, picks the ringed tile.
 */

/* the focus ring round tile r, in col */
static void
ring(Image *o, Rectangle r, Image *col)
{
	border(o, insetrect(r, -4), 3, col, ZP);
}

/* draw src's rectangle sr into dr of dst, scaled by point sampling */
void
shrink(Image *dst, Rectangle dr, Image *src, Rectangle sr)
{
	Image *t;
	int x, y, dx, dy;

	dx = Dx(dr);
	dy = Dy(dr);
	if(dx <= 0 || dy <= 0)
		return;
	t = allocimage(display, Rect(0, 0, dx, Dy(sr)), screen->chan, 0, DNofill);
	if(t == nil)
		return;
	for(x=0; x<dx; x++)
		draw(t, Rect(x, 0, x+1, Dy(sr)), src, nil, Pt(sr.min.x+x*Dx(sr)/dx, sr.min.y));
	for(y=0; y<dy; y++)
		draw(dst, Rect(dr.min.x, dr.min.y+y, dr.max.x, dr.min.y+y+1), t, nil, Pt(0, y*Dy(sr)/dy));
	freeimage(t);
}

enum
{
	Glidetime	= 150,	/* ms, the whole glide */
	Glidestep	= 10,	/* ms at least between frames */
};

/* the step k/1000 of the way from a to b */
static Rectangle
between(Rectangle a, Rectangle b, int k)
{
	Rectangle r;

	r.min.x = a.min.x + (b.min.x-a.min.x)*k/1000;
	r.min.y = a.min.y + (b.min.y-a.min.y)*k/1000;
	r.max.x = a.max.x + (b.max.x-a.max.x)*k/1000;
	r.max.y = a.max.y + (b.max.y-a.max.y)*k/1000;
	return r;
}

/*
 * behind the tiles, the backdrop with its logo, dimmed k/1000 of
 * the way: the dark desk to about 3A3A3E, the light one to 5E5E5E
 */
static void
overviewback(Image *b, int k)
{
	Image *d;
	ulong a;

	draw(b, deskr, background, nil, deskr.min);
	a = (theme == 0? 0x5C : 0x36)*k/1000;
	if(a == 0)
		return;
	d = allocimage(display, Rect(0, 0, 1, 1), RGBA32, 1, a);
	if(d == nil)
		return;
	draw(b, deskr, d, nil, ZP);
	freeimage(d);
}

/* the labels' font: the bold of riva's Go font, if fontsrv has it */
static Font*
labelfont(void)
{
	static Font *f;
	static int tried;
	char *s, *p;

	if(tried)
		return f != nil? f : font;
	tried = 1;
	if(font->name != nil && (p = strstr(font->name, "/GoRegular/")) != nil){
		s = smprint("%.*s/GoBold/%s", (int)(p-font->name), font->name, p+11);
		if(s != nil)
			f = openfont(display, s);
		free(s);
	}
	return f != nil? f : font;
}

enum
{
	Labelgap	= 14,	/* tile to label's top */
};

/* the ring taken away: the backdrop back under it */
static void
unring(Image *o, Rectangle r)
{
	Image *b;
	Rectangle s;

	s = insetrect(r, -5);
	b = allocimage(display, s, screen->chan, 0, DNofill);
	if(b == nil)
		return;
	draw(b, s, background, nil, s.min);
	overviewback(b, 1000);
	draw(b, insetrect(r, -1), o, nil, insetrect(r, -1).min);
	draw(o, s, b, nil, s.min);
	freeimage(b);
}

/*
 * a label, centred under its tile, bright on the dimmed backdrop,
 * brightest for the current tile
 */
static void
label(Image *o, char *s, Rectangle r, int cw, int cur)
{
	static Image *col[2][2];	/* [theme][cur] */
	static ulong want[2][2] = {
		{ 0xB4B4B2FF, 0xE8E8E6FF },	/* dark */
		{ 0xDCDCDCFF, 0xFFFFFFFF },	/* light */
	};
	Image *c, *b;
	Font *f;
	Rectangle lr;
	int len, x, t;

	t = theme != 0;
	if(col[t][cur] == nil)
		col[t][cur] = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, want[t][cur]);
	c = col[t][cur];
	if(c == nil)
		c = role[DText];
	f = labelfont();
	lr = Rect(r.min.x+(Dx(r)-cw)/2, r.max.y+Labelgap, r.min.x+(Dx(r)+cw)/2, r.max.y+Labelgap+f->height);
	b = allocimage(display, lr, screen->chan, 0, DNofill);
	if(b != nil){
		draw(b, lr, background, nil, lr.min);
		overviewback(b, 1000);
		draw(o, lr, b, nil, lr.min);
		freeimage(b);
	}
	len = strlen(s);
	while(len > 0 && stringnwidth(f, s, len) > cw-16)
		len--;
	x = (r.min.x+r.max.x)/2 - stringnwidth(f, s, len)/2;
	stringn(o, Pt(x, lr.min.y), c, ZP, f, s, len);
}

/*
 * the windows glide from where they are to their tiles (out) or
 * back, shrinking or growing on the way, easing in to rest; drawn
 * off screen a frame at a time and put up whole, by the clock, so
 * a slow screen gets fewer frames, not a longer glide
 */
static void
glide(Image *o, Window **v, Rectangle *tr, int n, int out)
{
	Image *b;
	vlong t0;
	int i, t, k;

	b = allocimage(display, deskr, screen->chan, 0, DNofill);
	if(b == nil)
		return;
	t0 = nsec();
	for(;;){
		t = (nsec()-t0)/(Glidetime*1000LL);
		if(t > 1000)
			t = 1000;
		k = 1000 - (1000-t)*(1000-t)/1000;
		if(!out)
			k = 1000-k;
		overviewback(b, k);
		for(i=0; i<n; i++)
			shrink(b, between(v[i]->screenr, tr[i], k), v[i]->i, v[i]->screenr);
		barshade(b);
		draw(o, deskr, b, nil, deskr.min);
		flushimage(display, 1);
		if(t == 1000)
			break;
		sleep(Glidestep);
	}
	freeimage(b);
}

/*
 * The desktops and the fullscreen spaces in a row over the tiles,
 * each a picture of it in little, the current one ringed; a click
 * on one goes there, a tile dropped on a desktop moves its window.
 */
enum
{
	Rowgap	= 20,	/* between the pictures */
	Rowtop	= 16,	/* the desktop's top to theirs */
	Rowht	= 110,	/* their height at most */
};

static Rectangle	rowr;		/* the row, labels and all */
static Rectangle	deskm[Maxdesk];	/* the pictures */
static int	rowcw;			/* their labels' width */

static void
rowlayout(void)
{
	int d, n, tw, th, x, y;

	n = ndesk;
	th = min(Dy(deskr)/8, Rowht);
	tw = th*Dx(deskr)/Dy(deskr);
	if(n*tw + (n-1)*Rowgap > Dx(deskr)-48){
		tw = (Dx(deskr)-48 - (n-1)*Rowgap)/n;
		th = tw*Dy(deskr)/Dx(deskr);
	}
	x = deskr.min.x + (Dx(deskr) - n*tw - (n-1)*Rowgap)/2;
	y = deskr.min.y + Rowtop;
	for(d=0; d<n; d++)
		deskm[d] = Rect(x+d*(tw+Rowgap), y, x+d*(tw+Rowgap)+tw, y+th);
	rowcw = tw+Rowgap;
	rowr = Rect(deskr.min.x, deskr.min.y, deskr.max.x, y+th+Labelgap+labelfont()->height+8);
}

/* the fullscreen window of space d, nil if d is a desktop */
static Window*
spacewin(int d)
{
	Window *w;
	int i;

	if(deskfrom[d] == 0)
		return nil;
	for(i=0; i<nwindow; i++){
		w = window[i];
		if(!w->deleted && w->fullscreen && w->desk == d && onmon(w))
			return w;
	}
	return nil;
}

/* desktop d in little in m: the backdrop and its windows, as they look */
static void
deskpict(Image *o, Rectangle m, int d)
{
	Window *v[Maxwin], *w;
	Rectangle r;
	int i, n;

	shrink(o, m, background, deskr);
	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++){
		w = window[i];
		if(w->deleted || w == wkeyboard || w->desk != d || !onmon(w) || w->i == nil)
			continue;
		if(d == curdesk ? Dx(w->screenr) > 0 : w->deskaway)
			v[n++] = w;
	}
	qsort(v, n, sizeof v[0], wtopcmp);
	for(i=0; i<n; i++){
		w = v[i];
		r = Dx(w->screenr) > 0 ? w->screenr : w->i->r;
		if(w->fullscreen)
			shrink(o, m, w->i, r);
		else
			shrink(o, minirect(m, r), w->i, r);
	}
}

/* the row: each desktop and space with its name, the current one ringed */
static void
deskrow(Image *o)
{
	Window *w;
	char buf[32], *s;
	int d, k;

	k = 0;
	for(d=0; d<ndesk; d++){
		deskpict(o, deskm[d], d);
		border(o, insetrect(deskm[d], -1), 1, role[DBorder], ZP);
		if(deskfrom[d] == 0){
			snprint(buf, sizeof buf, "Desktop %d", ++k);
			s = buf;
		}else if((w = spacewin(d)) != nil)
			s = w->label;
		else
			s = "";
		label(o, s, deskm[d], rowcw, d == curdesk);
		if(d == curdesk)
			ring(o, deskm[d], role[DFocus]);
	}
}

/* the desktop or space whose picture p is on, -1 if none */
static int
rowpick(Point p)
{
	int d;

	for(d=0; d<ndesk; d++)
		if(ptinrect(p, insetrect(deskm[d], -4)))
			return d;
	return -1;
}

/*
 * the tiles for the windows shown on the desktop, v bottom first,
 * in a grid of *cols columns *cw wide under the row; their number
 */
static int
tiles(Window **v, Rectangle *tr, int *colsp, int *cwp)
{
	Window *w;
	Rectangle a, r;
	Point p;
	int i, n, cols, rows, cw, ch, dw, dh, sw, sh;

	rowlayout();
	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++){
		w = window[i];
		if(!w->deleted && w != wkeyboard && onmon(w) && w->desk == curdesk && Dx(w->screenr) > 0)
			v[n++] = w;
	}
	qsort(v, n, sizeof v[0], wtopcmp);
	for(cols=1; cols*cols<n; cols++)
		;
	rows = n > 0? (n+cols-1)/cols : 1;
	a = insetrect(deskr, 24);
	a.min.y = rowr.max.y;
	cw = Dx(a)/cols;
	ch = Dy(a)/rows;
	for(i=0; i<n; i++){
		w = v[i];
		r = w->screenr;
		/* at most a third of the desktop each way */
		dw = min(cw-48, Dx(deskr)/3);
		dh = min(ch-40-Labelgap-labelfont()->height, Dy(deskr)/3);
		if(Dx(r)*dh > Dy(r)*dw){
			sw = dw;
			sh = Dy(r)*dw/Dx(r);
		}else{
			sh = dh;
			sw = Dx(r)*dh/Dy(r);
		}
		if(sw > Dx(r) || sh > Dy(r)){
			sw = Dx(r);
			sh = Dy(r);
		}
		p.x = a.min.x + (i%cols)*cw + cw/2;
		p.y = a.min.y + (i/cols)*ch + (ch-labelfont()->height-Labelgap)/2;
		tr[i] = Rect(p.x-sw/2, p.y-sh/2, p.x-sw/2+sw, p.y-sh/2+sh);
	}
	*colsp = cols;
	*cwp = cw;
	return n;
}

/* the tiles at rest, sel ringed, in o */
static void
canvas(Image *o, Window **v, Rectangle *tr, int n, int cw, int sel)
{
	int i;

	overviewback(o, 1000);
	deskrow(o);
	for(i=0; i<n; i++){
		shrink(o, tr[i], v[i]->i, v[i]->screenr);
		border(o, insetrect(tr[i], -1), 1, role[DBorder], ZP);
		label(o, v[i]->label, tr[i], cw, i == sel);
	}
	if(n > 0)
		ring(o, tr[sel], role[DFocus]);
	barshade(o);
}

/* the ring on the current window, else the top one */
static int
cursel(Window **v, int n)
{
	int i;

	for(i=0; i<n; i++)
		if(v[i] == input)
			return i;
	return n-1;
}

/*
 * to desktop d under the overview: what the screen shows is held while
 * its windows are shown, under o, then the old tiles slide away as
 * the new come in
 */
static int
overviewdesk(Image *o, int d, Window **v, Rectangle *tr, int *colsp, int *cwp, int *selp)
{
	Image *a, *b;
	Timer *tm;
	int n, dir;

	dir = d > curdesk? 1 : -1;
	a = allocimage(display, deskr, screen->chan, 0, DNofill);
	b = allocimage(display, deskr, screen->chan, 0, DNofill);
	if(a != nil)
		draw(a, deskr, o, nil, deskr.min);
	comphold(1);
	flushimage(display, 1);
	deskswitch(d, 0);
	topwindow(o);
	topwindow(bar);
	flushimage(display, 1);
	/* let the windows shown paint before the tiles are taken */
	tm = timerstart(3*Glidestep);
	recv(tm->c, nil);
	timerstop(tm);
	n = tiles(v, tr, colsp, cwp);
	*selp = cursel(v, n);
	if(a == nil || b == nil){
		canvas(o, v, tr, n, *cwp, *selp);
		comphold(0);
		flushimage(display, 1);
	}else{
		/* the row stays, its ring moved; the tiles under it slide */
		canvas(b, v, tr, n, *cwp, *selp);
		draw(o, rowr, b, nil, rowr.min);
		slide(o, Rect(deskr.min.x, rowr.max.y, deskr.max.x, deskr.max.y), a, b, dir, 0, 0);
	}
	freeimage(a);
	freeimage(b);
	barchanged();
	return n;
}

void
overview(void)
{
	Window *v[Maxwin], *pick, *was;
	Rectangle tr[Maxwin];
	Image *o;
	Channel *k;
	Point p, dm, dw;
	int i, d, n, cols, cw, sel, osel, super, moved, to;
	char *s;
	Rune c;
	Gesture g;
	Alt alts[4];

	was = topfull();
	n = tiles(v, tr, &cols, &cw);
	if(n == 0 && ndesk == 1)
		return;
	o = allocwindow(wscreen, deskr, Refbackup, DNofill);
	if(o == nil)
		return;
	riosetcursor(nil);
	topwindow(bar);
	glide(o, v, tr, n, 1);
	sel = cursel(v, n);
	canvas(o, v, tr, n, cw, sel);
	flushimage(display, 1);

	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	overviewing = 1;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].c = mousectl->gestc;
	alts[2].v = &g;
	alts[2].op = CHANRCV;
	alts[3].op = CHANEND;
	pick = nil;
	super = 0;
	for(;;){
		switch(alt(alts)){
		case 2:
			/* three fingers: down leaves, sideways another desktop */
			switch(gestend(&g)){
			case 'd':
				goto Out;
			case 'n':
				if(curdesk+1 < ndesk)
					n = overviewdesk(o, curdesk+1, v, tr, &cols, &cw, &sel);
				break;
			case 'p':
				if(curdesk > 0)
					n = overviewdesk(o, curdesk-1, v, tr, &cols, &cw, &sel);
				break;
			}
			continue;
		case 1:
			c = 0;
			if(*s == 'c')
				chartorune(&c, s+1);
			else if(super && (*s == 'k' || *s == 'K') && utfrune(s+1, Kmod4) == nil)
				c = '\n';	/* Super let go after Super-Tab */
			free(s);
			/* Super-Down leaves, as Super-Up came */
			if(superdown && c == Kdown)
				goto Out;
			/* Super-Left, Super-Right and Super-1 on: another desktop */
			d = -1;
			if(superdown && c == Kleft)
				d = curdesk-1;
			else if(superdown && c == Kright)
				d = curdesk+1;
			else if(superdown && c >= '1' && c < '1'+ndesk)
				d = c-'1';
			if(d >= 0 || (superdown && (c == Kleft || c == Kright))){
				if(d >= 0 && d < ndesk && d != curdesk)
					n = overviewdesk(o, d, v, tr, &cols, &cw, &sel);
				continue;
			}
			if(n == 0){
				if(c == Kesc || c == '\n')
					goto Out;
				continue;
			}
			osel = sel;
			switch(c){
			case Kesc:
				goto Out;
			case '\n':
				pick = v[sel];
				goto Out;
			case '\t':
				super = superdown;
				sel = (sel + (shiftdown? 1 : n-1)) % n;
				break;
			case Kleft:
				if(sel%cols > 0)
					sel--;
				break;
			case Kright:
				if(sel%cols < cols-1 && sel+1 < n)
					sel++;
				break;
			case Kup:
				if(sel >= cols)
					sel -= cols;
				break;
			case Kdown:
				if(sel+cols < n)
					sel += cols;
				break;
			}
			if(sel != osel){
				unring(o, tr[osel]);
				label(o, v[osel]->label, tr[osel], cw, 0);
				ring(o, tr[sel], role[DFocus]);
				label(o, v[sel]->label, tr[sel], cw, 1);
				flushimage(display, 1);
			}
			continue;
		}
		if((mouse->buttons & 1) == 0)
			continue;
		if(ptinrect(mouse->xy, tilesr))
			break;
		/* a desktop on the bar or in the row: its windows */
		if((d = barmini(mouse->xy)) >= 0 || (d = rowpick(mouse->xy)) >= 0){
			if(d != curdesk)
				n = overviewdesk(o, d, v, tr, &cols, &cw, &sel);
			while(mouse->buttons)
				readmouse(mousectl);
			continue;
		}
		for(i=0; i<n; i++)
			if(ptinrect(mouse->xy, tr[i]))
				break;
		if(i == n)
			continue;
		/* a click picks the tile; dragged to a desktop on the bar, it goes there */
		p = mouse->xy;
		moved = 0;
		while(mouse->buttons & 1){
			if(abs(mouse->xy.x-p.x)+abs(mouse->xy.y-p.y) > 4)
				moved = 1;
			if(moved){
				bardrag(v[i], mouse->xy);
				if(barunder(mouse->xy)){
					/* held as the tile is, the window's size */
					dw = subpt(v[i]->screenr.max, v[i]->screenr.min);
					dm = subpt(p, tr[i].min);
					dm = Pt(dm.x*dw.x/Dx(tr[i]), dm.y*dw.y/Dy(tr[i]));
					drawborder(barsize(mouse->xy, dm, dw), sizecol);
				}else
					drawborder(rectaddpt(tr[i], subpt(mouse->xy, p)), sizecol);
			}
			readmouse(mousectl);
		}
		if(!moved){
			pick = v[i];
			break;
		}
		to = bardrag(v[i], mouse->xy);
		bardrag(nil, ZP);
		/* or on another desktop in the row */
		if(to < 0 && (d = rowpick(mouse->xy)) >= 0 && d != curdesk && deskfrom[d] == 0)
			to = d;
		drawborder(ZR, nil);
		if(to >= 0){
			deskdrop(v[i], to);
			n = tiles(v, tr, &cols, &cw);
			sel = cursel(v, n);
			canvas(o, v, tr, n, cw, sel);
		}
		flushimage(display, 1);
	}
Out:
	kbdgrab = nil;
	overviewing = 0;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	glide(o, v, tr, n, 0);
	freeimage(o);
	flushimage(display, 1);
	while(mouse->buttons)
		readmouse(mousectl);
	for(i=0; i<nwindow; i++)
		if(window[i] == pick)
			wmakecurrent(pick);
	barpeek(was);
}
