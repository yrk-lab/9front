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
 * Overview: on every monitor at once, the windows of the desktop it
 * shows as tiles in a grid, the windows gliding to their tiles and
 * back; over them a row of its desktops and fullscreen spaces in
 * little.  A click on a tile makes it current; Esc, Super-Down or
 * the tiles leave.  A click on a desktop on the bar, Super-Left,
 * Super-Right or Super-1 on go to that desktop of the monitor the
 * pointer is on and show its windows.  A tile dragged to a desktop,
 * or to another monitor, moves its window there; a desktop or space
 * dragged along its row takes that place in it, and a space dragged
 * to another monitor moves there, still fullscreen.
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

/* src's sr into dr of dst as two smooth triangles */
static void
smooth(Image *dst, Rectangle dr, Image *src, Rectangle sr, Drawop op)
{
	Vertex v[6];
	int i, x, y;

	for(i=0; i<6; i++){
		x = i==1 || i==2 || i==4;
		y = i==2 || i==4 || i==5;
		v[i].xy = Pt((x? dr.max.x : dr.min.x)<<4, (y? dr.max.y : dr.min.y)<<4);
		v[i].uv = Pt((x? Dx(sr) : 0)<<16, (y? Dy(sr) : 0)<<16);
		v[i].z = 0;
		v[i].q = 1<<31;
		v[i].c = 0xFFFFFFFF;
	}
	trianglesop(dst, nil, src, sr.min, v, 6, Gsmooth, op);
}

/*
 * draw src's rectangle sr into dr of dst, scaled: by smooth
 * triangles, halving first while more than half is left out (a
 * smooth sample reads only 4 texels), or by point sampling where
 * the server has no triangles
 */
void
shrink(Image *dst, Rectangle dr, Image *src, Rectangle sr)
{
	static Display *probed;
	static int hastri;
	Image *t, *h;
	Rectangle r;
	Vertex v[1];
	int x, y, dx, dy;
	ulong c, chan;

	dx = Dx(dr);
	dy = Dy(dr);
	if(dx <= 0 || dy <= 0 || src == nil)
		return;
	/* one with alpha, as an icon, keeps it on the way */
	chan = screen->chan;
	for(c=src->chan; c!=0; c>>=8)
		if(TYPE(c) == CAlpha)
			chan = RGBA32;
	if(probed != display){
		probed = display;
		flushimage(display, 0);
		triangles(dst, nil, src, ZP, v, 0, 0);
		hastri = flushimage(display, 0) >= 0;
	}
	if(hastri){
		t = nil;
		while(Dx(sr) > 2*dx || Dy(sr) > 2*dy){
			r = Rect(0, 0, Dx(sr), Dy(sr));
			if(r.max.x > 2*dx)
				r.max.x = (r.max.x+1)/2;
			if(r.max.y > 2*dy)
				r.max.y = (r.max.y+1)/2;
			h = allocimage(display, r, chan, 0, DNofill);
			if(h == nil)
				break;
			smooth(h, r, src, sr, S);
			freeimage(t);
			t = h;
			src = h;
			sr = r;
		}
		smooth(dst, dr, src, sr, SoverD);
		freeimage(t);
		return;
	}
	t = allocimage(display, Rect(0, 0, dx, Dy(sr)), chan, 0, DNofill);
	if(t == nil)
		return;
	for(x=0; x<dx; x++)
		drawop(t, Rect(x, 0, x+1, Dy(sr)), src, nil, Pt(sr.min.x+x*Dx(sr)/dx, sr.min.y), S);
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
	static Font *fs[Maxmon];
	static char *of[Maxmon];	/* the name of the one it is the bold of */
	Font *f;
	char *s, *p;
	int m;

	m = curmonn();
	f = fs[m];
	if(of[m] != nil && font->name != nil && strcmp(of[m], font->name) == 0)
		return f != nil? f : font;
	freefont(f);
	f = nil;
	free(of[m]);
	of[m] = estrdup(font->name != nil? font->name : "");
	if(font->name != nil && (p = strstr(font->name, "/GoRegular/")) != nil){
		s = smprint("%.*s/GoBold/%s", (int)(p-font->name), font->name, p+11);
		if(s != nil)
			f = openfontdpi(display, s, 0, 0);	/* the size it has */
		free(s);
	}
	fs[m] = f;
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

/* w's face, if it has one, on the foot of its tile r, half over it */
static void
tileicon(Image *o, Window *w, Rectangle r)
{
	Rectangle ir;
	int s, x;

	if(w->icon == nil)
		return;
	s = 2*labelfont()->height;
	if(s > Dx(r)/2)
		s = Dx(r)/2;
	if(s > 4*Labelgap)
		s = 4*Labelgap;	/* its foot stays clear of the label */
	x = (r.min.x+r.max.x)/2;
	ir = Rect(x-s/2, r.max.y-s*3/4, x-s/2+s, r.max.y+s/4);
	shrink(o, ir, w->icon, w->icon->r);
}

/*
 * Each monitor's overview: its window over the desktop, its tiles
 * and its row.  The row's layout is ov's, the monitor worked on.
 */
typedef struct Ov Ov;
struct Ov
{
	Image	*o;
	Window	*v[Maxwin];
	Rectangle	tr[Maxwin];
	int	n;
	int	nshown;	/* tiles of windows shown; the hidden after them */
	int	cols;
	int	cw;
	int	sel;
	Window	*was;		/* the fullscreen window on top before */
	Rectangle	orowr;		/* the row, labels and all */
	Rectangle	odeskm[Maxdesk];	/* the pictures */
	int	orowcw;		/* their labels' width */
};
static Ov	ovs[Maxmon];
static Ov	*ov = ovs;
#define	rowr	(ov->orowr)
#define	deskm	(ov->odeskm)
#define	rowcw	(ov->orowcw)

static Channel	*ovc;	/* chan(ulong): a window came or went */
static Window	*ovpick;	/* the window picked, as the tiles go */

/* a window came or went: its tile too, if Overview is up */
void
overviewnote(void)
{
	if(overviewing && ovc != nil)
		nbsendul(ovc, 1);
}

/* Overview over every window, the bars over it */
void
overviewtop(void)
{
	Mon *c;
	int m;

	c = curmon;
	for(m=0; m<nmon; m++){
		if(ovs[m].o == nil)
			continue;
		setmon(m);
		topwindow(ovs[m].o);
		if(bar != nil)
			topwindow(bar);
	}
	setmon(c-mon);
}

/* monitor m the one worked on, its overview too */
static void
setov(int m)
{
	setmon(m);
	ov = &ovs[curmonn()];
}

/* w hidden by Hide or the bar, not by being on a desktop not shown */
static int
ovhidden(Window *w)
{
	int j;

	for(j=0; j<nhidden; j++)
		if(hidden[j] == w)
			return !w->deskaway;
	return 0;
}

/* where w's tile is taken from: where it is, or was when hidden */
static Rectangle
ovsrc(Window *w)
{
	return Dx(w->screenr) > 0 ? w->screenr : w->i->r;
}

/* a hidden window's tile dimmed, so it stands apart from those shown */
static void
veil(Image *o, Rectangle r)
{
	static Image *v;
	static int vtheme = -1;

	if(vtheme != theme){
		freeimage(v);
		v = allocimage(display, Rect(0, 0, 1, 1), RGBA32, 1, theme == 0? 0x00000080 : 0x3434348C);
		vtheme = theme;
	}
	if(v != nil)
		draw(o, r, v, nil, ZP);
}

/*
 * the windows glide from where they are to their tiles (out) or
 * back, shrinking or growing on the way, easing in to rest, on every
 * monitor in the same frames; drawn off screen a frame at a time and
 * put up whole, by the clock, so a slow screen gets fewer frames, not
 * a longer glide
 */
/*
 * the tiles of windows gone since they were laid out left out, on
 * every monitor; how many
 */
static int
ovprune(void)
{
	Ov *o;
	int i, j, k, n;

	n = 0;
	for(o=ovs; o<ovs+nmon; o++)
		for(i=0; i<o->n; ){
			for(j=0; j<nwindow; j++)
				if(window[j] == o->v[i])
					break;
			if(j < nwindow && !o->v[i]->deleted && o->v[i]->i != nil){
				i++;
				continue;
			}
			for(k=i; k+1<o->n; k++){
				o->v[k] = o->v[k+1];
				o->tr[k] = o->tr[k+1];
			}
			o->n--;
			if(i < o->nshown)
				o->nshown--;
			if(o->sel > i || o->sel >= o->n)
				o->sel--;
			if(o->sel < 0)
				o->sel = 0;
			n++;
		}
	return n;
}

static void
glide(int out)
{
	Image *b[Maxmon];
	Rectangle r;
	vlong t0;
	int i, m, t, k;

	for(m=0; m<nmon; m++){
		setov(m);
		b[m] = nil;
		if(ov->o != nil)
			b[m] = allocimage(display, deskr, screen->chan, 0, DNofill);
	}
	t0 = nsec();
	for(;;){
		t = (nsec()-t0)/(Glidetime*1000LL);
		if(t > 1000)
			t = 1000;
		k = 1000 - (1000-t)*(1000-t)/1000;
		if(!out)
			k = 1000-k;
		for(m=0; m<nmon; m++){
			if(b[m] == nil)
				continue;
			setov(m);
			ovprune();
			overviewback(b[m], k);
			for(i=0; i<ov->n; i++){
				/* hidden ones not picked stay hidden: they go with the tiles */
				if(!out && i >= ov->nshown && ov->v[i] != ovpick)
					continue;
				r = between(ovsrc(ov->v[i]), ov->tr[i], k);
				shrink(b[m], r, ov->v[i]->i, ovsrc(ov->v[i]));
				if(i >= ov->nshown)
					veil(b[m], r);
			}
			barshade(b[m]);
			draw(ov->o, deskr, b[m], nil, deskr.min);
		}
		flushimage(display, 1);
		if(t == 1000)
			break;
		sleep(Glidestep);
	}
	for(m=0; m<nmon; m++)
		freeimage(b[m]);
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
Window*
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

/* picture d of the row, ringed if it is the current one */
static void
rowpict(Image *o, int d)
{
	deskpict(o, deskm[d], d);
	border(o, insetrect(deskm[d], -1), 1, role[DBorder], ZP);
	if(d == curdesk)
		ring(o, deskm[d], role[DFocus]);
}

/*
 * picture d of this monitor's row marked as where a tile dragged
 * would go, tinted and ringed as a desktop on the bar is; the one
 * marked before as it was; -1, none
 */
static void
rowmark(int d)
{
	static Image *tint;
	static int markd = -1, markm;
	int m;

	m = curmonn();
	if(d == markd && (d < 0 || m == markm))
		return;
	if(markd >= 0){
		setov(markm);
		if(ov->o != nil && markd < ndesk){
			unring(ov->o, deskm[markd]);
			rowpict(ov->o, markd);
			barshade(ov->o);
		}
		setov(m);
	}
	markd = -1;
	if(d >= 0 && ov->o != nil){
		if(tint == nil)
			tint = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x383838FF);
		draw(ov->o, deskm[d], role[DFocus], tint, ZP);
		ring(ov->o, deskm[d], role[DFocus]);
		markd = d;
		markm = m;
	}
	flushimage(display, 1);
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
		rowpict(o, d);
		if(deskfrom[d] == 0){
			snprint(buf, sizeof buf, "Desktop %d", ++k);
			s = buf;
		}else if((w = spacewin(d)) != nil)
			s = w->label;
		else
			s = "";
		label(o, s, deskm[d], rowcw, d == curdesk);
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
 * the place in the row p is over, for a picture dragged along it:
 * the picture there, else the nearer end
 */
static int
rowslot(Point p)
{
	int d;

	for(d=0; d<ndesk; d++)
		if(p.x < deskm[d].max.x + Rowgap/2)
			return d;
	return ndesk-1;
}

/*
 * the tiles for the windows shown on the desktop, bottom first, and
 * then its hidden ones, in a grid under the row; their number
 */
static int
tiles(void)
{
	Window *w, **v;
	Rectangle a, r, *tr;
	Point p;
	int i, n, cols, rows, cw, ch, dw, dh, sw, sh;

	v = ov->v;
	tr = ov->tr;
	rowlayout();
	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++){
		w = window[i];
		if(!w->deleted && w != wkeyboard && onmon(w) && w->desk == curdesk && Dx(w->screenr) > 0)
			v[n++] = w;
	}
	qsort(v, n, sizeof v[0], wtopcmp);
	ov->nshown = n;
	/*
	 * then the hidden ones, so they are found, not lost; not the
	 * kernel's prints, hidden from the start: the menus have them
	 */
	for(i=0; i<nhidden && n<Maxwin; i++){
		w = hidden[i];
		if(!w->deleted && w != wkeyboard && w != wkprint && !w->panel && onmon(w) && w->desk == curdesk && ovhidden(w) && w->i != nil)
			v[n++] = w;
	}
	for(cols=1; cols*cols<n; cols++)
		;
	rows = n > 0? (n+cols-1)/cols : 1;
	a = insetrect(deskr, 24);
	a.min.y = rowr.max.y;
	cw = Dx(a)/cols;
	ch = Dy(a)/rows;
	for(i=0; i<n; i++){
		w = v[i];
		r = ovsrc(w);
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
	ov->n = n;
	ov->cols = cols;
	ov->cw = cw;
	return n;
}

/* the tiles at rest, the selected one ringed, in o */
static void
canvas(Image *o)
{
	int i;

	overviewback(o, 1000);
	deskrow(o);
	for(i=0; i<ov->n; i++){
		shrink(o, ov->tr[i], ov->v[i]->i, ovsrc(ov->v[i]));
		if(i >= ov->nshown)
			veil(o, ov->tr[i]);
		border(o, insetrect(ov->tr[i], -1), 1, role[DBorder], ZP);
		tileicon(o, ov->v[i], ov->tr[i]);
		label(o, ov->v[i]->label, ov->tr[i], ov->cw, i == ov->sel);
	}
	if(ov->n > 0)
		ring(o, ov->tr[ov->sel], role[DFocus]);
	barshade(o);
}

/* the ring on the current window, else the top one shown, else the one hidden last */
static void
cursel(void)
{
	int i;

	ov->sel = (ov->nshown > 0? ov->nshown : ov->n) - 1;
	for(i=0; i<ov->n; i++)
		if(ov->v[i] == input)
			ov->sel = i;
	if(ov->sel < 0)
		ov->sel = 0;
}

/*
 * every monitor's overview again, after windows moved: its tiles
 * laid out anew and drawn at once, its window and bar on top
 */
static void
reoverview(void)
{
	int m;

	for(m=0; m<nmon; m++){
		setov(m);
		if(ov->o == nil)
			continue;
		tiles();
		cursel();
		topwindow(ov->o);
		if(bar != nil)
			topwindow(bar);
		canvas(ov->o);
	}
	barchanged();
	flushimage(display, 1);
}

/*
 * to desktop d under the overview: what the screen shows is held while
 * its windows are shown, under o, then the old tiles slide away as
 * the new come in
 */
static void
overviewdesk(int d)
{
	Image *a, *b, *o;
	Timer *tm;
	int dir;

	o = ov->o;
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
	tiles();
	cursel();
	if(a == nil || b == nil){
		canvas(o);
		comphold(0);
		flushimage(display, 1);
	}else{
		/* the row stays, its ring moved; the tiles under it slide */
		canvas(b);
		draw(o, rowr, b, nil, rowr.min);
		slide(o, Rect(deskr.min.x, rowr.max.y, deskr.max.x, deskr.max.y), a, b, dir, 0, 0);
	}
	freeimage(a);
	freeimage(b);
	barchanged();
}

/* the ring moved from tile osel to the selected one */
static void
reselect(int osel)
{
	if(ov->sel == osel)
		return;
	unring(ov->o, ov->tr[osel]);
	label(ov->o, ov->v[osel]->label, ov->tr[osel], ov->cw, 0);
	ring(ov->o, ov->tr[ov->sel], role[DFocus]);
	label(ov->o, ov->v[ov->sel]->label, ov->tr[ov->sel], ov->cw, 1);
	flushimage(display, 1);
}

/*
 * where a tile from monitor sm let go at p goes: a desktop of the
 * monitor under p (*dp, ndesk of it for a new one, -1 the one shown),
 * and that monitor; -1 if nowhere
 */
static int
tiledrop(Window *w, int sm, Point p, int *dp)
{
	int m, d;

	m = monat(p);
	setov(m);
	d = bardrag(w, p);
	bardrag(nil, ZP);
	if(d < 0 && (d = rowpick(p)) >= 0 && deskfrom[d] != 0)
		d = -1;
	if(d >= 0 && d < ndesk && d == w->desk && m == sm)
		d = -1;
	*dp = d;
	if(d >= 0)
		return m;
	if(m != sm && ptinrect(p, deskr))
		return m;
	return -1;
}

/* a tile dragged from the overview of monitor sm, let go: its window moved */
static void
tilemove(Window *w, int sm, Point p)
{
	int m, d;

	m = tiledrop(w, sm, p, &d);
	if(m < 0)
		return;
	if(m == sm){
		deskdrop(w, d);
		return;
	}
	setov(m);
	if(d == ndesk){
		if(ndesk >= Maxdesk)
			return;
		ndesk++;
	}
	monsend(w, m, d);
}

/*
 * picture d of monitor sm's row dragged from p: along the row it
 * takes the place it is let go at; a space let go on another monitor
 * goes there.  0 if it never moved, a click
 */
static int
rowdrag(int sm, int d, Point p)
{
	Rectangle r;
	Window *w;
	int moved, m;

	r = deskm[d];
	moved = 0;
	while(mouse->buttons & 1){
		if(abs(mouse->xy.x-p.x)+abs(mouse->xy.y-p.y) > 4)
			moved = 1;
		if(moved)
			drawborder(rectaddpt(r, subpt(mouse->xy, p)), sizecol);
		readmouse(mousectl);
	}
	drawborder(ZR, nil);
	if(!moved)
		return 0;
	m = monat(mouse->xy);
	setov(sm);
	if(m == sm){
		if(ptinrect(mouse->xy, rowr))
			deskorder(d, rowslot(mouse->xy));
	}else if((w = spacewin(d)) != nil)
		fullsend(w, m);
	reoverview();
	return 1;
}

/*
 * Delete at p, on monitor m: a tile's window goes, as from the menu;
 * a desktop or space in the row or on the bar, or a graph there, as
 * Delete on the bar does.  The screen is held while windows move
 */
static void
ovdelete(int m, Point p)
{
	Timer *tm;
	int i, d;

	d = barunder(p)? barmini(p) : rowpick(p);
	if(d < 0){
		if(barunder(p))
			bardelete(p);
		else for(i=0; i<ov->n; i++)
			if(ptinrect(p, ov->tr[i])){
				wsendctlmesg(ov->v[i], Deleted, ZR, nil);
				break;
			}
		return;
	}
	comphold(1);
	flushimage(display, 1);
	deskgone(d);
	tm = timerstart(3*Glidestep);
	recv(tm->c, nil);
	timerstop(tm);
	reoverview();
	comphold(0);
	flushimage(display, 1);
	setov(m);
}

void
overview(void)
{
	Window *pick, *w;
	Channel *k;
	Point p, dm, dw;
	int i, d, m, km, osel, super, moved, any;
	char *s;
	Rune c;
	Gesture g;
	Alt alts[5];
	Timer *tm;
	ulong u;
	Rectangle r, tr;

	km = monat(mouse->xy);
	any = 0;
	for(m=0; m<nmon; m++){
		setov(m);
		ov->o = nil;
		ov->was = topfull();
		if(tiles() > 0 || ndesk > 1)
			any = 1;
	}
	if(!any){
		setov(km);
		return;
	}
	for(m=0; m<nmon; m++){
		setov(m);
		ov->o = allocwindow(wscreen, deskr, Refbackup, DNofill);
		if(ov->o != nil && bar != nil)
			topwindow(bar);
	}
	riosetcursor(nil);
	glide(1);
	for(m=0; m<nmon; m++){
		setov(m);
		cursel();
		if(ov->o != nil)
			canvas(ov->o);
	}
	flushimage(display, 1);

	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	if(ovc == nil)
		ovc = chancreate(sizeof(ulong), 1);
	nbrecvul(ovc);
	overviewing = 1;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].c = gestc;
	alts[2].v = &g;
	alts[2].op = CHANRCV;
	alts[3].c = ovc;
	alts[3].v = &u;
	alts[3].op = CHANRCV;
	alts[4].op = CHANEND;
	pick = nil;
	super = 0;
	for(;;){
		i = alt(alts);
		/* windows that went meanwhile */
		if(ovprune() > 0)
			reoverview();
		switch(i){
		case 3:
			/* a new window: once it has drawn */
			tm = timerstart(3*Glidestep);
			recv(tm->c, nil);
			timerstop(tm);
			reoverview();
			continue;
		case 2:
			/* three fingers: down leaves, sideways another desktop */
			setov(km);
			if(ov->o == nil)
				continue;
			switch(gestend(&g)){
			case 'd':
				goto Out;
			case 'n':
				if(curdesk+1 < ndesk)
					overviewdesk(curdesk+1);
				break;
			case 'p':
				if(curdesk > 0)
					overviewdesk(curdesk-1);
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
			setov(km);
			if(ov->o == nil){
				if(c == Kesc)
					goto Out;
				continue;
			}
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
					overviewdesk(d);
				continue;
			}
			if(c == Kdel && !superdown){
				ovdelete(km, mouse->xy);
				continue;
			}
			if(ov->n == 0){
				if(c == Kesc || c == '\n')
					goto Out;
				continue;
			}
			osel = ov->sel;
			switch(c){
			case Kesc:
				goto Out;
			case '\n':
				pick = ov->v[ov->sel];
				goto Out;
			case '\t':
				super = superdown;
				ov->sel = (ov->sel + (shiftdown? 1 : ov->n-1)) % ov->n;
				break;
			case Kleft:
				if(ov->sel%ov->cols > 0)
					ov->sel--;
				break;
			case Kright:
				if(ov->sel%ov->cols < ov->cols-1 && ov->sel+1 < ov->n)
					ov->sel++;
				break;
			case Kup:
				if(ov->sel >= ov->cols)
					ov->sel -= ov->cols;
				break;
			case Kdown:
				if(ov->sel+ov->cols < ov->n)
					ov->sel += ov->cols;
				break;
			}
			reselect(osel);
			continue;
		}
		/* the keys go to the monitor the pointer is on */
		km = monat(mouse->xy);
		setov(km);
		if((mouse->buttons & 1) == 0 || ov->o == nil)
			continue;
		if(ptinrect(mouse->xy, tilesr))
			break;
		/* +: a new desktop, gone to */
		if(barplus(mouse->xy)){
			if(ndesk < Maxdesk){
				ndesk++;
				overviewdesk(ndesk-1);
			}
			while(mouse->buttons)
				readmouse(mousectl);
			continue;
		}
		/* a desktop on the bar: its windows */
		if((d = barmini(mouse->xy)) >= 0){
			if(d != curdesk)
				overviewdesk(d);
			while(mouse->buttons)
				readmouse(mousectl);
			continue;
		}
		/* one in the row: its windows, or dragged, moved */
		if((d = rowpick(mouse->xy)) >= 0){
			if(!rowdrag(km, d, mouse->xy)){
				setov(km);
				if(d != curdesk)
					overviewdesk(d);
			}
			continue;
		}
		for(i=0; i<ov->n; i++)
			if(ptinrect(mouse->xy, ov->tr[i]))
				break;
		if(i == ov->n)
			continue;
		/* a hidden window's tile is picked, not dragged */
		if(i >= ov->nshown){
			w = ov->v[i];
			tr = ov->tr[i];
			while(mouse->buttons)
				readmouse(mousectl);
			if(ptinrect(mouse->xy, tr)){
				pick = w;
				break;
			}
			continue;
		}
		/* a click picks the tile; dragged, it moves */
		w = ov->v[i];
		tr = ov->tr[i];
		p = mouse->xy;
		m = km;
		moved = 0;
		while(mouse->buttons & 1){
			if(abs(mouse->xy.x-p.x)+abs(mouse->xy.y-p.y) > 4)
				moved = 1;
			for(i=0; i<nwindow && window[i]!=w; i++)
				;
			if(i == nwindow)
				moved = 1;	/* it ended: a drop does nothing */
			else if(moved){
				/* the bar under the pointer shows where it would go */
				if(monat(mouse->xy) != m){
					setov(m);
					bardrag(nil, ZP);
					m = monat(mouse->xy);
				}
				setov(m);
				bardrag(w, mouse->xy);
				d = rowpick(mouse->xy);
				if(d >= 0 && (deskfrom[d] != 0 || d == w->desk && m == km))
					d = -1;
				rowmark(d);
				if(barunder(mouse->xy)){
					/* held as the tile is, the window's size */
					dw = subpt(w->screenr.max, w->screenr.min);
					dm = subpt(p, tr.min);
					dm = Pt(dm.x*dw.x/Dx(tr), dm.y*dw.y/Dy(tr));
					drawborder(barsize(mouse->xy, dm, dw), sizecol);
				}else if(ptinrect(mouse->xy, rowr)){
					/* as small as in the pictures, the mouse in its middle */
					r = minirect(deskm[0], w->screenr);
					r = rectaddpt(r, subpt(mouse->xy, divpt(addpt(r.min, r.max), 2)));
					drawborder(r, sizecol);
				}else
					drawborder(rectaddpt(tr, subpt(mouse->xy, p)), sizecol);
			}
			readmouse(mousectl);
		}
		setov(m);
		rowmark(-1);
		if(!moved){
			pick = w;
			break;
		}
		drawborder(ZR, nil);
		for(i=0; i<nwindow; i++)
			if(window[i] == w && !w->deleted)
				tilemove(w, km, mouse->xy);
		reoverview();
	}
Out:
	kbdgrab = nil;
	overviewing = 0;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	ovpick = pick;
	glide(0);
	ovpick = nil;
	for(m=0; m<nmon; m++){
		setov(m);
		freeimage(ov->o);
		ov->o = nil;
	}
	flushimage(display, 1);
	while(mouse->buttons)
		readmouse(mousectl);
	for(i=0; i<nwindow; i++)
		if(window[i] == pick && !pick->deleted){
			if(ovhidden(pick)){
				/* back where it was, on its monitor */
				setov(pick->mon);
				wunhide(pick);
			}else
				wmakecurrent(pick);
		}
	for(m=0; m<nmon; m++){
		setov(m);
		barpeek(ov->was);
	}
	setov(monat(mouse->xy));
}
