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
	Model	= 2*Radius+Tile,	/* the window a shadow image is the shadow of */
	Barshadow	= 12,	/* how far the bar's shadow reaches */
};

static struct
{
	int	out;		/* how far it reaches out */
	int	dy;		/* how far down it falls */
	int	weight;	/* its alpha over the theme's, in eighths */
} shadows[2] = {
	{ 10, 3, 8 },
	{ 18, 6, 12 },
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
static Image	*shadow[2];
static Image	*barshadow;
static Image	*edge[Nedge];

/* a disc of radius Radius in a 2Radius square, 4×4 samples a pixel */
static Image*
mkmask(void)
{
	uchar buf[2*Radius*2*Radius];
	int x, y, i, j, n, dx, dy;
	Image *m;

	for(y=0; y<2*Radius; y++)
		for(x=0; x<2*Radius; x++){
			n = 0;
			for(j=0; j<4; j++)
				for(i=0; i<4; i++){
					dx = 8*x + 2*i + 1 - 8*Radius;
					dy = 8*y + 2*j + 1 - 8*Radius;
					if(dx*dx + dy*dy <= 64*Radius*Radius)
						n++;
				}
			buf[y*2*Radius + x] = n*255/16;
		}
	m = allocimage(display, Rect(0, 0, 2*Radius, 2*Radius), GREY8, 0, DBlack);
	if(m == nil)
		return nil;
	loadimage(m, m->r, buf, sizeof buf);
	return m;
}

/*
 * the shadow of the model window [0,Model)², corners of Radius,
 * dropped dy and blurred out, as black with alpha a at most
 */
static void
loadshadow(Image *s, int out, int dy, int a)
{
	uchar *buf, *p;
	int x, y, w, h;
	double px, py, qx, qy, d, f, half;

	w = Dx(s->r);
	h = Dy(s->r);
	buf = emalloc(w*h*4);
	half = Model/2.0;
	p = buf;
	for(y=s->r.min.y; y<s->r.max.y; y++)
		for(x=s->r.min.x; x<s->r.max.x; x++){
			px = x + 0.5;
			py = y + 0.5;
			qx = fabs(px - half) - (half - Radius);
			qy = fabs(py - half - dy) - (half - Radius);
			d = sqrt((qx>0? qx*qx : 0) + (qy>0? qy*qy : 0)) - Radius;
			if(qx < 0 && qy < 0)
				d = (qx > qy? qx : qy) - Radius;
			if(d <= 0)
				f = 1;
			else if(d >= out)
				f = 0;
			else
				f = (1 - d/out)*(1 - d/out);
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
 * it, but round: each line goes through the disc moved in by its
 * distance from the edge (d is the way in); inside the border the
 * image is clear, so the window shows through
 */
static void
paintcorner(Image *e, Point q, Point d, Image *outer, Image *mid)
{
	Rectangle r;

	r = Rpt(q, addpt(q, Pt(Radius, Radius)));
	draw(e, r, outer, nil, ZP);
	if(mid != nil)
		gendraw(e, r, mid, ZP, cmask, subpt(q, d));
	gendraw(e, r, role[DBorder], ZP, cmask, subpt(q, mulpt(d, Selborder-1)));
	gendrawop(e, r, display->black, ZP, cmask, subpt(q, mulpt(d, Selborder)), DoutS);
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
	int i, a;

	if(barshadow != nil)
		loadbarshadow(barshadow, theme == 0? 0x73 : 0x40);

	for(i=0; i<2; i++){
		if(shadow[i] == nil)
			continue;
		a = (themeshadow() & 0xFF) * shadows[i].weight / 8;
		if(a > 0xFF)
			a = 0xFF;
		loadshadow(shadow[i], shadows[i].out, shadows[i].dy, a);
	}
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
	int i, o, dy, rc;

	if(cmask == nil){
		cmask = mkmask();
		for(i=0; i<2; i++){
			o = shadows[i].out;
			dy = shadows[i].dy;
			shadow[i] = allocimage(display, Rect(-o, -o+dy, Model+o, Model+o+dy), RGBA32, 0, DTransparent);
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
	int e;

	if(w == nil || w->deleted || w->i == nil)
		return;
	if(w->fullscreen){
		mark(w->i, Kplain, nil);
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
	mark(w->i, w==input? Ktop : Kshadow, edge[e]);
}
