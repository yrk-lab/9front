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
 * Three-finger gestures on a touch screen.  riva asks /dev/mouse for
 * them, so its reader gets g messages besides m and r: the phase,
 * the fingers and the travel since the gesture began, in pixels.
 * Windows never see them.  Sideways, the desktop slides with the
 * fingers to the one on that side, and on to it when let go a third
 * of the screen along or flicked, else back.  Up brings Overview,
 * down takes it away, as soon as the fingers have gone a twentieth
 * of the screen, without waiting for them to be let go.  The axis is the one the fingers first go 20
 * pixels along.
 */

enum
{
	Axis	= 20,	/* pixels of travel that choose the axis */
	Vert	= 20,	/* up or down a twentieth of the screen: Overview */
	Flick	= 100,	/* ms the speed at the end is taken over */
	Npast	= 16,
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
		gs.state = Gwait;
		return;
	case 'c':
		gestdone();
		return;
	}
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
