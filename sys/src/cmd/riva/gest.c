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
	Gest	past[Npast];	/* the last moves, for the speed at the end */
	int	npast;
} gs;

static void
gmouseproc(void *arg)
{
	int n, nerr, one;
	char buf[1+5*12], *p;
	Mouse m;
	Gest g;
	Mousectl *mc;

	mc = arg;
	threadsetname("mouseproc");
	memset(&m, 0, sizeof m);
	nerr = 0;
	while(mc->mfd >= 0){
		n = read(mc->mfd, buf, sizeof buf);
		if(n != 1+4*12){
			yield();	/* if error is due to exiting, we'll exit here */
			if(mc->mfd < 0)
				break;
			fprint(2, "mouse: bad count %d not 49: %r\n", n);
			if(n<0 || ++nerr>10)
				threadexits("read error");
			continue;
		}
		nerr = 0;
		switch(buf[0]){
		case 'g':
			g.phase = buf[1];
			g.n = strtol(buf+2, &p, 10);
			g.d.x = strtol(p, &p, 10);
			g.d.y = strtol(p, &p, 10);
			g.msec = strtoul(p, nil, 10);
			nbsend(gestc, &g);
			break;
		case 'r':
			one = 1;
			if(nbsend(mc->resizec, &one) < 0)
				continue;
			/* fall through */
		case 'm':
			m.xy.x = atoi(buf+1+0*12);
			m.xy.y = atoi(buf+1+1*12);
			m.buttons = atoi(buf+1+2*12);
			m.msec = (ulong)atoll(buf+1+3*12);
			if(send(mc->c, &m) < 0)
				continue;
			mc->Mouse = m;
			break;
		}
	}
	free(mc->file);
	chanfree(mc->c);
	chanfree(mc->resizec);
	free(mc);
}

/* initmouse's, with gestures asked for */
Mousectl*
initgmouse(void)
{
	Mousectl *mc;

	mc = mallocz(sizeof(Mousectl), 1);
	mc->file = strdup("/dev/mouse");
	mc->mfd = open(mc->file, ORDWR|OCEXEC);
	if(mc->mfd < 0){
		free(mc->file);
		free(mc);
		return nil;
	}
	mc->cfd = open("/dev/cursor", ORDWR|OCEXEC);
	mc->image = screen;
	mc->c = chancreate(sizeof(Mouse), 0);
	mc->resizec = chancreate(sizeof(int), 1);
	gestc = chancreate(sizeof(Gest), 64);
	write(mc->mfd, "gestures", 8);
	mc->pid = proccreate(gmouseproc, mc, 4096);
	return mc;
}

/* the fingers' speed along x at the end, pixels a second */
static int
speed(Gest *g)
{
	Gest *p;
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
goeson(Gest *g)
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
gesture(Gest *g)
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
gestend(Gest *g)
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
