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
 * Fingers' gestures on a touch screen or pad.  riva asks /dev/mouse
 * for them, so its reader gets g messages besides m and r: the phase,
 * the fingers and the travel since the gesture began, in pixels.
 *
 * Two fingers scroll the window they began on, to the end: one whose
 * program asked for gestures gets them as they are, another's gets
 * the clicks of a wheel, and the text of one without a program for
 * the mouse is scrolled here.
 *
 * Three are riva's and windows never see them.  Sideways, the desktop slides with the
 * fingers to the one on that side, and on to it when let go a third
 * of the screen along or flicked, else back.  Up brings Overview,
 * down takes it away, as soon as the fingers have gone a twentieth
 * of the screen, without waiting for them to be let go.  The axis is
 * the one the fingers first go 20 pixels along.
 */

enum
{
	Axis	= 20,	/* pixels of travel that choose the axis */
	Vert	= 20,	/* up or down a twentieth of the screen: Overview */
	Flick	= 100,	/* ms the speed at the end is taken over */
	Npast	= 16,
	Click	= 28,	/* pixels two fingers go for a wheel's click */
};

enum
{
	Gnone,
	Gwait,	/* begun, no axis yet */
	Gslide,	/* sideways, the slide held */
	Gjump,	/* sideways, no slide to show: a switch at the end */
	Gvert,	/* up or down */
	Gignore,	/* nowhere to go: till the next one */
};

static struct
{
	int	state;
	int	dir;	/* 1: to the desktop on the right */
	Slide	s;
	Gesture	past[Npast];	/* the last moves, for the speed at the end */
	int	npast;
} gs;

static struct
{
	Window	*w;	/* under the fingers, nil if none */
	int	y;	/* travel done with */
	int	on;	/* begun and not ended */
	int	stop;	/* end what momentum is left */
} sc;

/* the wheel's clicks for the travel, to w or to riva's own reader */
static void
wheel(Window *w, Gesture *g)
{
	Channel *c;
	Mouse m;
	int b;

	if(g->phase != 'm')
		return;
	for(; abs(g->d.y - sc.y) >= Click; sc.y += b==8? Click: -Click){
		if(mouse->buttons != 0)
			return;
		b = g->d.y > sc.y? 8: 16;
		m = mousectl->Mouse;
		c = mousectl->c;
		if(w != nil){
			if(w->deleted || w->i == nil)
				return;
			m.xy = addpt(m.xy, subpt(w->i->r.min, w->screenr.min));
			c = w->mc.c;
		}
		m.buttons = b;
		send(c, &m);
		m.buttons = 0;
		send(c, &m);
	}
}

/* g to w's program; moves not yet read are the newest one */
static void
wgesture(Window *w, Gesture *g)
{
	Mouseinfo *mi;
	Gesture *q;
	Mouse m;

	mi = &w->mouse;
	if(g->phase == 'b' && mouse->buttons == 0){
		/* it may not be the current window and not know where the mouse is */
		m = mousectl->Mouse;
		m.xy = addpt(m.xy, subpt(w->i->r.min, w->screenr.min));
		send(w->mc.c, &m);
	}
	q = &mi->gq[(mi->gwi-1) % nelem(mi->gq)];
	if(mi->gwi != mi->gri && q->phase == g->phase && g->phase != 'b')
		*q = *g;
	else if(mi->gwi - mi->gri < nelem(mi->gq))
		mi->gq[mi->gwi++ % nelem(mi->gq)] = *g;
	nbsendul(w->gestc, 1);
}

static void
scrolldone(void)
{
	Window *w;

	w = sc.w;
	sc.w = nil;
	sc.on = FALSE;
	if(w != nil)
		wclose(w);
}

static void
scroll2(Gesture *g)
{
	Window *w;

	if(g->phase == 'b'){
		scrolldone();
		sc.on = TRUE;
		sc.stop = FALSE;
		sc.y = 0;
		if(mousefree && !barunder(mouse->xy) && (w = wpointto(mouse->xy)) != nil){
			incref(w);
			sc.w = w;
		}
	}
	if(!sc.on)
		return;
	if(g->phase == 'f' && sc.stop)
		g->phase = 'e';
	w = sc.w;
	if(w == nil)
		wheel(nil, g);
	else if(!w->deleted && w->i != nil){
		if(!w->mouseopen){
			w->scrolly += g->d.y - sc.y;
			if(g->phase == 'b')
				w->scrolly = 0;
			sc.y = g->d.y;
			nbsendul(w->gestc, 1);
		}else if(w->mouse.gestures)
			wgesture(w, g);
		else
			wheel(w, g);
	}
	if(g->phase == 'e' || g->phase == 'c')
		scrolldone();
}

/* a button or a key: the text stays where it is */
void
scrollstop(void)
{
	sc.stop = TRUE;
}

static void
gestthread(void*)
{
	Gesture g;

	threadsetname("gestthread");
	for(;;){
		recv(mousectl->gestc, &g);
		if(g.n == 2)
			scroll2(&g);
		else
			nbsend(gestc, &g);
	}
}

void
gestinit(void)
{
	gestc = chancreate(sizeof(Gesture), 64);
	threadcreate(gestthread, nil, STACK);
}

/* the fingers' speed along x at the end, pixels a second */
static int
speed(Gesture *g)
{
	Gesture *p;
	int i, n;

	p = nil;
	n = gs.npast < Npast? gs.npast : Npast;
	for(i=0; i<n; i++){
		p = &gs.past[(gs.npast-1-i) % Npast];
		if(g->msec - p->msec >= Flick || i == Npast-1)
			break;
	}
	if(p == nil || g->msec == p->msec)
		return 0;
	return (g->d.x - p->d.x)*1000 / (long)(g->msec - p->msec);
}

/* on to the next desktop when let go here */
static int
goeson(Gesture *g)
{
	int w;

	w = Dx(curmon->r);
	return -gs.dir*g->d.x > w/3 || -gs.dir*speed(g) > w/2;
}

static void
gestdone(void)
{
	if(gs.state == Gslide)
		slideend(&gs.s, 0);
	gs.state = Gnone;
	gs.npast = 0;
}

/* a gesture's message, outside Overview */
void
gesture(Gesture *g)
{
	Window *t;
	int ax, ay;

	if(g->n != 3)
		return;
	switch(g->phase){
	case 'b':
		gestdone();
		/*
		 * a button held, as in a selection, belongs to the window
		 * that has it: switching desktops under it would wait on
		 * that window as it waits on the mouse
		 */
		gs.state = mouse->buttons? Gignore : Gwait;
		return;
	case 'c':
		gestdone();
		return;
	}
	/* pressed since it began: as if held from the start */
	if(mouse->buttons && (gs.state == Gwait || gs.state == Gjump || gs.state == Gvert))
		gs.state = Gignore;
	if(gs.state == Gnone || gs.state == Gignore){
		if(g->phase == 'e')
			gs.state = Gnone;
		return;
	}
	gs.past[gs.npast++ % Npast] = *g;
	ax = abs(g->d.x);
	ay = abs(g->d.y);
	if(gs.state == Gwait && (ax > Axis || ay > Axis)){
		if(ay > ax)
			gs.state = Gvert;
		else{
			gs.dir = g->d.x < 0? 1 : -1;
			if(curdesk+gs.dir < 0 || curdesk+gs.dir >= ndesk)
				gs.state = Gignore;
			else if(slidestart(&gs.s, curdesk+gs.dir))
				gs.state = Gslide;
			else
				gs.state = Gjump;
		}
	}
	if(gs.state == Gvert && -g->d.y > Dy(curmon->r)/Vert && ay > ax){
		/* far enough up: Overview at once, the rest of it ignored */
		gs.state = Gignore;
		gs.npast = 0;
		overview();
		return;
	}
	if(g->phase == 'm'){
		if(gs.state == Gslide)
			slideat(&gs.s, -gs.dir*g->d.x);
		return;
	}
	/* e */
	switch(gs.state){
	case Gslide:
		t = topfull();
		slideend(&gs.s, goeson(g));
		barpeek(t);
		break;
	case Gjump:
		if(goeson(g))
			deskgo(curdesk+gs.dir);
		break;
	}
	gs.state = Gnone;
	gs.npast = 0;
}

/*
 * in Overview, where the fingers went: 'd' down as soon as they are
 * far enough, once let go 'n' to the next desktop or 'p' the
 * previous, else 0
 */
int
gestend(Gesture *g)
{
	int ax, ay;

	if(g->n != 3)
		return 0;
	ax = abs(g->d.x);
	ay = abs(g->d.y);
	if(ay > ax){
		if(g->d.y > Dy(curmon->r)/Vert && g->phase != 'b')
			return 'd';
		return 0;
	}
	if(g->phase == 'e' && ax > Dx(curmon->r)/3)
		return g->d.x < 0? 'n' : 'p';
	return 0;
}
