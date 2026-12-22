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
 * Rounded corners and shadows, drawn by devdraw from images riva
 * makes once: a corner mask, a disc whose quarters are the four
 * corners; two shadows, one for windows and a heavier one for the
 * current window; the bar's, a column that fades going down; and
 * the corners of the border, one image for each
 * look of it, which devdraw draws over each window's corners so
 * what the program paints there does not cover them.  'K' hands
 * over the first four for the screen; 'k' says how to draw each
 * window and with which corners.  An old devdraw refuses 'K', and
 * riva stays square.
 */

enum
{
	Radius	= 8,		/* of the corners */
	Tile	= 32,		/* a shadow's edges are drawn this much at a time */
	Barshadow	= 24,	/* how far the bar's shadow reaches */
};

/*
 * a window's shadow is black blurred by a gaussian of deviation
 * dev, fallen dy, reaching out 5dev/2, as strong as alpha[theme]
 */
static struct
{
	int	dev;
	int	dy;
	int	alpha[2];	/* dark, light */
} shadows[2] = {
	{ 12, 8, { 0x94, 0x4D } },
	{ 24, 16, { 0xD9, 0x85 } },
};

enum	/* looks of the border */
{
	Eother,
	Ecur,
	Ehold,
	Eholdcur,
	Elit,		/* all of it in the focus colour */
	Nedge,
};

static Image	*cmask;
static Image	*ring[Selborder+1];	/* discs round cmask's centre, radius Radius-k */
static Image	*shadow[2];
static Image	*barshadow;
static Image	*edge[Nedge];

/*
 * a disc of radius rad round the middle of a 2Radius square, each
 * pixel the share of it inside, from 16×16 samples
 */
static Image*
mkmask(int rad)
{
	uchar buf[2*Radius*2*Radius];
	int x, y, i, j, n, dx, dy;
	Image *m;

	for(y=0; y<2*Radius; y++)
		for(x=0; x<2*Radius; x++){
			n = 0;
			for(j=0; j<16; j++)
				for(i=0; i<16; i++){
					dx = 32*x + 2*i + 1 - 32*Radius;
					dy = 32*y + 2*j + 1 - 32*Radius;
					if(dx*dx + dy*dy <= 1024*rad*rad)
						n++;
				}
			buf[y*2*Radius + x] = (n*255+128)/256;
		}
	m = allocimage(display, Rect(0, 0, 2*Radius, 2*Radius), GREY8, 0, DBlack);
	if(m == nil)
		return nil;
	loadimage(m, m->r, buf, sizeof buf);
	return m;
}

/* how far a shadow reaches out, and its model window's size */
static int
reach(int i)
{
	return 5*shadows[i].dev/2;
}

static int
model(int i)
{
	return 2*(reach(i) > Radius? reach(i) : Radius) + Tile;
}

/* the share of a gaussian of deviation dev up to x, near enough */
static double
cum(double x, double dev)
{
	return 1/(1 + exp(-1.702*x/dev));
}

/*
 * the shadow of the model window [0,n)², its edges blurred by dev
 * and dropped dy, as black with alpha a at most: across and down the
 * blur of a square is the product of the blurs of its two sides
 */
static void
loadshadow(Image *s, int n, int dev, int dy, int a)
{
	uchar *buf, *p;
	int x, y, w, h;
	double px, py, f;

	w = Dx(s->r);
	h = Dy(s->r);
	buf = emalloc(w*h*4);
	p = buf;
	for(y=s->r.min.y; y<s->r.max.y; y++)
		for(x=s->r.min.x; x<s->r.max.x; x++){
			px = x + 0.5;
			py = y + 0.5 - dy;
			f = cum(px, dev) * cum(n-px, dev) * cum(py, dev) * cum(n-py, dev);
			p[0] = a*f;	/* RGBA32: a, b, g, r */
			p[1] = 0;
			p[2] = 0;
			p[3] = 0;
			p += 4;
		}
	loadimage(s, s->r, buf, w*h*4);
	free(buf);
}

/*
 * one corner of the border, in the quarter q of e: as wborder draws
 * it, but round: the line k in from the edge goes round the circle
 * of radius Radius-k about the corner's centre, as the window's own
 * outline does about it; inside the border the image is clear, so
 * the window shows through
 */
static void
paintcorner(Image *e, Point q, Point, Image *outer, Image *mid)
{
	Rectangle r;

	r = Rpt(q, addpt(q, Pt(Radius, Radius)));
	draw(e, r, outer, nil, ZP);
	if(mid != nil)
		gendraw(e, r, mid, ZP, ring[1], q);
	gendraw(e, r, role[DBorder], ZP, ring[Selborder-1], q);
	gendrawop(e, r, display->black, ZP, ring[Selborder], q, DoutS);
}

static void
paintedge(Image *e, int g, int focus, int lit)
{
	Image *top, *bot, *topmid, *botmid;

	top = bot = role[DBorder];
	topmid = grad[g][0];
	botmid = grad[g][Nband-1];
	if(focus){
		bot = role[DFocus];
		botmid = nil;
	}
	if(lit){
		top = role[DFocus];
		topmid = nil;
	}
	draw(e, e->r, display->transparent, nil, ZP);
	paintcorner(e, Pt(0, 0), Pt(1, 1), top, topmid);
	paintcorner(e, Pt(Radius, 0), Pt(-1, 1), top, topmid);
	paintcorner(e, Pt(0, Radius), Pt(1, -1), bot, botmid);
	paintcorner(e, Pt(Radius, Radius), Pt(-1, -1), bot, botmid);
}

/* the bar's shadow: black from alpha a down to none */
static void
loadbarshadow(Image *s, int a)
{
	uchar buf[4*Barshadow];
	int y;
	double f;

	for(y=0; y<Barshadow; y++){
		f = 1 - (y+0.5)/Barshadow;
		buf[4*y] = a*f*f;	/* RGBA32: a, b, g, r */
		buf[4*y+1] = 0;
		buf[4*y+2] = 0;
		buf[4*y+3] = 0;
	}
	loadimage(s, s->r, buf, sizeof buf);
}

/* the shadows and corners in the theme's colours */
void
compshadows(void)
{
	int i;

	if(barshadow != nil)
		loadbarshadow(barshadow, theme == 0? 0x94 : 0x52);

	for(i=0; i<2; i++)
		if(shadow[i] != nil)
			loadshadow(shadow[i], model(i), shadows[i].dev, shadows[i].dy, shadows[i].alpha[theme]);
	if(cmask == nil)
		return;
	for(i=0; i<Nedge; i++)
		if(edge[i] == nil)
			return;
	paintedge(edge[Eother], Gother, 0, 0);
	paintedge(edge[Ecur], Gcur, 1, 0);
	paintedge(edge[Ehold], Ghold, 0, 0);
	paintedge(edge[Eholdcur], Ghold, 1, 0);
	paintedge(edge[Elit], Gcur, 1, 1);
}

/* after allocscreen: hand devdraw the images for wscreen */
void
compinit(void)
{
	int i, o, dy, n, rc;
	Image *t;

	if(cmask == nil){
		for(i=0; i<=Selborder; i++)
			ring[i] = mkmask(Radius-i);
		cmask = ring[0];
		for(i=0; i<2; i++){
			o = reach(i);
			dy = shadows[i].dy;
			n = model(i);
			shadow[i] = allocimage(display, Rect(-o, -o+dy, n+o, n+o+dy), RGBA32, 0, DTransparent);
		}
		barshadow = allocimage(display, Rect(0, 0, 1, Barshadow), RGBA32, 1, DTransparent);
		for(i=0; i<Nedge; i++)
			edge[i] = allocimage(display, Rect(0, 0, 2*Radius, 2*Radius), RGBA32, 0, DTransparent);
		compshadows();
	}
	composing = 0;
	if(cmask == nil || shadow[0] == nil || shadow[1] == nil || barshadow == nil)
		return;
	for(i=0; i<Nedge; i++)
		if(edge[i] == nil)
			return;
	if(flushimage(display, 0) < 0)
		return;
	_lockdisplay(display);
	rc = drawcmd(display, "blllll", 'K', wscreen->id, cmask->id, shadow[0]->id, shadow[1]->id, barshadow->id);
	_unlockdisplay(display);
	if(rc < 0 || flushimage(display, 0) < 0){
		fprint(2, "riva: no compositing: %r\n");
		return;
	}
	composing = 1;
	/* a devdraw that composes into images too */
	t = allocimage(display, Rpt(screen->r.min, addpt(screen->r.min, Pt(1, 1))), screen->chan, 0, DNofill);
	if(t == nil)
		return;
	_lockdisplay(display);
	rc = drawcmd(display, "blllb", 'J', t->id, wscreen->id, 0, 1);
	_unlockdisplay(display);
	if(rc >= 0 && flushimage(display, 0) >= 0)
		composing = 2;
	freeimage(t);
	/*
	 * a devdraw that leaves out a fullscreen window's border, which
	 * may be over the next monitor; an older one keeps it, Kplain
	 */
	compfull = 0;
	t = allocwindow(wscreen, Rpt(screen->r.min, addpt(screen->r.min, Pt(1, 1))), Refbackup, DNofill);
	if(t == nil)
		return;
	_lockdisplay(display);
	rc = drawcmd(display, "blbl", 'k', t->id, Kfull, 0);
	_unlockdisplay(display);
	if(rc >= 0 && flushimage(display, 0) >= 0)
		compfull = 1;
	freeimage(t);
}

/*
 * the screen as devdraw composes it, into dst (in the screen's
 * coordinates), leaving out window skip and, if nobar, the bar's
 * shadow; -1 if devdraw cannot
 */
int
composeto(Image *dst, Image *skip, int nobar)
{
	int rc;

	if(composing < 2)
		return -1;
	_lockdisplay(display);
	rc = drawcmd(display, "blllb", 'J', dst->id, wscreen->id, skip!=nil? skip->id : 0, nobar!=0);
	_unlockdisplay(display);
	return rc;
}

/* hold what the screen shows, for at most a second, or let it go */
void
comphold(int on)
{
	if(composing < 2)
		return;
	_lockdisplay(display);
	drawcmd(display, "blllb", 'J', 0, wscreen->id, 0, on? 2 : 4);
	_unlockdisplay(display);
}

/* the screen held until the program of window i has drawn and flushed */
void
compholdfor(Image *i)
{
	if(composing < 2)
		return;
	_lockdisplay(display);
	drawcmd(display, "blllb", 'J', 0, wscreen->id, i->id, 2|8);
	_unlockdisplay(display);
}

/* the bar's shadow over dst, along the top of the desktop */
void
barshade(Image *dst)
{
	Rectangle r;

	if(!composing || barshadow == nil || nobar)
		return;
	r = Rect(curmon->r.min.x, deskr.min.y, curmon->r.max.x, deskr.min.y+Barshadow);
	draw(dst, r, barshadow, nil, ZP);
}

/* the radius of windows' corners: 0 if square */
int
cornerradius(void)
{
	if(!composing || cmask == nil)
		return 0;
	return Radius;
}

/*
 * in dst, a cornerradius() square on the screen, corner c (0 top
 * left, 1 top right, 2 bottom left, 3 bottom right) of a ring wid
 * wide round a window, over what the screen shows there
 */
void
ringcorner(Image *dst, int c, Image *col, int wid)
{
	Rectangle r;
	Point q, d;

	r = dst->r;
	q = Pt(c&1? Radius : 0, c&2? Radius : 0);
	d = Pt(c&1? -1 : 1, c&2? -1 : 1);
	draw(dst, r, screen, nil, r.min);
	gendraw(dst, r, col, ZP, cmask, q);
	gendraw(dst, r, screen, r.min, cmask, subpt(q, mulpt(d, wid)));
}

/* how devdraw is to draw window image i: Kplain, Kshadow, Ktop or Kbar, with corners e */
static void
mark(Image *i, int how, Image *e)
{
	if(!composing || i == nil || i->screen == nil)
		return;
	_lockdisplay(display);
	drawcmd(display, "blbl", 'k', i->id, how, e!=nil? e->id : 0);
	_unlockdisplay(display);
}

void
compmark(Image *i, int how)
{
	mark(i, how, nil);
}

void
wcomp(Window *w)
{
	if(w != nil)
		wcompimage(w, w->i);
}

/*
 * image i drawn by devdraw as w's: before w has it, a new image
 * shows round from its first frame
 */
void
wcompimage(Window *w, Image *i)
{
	int e;

	if(w == nil || w->deleted || i == nil)
		return;
	if(w->fullscreen){
		mark(i, compfull? Kfull : Kplain, nil);
		return;
	}
	switch(wgrad(w)){
	case Ghold:
		e = w==input? Eholdcur : Ehold;
		break;
	case Gcur:
		e = Ecur;
		break;
	default:
		e = Eother;
	}
	if(w->lit == 1)
		e = Elit;
	else if(w->lit > 1)
		e = Ecur;
	mark(i, w==input? Ktop : Kshadow, edge[e]);
}
