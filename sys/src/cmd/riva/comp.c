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
 * corners, and two shadows, one for windows and a heavier one for
 * the current window.  'K' hands them over for the screen; 'k' says
 * how to draw each window.  An old devdraw refuses 'K', and riva
 * stays square.
 */

enum
{
	Radius	= 8,		/* of the corners */
	Tile	= 32,		/* a shadow's edges are drawn this much at a time */
	Model	= 2*Radius+Tile,	/* the window a shadow image is the shadow of */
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

static Image	*cmask;
static Image	*cscratch;	/* a corner of a window, kept while its border is drawn */
static Image	*shadow[2];

static int
sendk(Image *i, int how)
{
	int rc;

	_lockdisplay(display);
	rc = drawcmd(display, "blb", 'k', i->id, how);
	_unlockdisplay(display);
	return rc;
}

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

/* the shadows in the theme's darkness */
void
compshadows(void)
{
	int i, a;

	for(i=0; i<2; i++){
		if(shadow[i] == nil)
			continue;
		a = (themeshadow() & 0xFF) * shadows[i].weight / 8;
		if(a > 0xFF)
			a = 0xFF;
		loadshadow(shadow[i], shadows[i].out, shadows[i].dy, a);
	}
}

/* after allocscreen: hand devdraw the images for wscreen */
void
compinit(void)
{
	int i, o, dy, rc;

	if(cmask == nil){
		cmask = mkmask();
		cscratch = allocimage(display, Rect(0, 0, Radius, Radius), screen->chan, 0, DNofill);
		for(i=0; i<2; i++){
			o = shadows[i].out;
			dy = shadows[i].dy;
			shadow[i] = allocimage(display, Rect(-o, -o+dy, Model+o, Model+o+dy), RGBA32, 0, DTransparent);
		}
		compshadows();
	}
	composing = 0;
	if(cmask == nil || cscratch == nil || shadow[0] == nil || shadow[1] == nil)
		return;
	if(flushimage(display, 0) < 0)
		return;
	_lockdisplay(display);
	rc = drawcmd(display, "bllll", 'K', wscreen->id, cmask->id, shadow[0]->id, shadow[1]->id);
	_unlockdisplay(display);
	if(rc < 0 || flushimage(display, 0) < 0){
		fprint(2, "riva: no compositing: %r\n");
		return;
	}
	composing = 1;
}

/*
 * a corner of w's border, rounded to follow devdraw's cut: c is the
 * corner's square, mp the mask's quarter for it, d the way in.
 * Each colour goes through the disc moved in by k; what the program
 * drew is put back through the disc moved in by the whole border.
 */
static void
corner(Window *w, Rectangle c, Point mp, Point d, Image *edge)
{
	draw(cscratch, cscratch->r, w->i, nil, c.min);
	if(edge == role[DFocus])
		draw(w->i, c, edge, nil, ZP);	/* the focus mark is the outside */
	else{
		draw(w->i, c, role[DBorder], nil, ZP);
		gendraw(w->i, c, edge, ZP, cmask, subpt(mp, d));
	}
	gendraw(w->i, c, role[DBorder], ZP, cmask, subpt(mp, mulpt(d, Selborder-1)));
	gendraw(w->i, c, cscratch, ZP, cmask, subpt(mp, mulpt(d, Selborder)));
}

void
wcorners(Window *w)
{
	Rectangle r;
	Image *top, *bot;
	int g;

	if(!composing || w->fullscreen || w->i == nil)
		return;
	r = w->i->r;
	if(Dx(r) < 2*Radius || Dy(r) < 2*Radius)
		return;
	g = wgrad(w);
	top = grad[g][0];
	bot = grad[g][Nband-1];
	if(w == input)
		bot = role[DFocus];
	corner(w, Rect(r.min.x, r.min.y, r.min.x+Radius, r.min.y+Radius), Pt(0, 0), Pt(1, 1), top);
	corner(w, Rect(r.max.x-Radius, r.min.y, r.max.x, r.min.y+Radius), Pt(Radius, 0), Pt(-1, 1), top);
	corner(w, Rect(r.min.x, r.max.y-Radius, r.min.x+Radius, r.max.y), Pt(0, Radius), Pt(1, -1), bot);
	corner(w, Rect(r.max.x-Radius, r.max.y-Radius, r.max.x, r.max.y), Pt(Radius, Radius), Pt(-1, -1), bot);
}

/* how devdraw is to draw window image i: Kplain, Kshadow or Ktop */
void
compmark(Image *i, int how)
{
	if(composing && i != nil && i->screen != nil)
		sendk(i, how);
}

void
wcomp(Window *w)
{
	int how;

	if(w == nil || w->deleted || w->i == nil)
		return;
	how = Kshadow;
	if(w->fullscreen)
		how = Kplain;
	else if(w == input)
		how = Ktop;
	compmark(w->i, how);
}
