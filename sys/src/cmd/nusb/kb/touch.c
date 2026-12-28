/*
 * What fingers on a touch screen or pad do: pointing, clicks,
 * scrolling and gestures, written to mouse(3)'s mousein.
 */
#include <u.h>
#include <libc.h>
#include <thread.h>
#include "touch.h"

enum {
	Stack	= 32*1024,

	Tpress	= 60,		/* ms a lone finger waits before pressing button 1 */
	Thold	= 400,		/* ms two fingers rest before pressing button 3 */
	Tscroll	= (1<<30)/50,	/* two fingers' travel that makes a gesture */
	Tspeed	= 60,		/* ms their speed is taken over */

	/* pads */
	Ttap	= 250,		/* ms a tap may last */
	Tdrag	= 200,		/* ms after a tap in which a finger lands to drag */
	Tslop	= (1<<30)/50,	/* travel a tap may have */
	Tstill	= (1<<30)/100,	/* travel before a landed finger moves */
	Twobble	= (1<<30)/320,	/* a clicked finger's wobble, 0.25 mm */
	Tfreeze	= 120,		/* ms the pointer stays after a click goes down or up */
	Tfast	= (1<<30)/200,	/* travel a report that needs no smoothing */
	Padpx	= 900,		/* pixels for the pad's width, slowly moved */
};

int
openmousein(Fingers *f)
{
	if(f->minfd < 0){
		f->minfd = open("/dev/mousein", OWRITE);
		if(f->minfd < 0)
			touchfatal(f, "open /dev/mousein");
	}
	return f->minfd;
}

static void
gesture(Fingers *f, Touch *t, int phase)
{
	fprint(openmousein(f), "g%d %c %d %d", t->g, phase, t->gdx, t->gdy);
}

static void
mousein(Fingers *f, int c, int x, int y, int b)
{
	fprint(openmousein(f), "%c%11d %11d %11d", c, x, y, b);
}

/*
 * Two fingers' travel: a pad's in pixels, as far as the pointer
 * goes slowly moved; a screen's scaled, to stay under the fingers
 */
static void
scrollin(int fd, int pad, int phase, vlong x, vlong y)
{
	if(pad)
		fprint(fd, "G2 %c %lld %lld", phase, x*Padpx / (1LL<<31), y*Padpx / (1LL<<31));
	else
		fprint(fd, "g2 %c %lld %lld", phase, x, y);
}

/* the speed falls to 0.998 of itself each ms */
#define	Decay	499.5	/* ms: -1/ln(0.998) */

/* a note is for the proc that reads the fingers to act on */
static int
notmine(void*, char*)
{
	return 1;
}

static void
flingproc(void *a)
{
	Fling *g = a;
	double t, e;

	threadsetname("flingproc");
	threadnotify(notmine, 1);
	qlock(g);
	while(!g->die){
		if(!g->on){
			rsleep(&g->r);
			continue;
		}
		t = (nsec() - g->t0) / 1000000.0;
		if(t < 0)	/* the clock was set */
			t = 10*Decay;
		e = exp(-t/Decay);
		g->x = g->x0 + g->vx*Decay*(1-e);
		g->y = g->y0 + g->vy*Decay*(1-e);
		if((fabs(g->vx) + fabs(g->vy))*e < g->min){
			g->on = 0;
			scrollin(g->fd, g->pad, 'e', g->x, g->y);
			continue;
		}
		scrollin(g->fd, g->pad, 'f', g->x, g->y);
		qunlock(g);
		sleep(10);
		qlock(g);
	}
	qunlock(g);
	close(g->fd);
	free(g);
}

static void
tapproc(void *a)
{
	Tap *g = a;
	vlong t;

	threadsetname("tapproc");
	threadnotify(notmine, 1);
	qlock(g);
	while(!g->die){
		if(!g->on){
			rsleep(&g->r);
			continue;
		}
		t = Tdrag - (nsec() - g->t0) / 1000000;
		if(t <= 0 || t > Tdrag){	/* or the clock was set */
			g->on = 0;
			fprint(g->fd, "m%11d %11d %11d", 0, 0, 0);
			continue;
		}
		qunlock(g);
		sleep(t);
		qlock(g);
	}
	qunlock(g);
	free(g);
}

/* button b is down for a tap: let go of it later; 0 if that can't be */
static int
tapstart(Fingers *f, int b)
{
	Tap *g;

	if((g = f->tap) == nil){
		g = emallocz(sizeof(Tap), 1);
		g->r.l = g;
		g->fd = openmousein(f);
		if(proccreate(tapproc, g, Stack) < 0){
			free(g);
			return 0;
		}
		f->tap = g;
	}
	qlock(g);
	g->t0 = nsec();
	g->on = b;
	rwakeup(&g->r);
	qunlock(g);
	return 1;
}

/* the button still down for a tap, if any: letting go is up to the caller then */
static int
taptake(Fingers *f)
{
	Tap *g;
	int on;

	if((g = f->tap) == nil)
		return 0;
	qlock(g);
	on = g->on;
	g->on = 0;
	qunlock(g);
	return on;
}

/* its fingers are no more */
void
touchend(Fingers *f)
{
	if(f->fling != nil){
		qlock(f->fling);
		f->fling->die = 1;
		rwakeup(&f->fling->r);
		qunlock(f->fling);
		f->fling = nil;
	}
	if(f->tap != nil){
		qlock(f->tap);
		if(f->tap->on)
			fprint(f->tap->fd, "m%11d %11d %11d", 0, 0, 0);
		f->tap->on = 0;
		f->tap->die = 1;
		rwakeup(&f->tap->r);
		qunlock(f->tap);
		f->tap = nil;
	}
}

/* a finger landed: stop where it is */
static void
flingstop(Fingers *f, Touch *t)
{
	Fling *g;

	if((g = f->fling) == nil)
		return;
	qlock(g);
	if(g->on){
		g->on = 0;
		scrollin(g->fd, g->pad, 'e', g->x, g->y);
		t->caught = 1;
	}
	qunlock(g);
}

/*
 * The two fingers' gesture is over: with e as they left, slowly,
 * or c for another gesture's sake; or it goes on without them.
 */
static void
scrollend(Fingers *f, Touch *t, int phase, vlong now)
{
	Fling *g;
	double vx, vy, min;
	Travel p, last;
	uint i, n;

	if(!t->scrolling)
		return;
	t->scrolling = 0;
	vx = vy = 0;
	last = t->past[(t->npast-1) % nelem(t->past)];
	if(phase == 'e' && now - last.t <= Tspeed/2){
		n = t->npast < nelem(t->past) ? t->npast : nelem(t->past);
		for(i = n; i > 1; i--){
			p = t->past[(t->npast-i) % nelem(t->past)];
			if(last.t > p.t && last.t - p.t <= Tspeed){
				vx = (double)(last.x - p.x) / (last.t - p.t);
				vy = (double)(last.y - p.y) / (last.t - p.t);
				break;
			}
		}
	}
	/* a fifth of a pad's or a screen's width a second is a flick */
	min = (double)(1LL<<31) / 5000;
	if(fabs(vx) + fabs(vy) >= min){
		if((g = f->fling) == nil){
			g = emallocz(sizeof(Fling), 1);
			g->r.l = g;
			g->pad = f->pad;
			g->min = min/10;
			g->fd = open("/dev/mousein", OWRITE);
			if(g->fd < 0 || proccreate(flingproc, g, Stack) < 0){
				close(g->fd);
				free(g);
				g = nil;
			}
			f->fling = g;
		}
		if(g != nil){
			qlock(g);
			g->x0 = g->x = t->sx;
			g->y0 = g->y = t->sy;
			g->vx = vx;
			g->vy = vy;
			g->t0 = nsec();
			g->on = 1;
			rwakeup(&g->r);
			qunlock(g);
			t->sx = t->sy = 0;
			return;
		}
	}
	scrollin(openmousein(f), f->pad, phase, t->sx, t->sy);
	t->sx = t->sy = 0;
}

/* do two fingers scroll, having gone dx, dy further? */
static int
scrolls(Touch *t, vlong dx, vlong dy)
{
	if(t->scrolling)
		return 1;
	dx += t->sx;
	dy += t->sy;
	return dx >= Tscroll || dx <= -Tscroll || dy >= Tscroll || dy <= -Tscroll;
}

/*
 * Two fingers went dx, dy further: once they have gone Tscroll
 * it is a gesture, kept to the axis they began along unless that
 * was neither.  A program scrolls by it (see mouse(3)).
 */
static void
scroll(Fingers *f, Touch *t, vlong dx, vlong dy, vlong now)
{
	vlong ax, ay;
	int on;

	on = scrolls(t, dx, dy);
	if((t->axis & 1) || !t->scrolling)
		t->sx += dx;
	if((t->axis & 2) || !t->scrolling)
		t->sy += dy;
	if(!on)
		return;
	if(!t->scrolling){
		ax = t->sx < 0 ? -t->sx : t->sx;
		ay = t->sy < 0 ? -t->sy : t->sy;
		t->axis = ay > 2*ax ? 2 : ax > 2*ay ? 1 : 3;
		t->sx = t->sy = 0;
		t->npast = 0;
		t->scrolling = t->scrolled = 1;
		flingstop(f, t);
		scrollin(openmousein(f), f->pad, 'b', 0, 0);
	}else if(dx != 0 || dy != 0)
		scrollin(f->minfd, f->pad, 'm', t->sx, t->sy);
	t->past[t->npast % nelem(t->past)] = (Travel){now, t->sx, t->sy};
	t->npast++;
}

/*
 * Three or more fingers (n of them, positions summed in sx, sy)
 * make a gesture for the desktop: see touchscreen.
 */
static void
fingers3(Fingers *f, Touch *t, int n, vlong sx, vlong sy)
{
	int dx, dy;

	if(t->g != 0 && n < t->g){
		/* a finger left: the gesture is done */
		gesture(f, t, 'e');
		t->g = -1;
	}
	if(t->g < 0)
		return;	/* until all have left */
	if(n != t->g){
		if(t->g != 0)
			gesture(f, t, 'c');
		t->g = n;
		t->gx = sx/n;
		t->gy = sy/n;
		t->gdx = t->gdy = 0;
		gesture(f, t, 'b');
		return;
	}
	dx = sx/n - t->gx;
	dy = sy/n - t->gy;
	if(dx != t->gdx || dy != t->gdy){
		t->gdx = dx;
		t->gdy = dy;
		gesture(f, t, 'm');
	}
}

/*
 * One finger points and holds button 1 (pressed after Tpress,
 * so a second finger coming just after makes no click).  Two
 * fingers dragged scroll what is under them; two fingers tapped
 * (lifted sooner than Thold, not scrolled) are a button 3 click
 * under the first; two fingers resting for Thold press button 3
 * where the pointer is, then the first
 * finger moves the pointer, and lifting them all lets go (a menu
 * item is chosen).  Three or more fingers make a gesture for
 * the desktop (see mouse(3)): it begins when they are down,
 * moves with their mean position, ends when one leaves, and is
 * cancelled and begun again when another comes.  Otherwise the
 * pointer stays put while more than one finger is down, and
 * until all have left.
 */
static void
touchscreen(Fingers *f, Slots *p)
{
	Touch *t;
	Slot *s;
	int i, n, m, id, on;
	vlong now, sx, sy, mx, my;

	if((t = f->touch) == nil)
		t = f->touch = emallocz(sizeof(Touch), 1);
	now = nsec()/1000000;
	n = m = on = 0;
	sx = sy = mx = my = 0;
	s = nil;
	for(i = 0; i < p->ns; i++){
		if(p->s[i].usage != 0x0D0022 || (p->s[i].abs & 3) != 3)
			continue;
		if(s == nil)
			s = &p->s[i];
		id = p->s[i].id & 15;
		if(t->on & 1<<id){
			mx += (int)((uint)p->s[i].x - (uint)t->lx[id]);
			my += (int)((uint)p->s[i].y - (uint)t->ly[id]);
			m++;
		}
		t->lx[id] = p->s[i].x;
		t->ly[id] = p->s[i].y;
		on |= 1<<id;
		sx += (uint)p->s[i].x;
		sy += (uint)p->s[i].y;
		n++;
	}
	t->on = on;
	if(debug)
		fprint(2, "touch: %d fingers, down %d most %d b %d\n", n, t->down, t->most, t->b);

	if(n == 0){
		if(!t->down)
			return;
		if(t->g > 0)
			gesture(f, t, 'e');
		scrollend(f, t, 'e', now);
		if(t->caught && t->b == 0){
			/* it only stopped the scrolling */
		}else if(t->most >= 2){
			if(t->b != 0)
				mousein(f, 'a', t->x, t->y, 0);
			else if(t->most == 2 && t->two && !t->scrolled){
				/* two fingers tapped: a button 3 click */
				mousein(f, 'a', t->x, t->y, 4);
				mousein(f, 'a', t->x, t->y, 0);
			}
		}else if(t->b == 0){
			/* a tap quicker than Tpress */
			mousein(f, 'a', t->x, t->y, 1);
			mousein(f, 'a', t->x, t->y, 0);
		}else
			mousein(f, 'a', t->x, t->y, 0);
		memset(t, 0, sizeof(*t));
		return;
	}
	if(!t->down){
		t->down = 1;
		t->t0 = now;
		flingstop(f, t);
	}
	if(n > t->most)
		t->most = n;

	if(t->most >= 3){
		scrollend(f, t, 'c', now);
		if(t->b != 0){
			t->b = 0;
			mousein(f, 'a', t->x, t->y, 0);
		}
		fingers3(f, t, n, sx, sy);
		return;
	}

	if(t->most == 1){
		if(t->caught)
			return;
		t->x = s->x;
		t->y = s->y;
		t->at = 1;
		if(t->b == 0 && now - t->t0 >= Tpress)
			t->b = 1;
		mousein(f, 'a', t->x, t->y, t->b);
		return;
	}
	if(t->b == 4){
		/* button 3 held: the first finger moves the pointer */
		t->x = s->x;
		t->y = s->y;
		mousein(f, 'a', t->x, t->y, t->b);
		return;
	}
	if(t->b != 0){
		/* a second finger came after the press: let go */
		t->b = 0;
		mousein(f, 'a', t->x, t->y, 0);
	}
	if(n < 2){
		scrollend(f, t, 'e', now);
		return;
	}
	if(!t->two){
		t->two = 1;
		t->t2 = now;
		if(!t->at){
			/* both came at once: a click goes under the first */
			t->x = s->x;
			t->y = s->y;
			t->at = 1;
		}
		return;
	}
	/*
	 * the mean travel of the fingers in this report and the last,
	 * so one coming or going moves nothing
	 */
	if(m > 0){
		if(!t->scrolled && scrolls(t, mx/m, my/m)){
			/* what scrolls is what the fingers are on */
			t->x = sx/n;
			t->y = sy/n;
			mousein(f, 'a', t->x, t->y, 0);
		}
		scroll(f, t, mx/m, my/m, now);
	}
	if(!t->scrolled && now - t->t2 >= Thold){
		t->b = 4;
		mousein(f, 'a', t->x, t->y, t->b);
	}
}

/*
 * Move the pointer by a pad finger's travel dx, dy (pad units),
 * faster the faster it goes.
 */
static void
padmove(Fingers *f, Touch *t, int dx, int dy)
{
	vlong px, py;
	int hx, hy, v, g;

	/*
	 * half of a slow finger's travel waits for the next report,
	 * which steadies it; a fast one's would only come late
	 */
	hx = hy = 0;
	if(abs(dx) + abs(dy) < Tfast){
		hx = dx/2;
		hy = dy/2;
	}
	dx += t->pdx - hx;
	dy += t->pdy - hy;
	t->pdx = hx;
	t->pdy = hy;

	/*
	 * faster fingers go further, up to 4 times at 14 pixels a
	 * report, with no steps on the way: steps make a steady
	 * finger's speed jump.  In 256ths, of a pixel and of the gain.
	 */
	v = ((vlong)(dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy)) * Padpx >> 23;
	g = 256 + (v - 2*256)/4;
	if(g < 256)
		g = 256;
	if(g > 4*256)
		g = 4*256;
	t->rx += (vlong)dx * Padpx * g / 256;
	t->ry += (vlong)dy * Padpx * g / 256;
	px = t->rx / (1LL<<31);
	py = t->ry / (1LL<<31);
	t->rx -= px << 31;
	t->ry -= py << 31;
	if(px != 0 || py != 0)
		mousein(f, 'M', px, py, t->b);
}

/*
 * Move *h to within Twobble of v; return how far it went.
 */
static int
hyst(int *h, int v)
{
	int o;

	o = *h;
	if(v - o > Twobble)
		*h = v - Twobble;
	else if(o - v > Twobble)
		*h = v + Twobble;
	return *h - o;
}

/*
 * A pad moves the pointer by the travel of its fastest finger.
 * One finger points; a tap is button 1, a tap with two fingers
 * button 3, with three button 2.  The pad's own click is button
 * 1, 3 or 2 the same way, by the fingers down when it clicks,
 * and while it is held any finger drags.  A finger landing within
 * Tdrag of a tap drags too, through a menu if the tap was button 2
 * or 3, when as many as tapped may land: the button stays down that long, so it is one press
 * and not a click before it, which would make it a double click.
 * Two fingers scroll;
 * three or more make a gesture for the desktop, as on a
 * touch screen.
 */
static void
touchpad(Fingers *f, Slots *p)
{
	Touch *t;
	Slot *s;
	int i, n, m, id, on, moved, d, dd, dx, dy, click;
	int fdx[16], fdy[16];
	vlong now, sx, sy, mx, my;

	if((t = f->touch) == nil)
		t = f->touch = emallocz(sizeof(Touch), 1);
	now = nsec()/1000000;
	n = m = on = moved = d = dx = dy = click = 0;
	sx = sy = mx = my = 0;
	for(i = 0; i < p->ns; i++){
		s = &p->s[i];
		if(s->usage != 0x0D0022){
			click |= s->b & 1;
			continue;
		}
		if((s->abs & 3) != 3)
			continue;
		id = s->id & 15;
		if(t->on & 1<<id){
			dd = abs(s->x - t->lx[id]) + abs(s->y - t->ly[id]);
			fdx[id] = s->x - t->lx[id];
			fdy[id] = s->y - t->ly[id];
			moved |= 1<<id;
			mx += s->x - t->lx[id];
			my += s->y - t->ly[id];
			m++;
			if(dd > d){
				d = dd;
				dx = s->x - t->lx[id];
				dy = s->y - t->ly[id];
			}
		}
		t->lx[id] = s->x;
		t->ly[id] = s->y;
		on |= 1<<id;
		sx += s->x;
		sy += s->y;
		n++;
	}
	t->on = on;
	if(debug)
		fprint(2, "pad: %lld ms %d fingers, click %d, down %d most %d b %d d %d %d drag %d\n",
			now, n, click, t->down, t->most, t->b, dx, dy, t->fid);

	/* the pad's own button */
	if(click && !t->click){
		t->click = 1;
		t->tc = now;
		t->fid = -1;
		memset(t->acc, 0, sizeof(t->acc));
		if(t->g > 0)
			gesture(f, t, 'c');
		scrollend(f, t, 'c', now);
		t->g = -1;
		if(taptake(f) || t->b != 0)
			mousein(f, 'm', 0, 0, 0);
		t->b = n >= 3 ? 2 : n == 2 ? 4 : 1;
		mousein(f, 'm', 0, 0, t->b);
	}else if(!click && t->click){
		t->click = 0;
		t->tc = now;
		t->b = 0;
		mousein(f, 'm', 0, 0, 0);
	}
	/* pressing the pad rolls the finger: hold the pointer */
	if(t->tc != 0 && now - t->tc < Tfreeze)
		dx = dy = 0;
	if(t->click){
		/*
		 * drag with one finger only, the first to travel
		 * a little, not the one resting on the click
		 */
		if((dx|dy) == 0){
			/* still, or held: what moved now is no drag */
			if(t->fid >= 0){
				t->hx = t->lx[t->fid];
				t->hy = t->ly[t->fid];
			}
			return;
		}
		if(t->fid < 0 || (moved & 1<<t->fid) == 0){
			t->fid = -1;
			for(i = 0; i < 16; i++){
				if((moved & 1<<i) == 0)
					continue;
				if(t->acc[i] < Tstill)
					t->acc[i] += abs(fdx[i]) + abs(fdy[i]);
				if(t->acc[i] >= Tstill && t->fid < 0){
					t->fid = i;
					t->hx = t->lx[i];
					t->hy = t->ly[i];
				}
			}
			return;
		}
		/* follow it at Twobble behind, so wobble moves nothing */
		dx = hyst(&t->hx, t->lx[t->fid]);
		dy = hyst(&t->hy, t->ly[t->fid]);
		if(dx|dy)
			padmove(f, t, dx, dy);
		return;
	}

	if(n == 0){
		if(!t->down)
			return;
		if(t->g > 0)
			gesture(f, t, 'e');
		scrollend(f, t, 'e', now);
		if(t->b != 0)
			mousein(f, 'm', 0, 0, 0);
		if(t->g == 0 && !t->scrolled && !t->caught
		&& now - t->t0 < Ttap && t->travel < Tslop){
			/* a tap */
			i = t->most >= 3 ? 2 : t->most == 2 ? 4 : 1;
			mousein(f, 'm', 0, 0, i);
			if(!tapstart(f, i))
				mousein(f, 'm', 0, 0, 0);
		}
		memset(t, 0, sizeof(*t));
		return;
	}
	if(!t->down){
		t->down = 1;
		t->t0 = now;
		flingstop(f, t);
		t->b = taptake(f);
	}
	if(n > t->most)
		t->most = n;
	if(t->b != 0 && t->most > (t->b == 1 ? 1 : t->b == 4 ? 2 : 3)){
		/* more than tapped: not to drag, then */
		t->b = 0;
		mousein(f, 'm', 0, 0, 0);
	}
	if(t->travel < Tslop)
		t->travel += d;

	if(t->most == 1 || t->b != 0){
		/* a landing finger wobbles: keep still till it means to move */
		if(t->travel >= (f->still != 0 ? f->still : Tstill))
			padmove(f, t, dx, dy);
		return;
	}
	if(t->most >= 3){
		scrollend(f, t, 'c', now);
		/* a tap is no gesture: wait for some travel */
		if(t->g == 0 && t->travel < Tslop)
			return;
		fingers3(f, t, n, sx, sy);
		return;
	}
	if(n < 2){
		/* the pointer stays until all have left */
		scrollend(f, t, 'e', now);
		return;
	}
	/*
	 * the mean travel of the fingers in this report and the last,
	 * so one coming or going moves nothing
	 */
	if(m > 0)
		scroll(f, t, mx/m, my/m, now);
}

void
touchreport(Fingers *f, Slots *p)
{
	if(f->pad)
		touchpad(f, p);
	else
		touchscreen(f, p);
}
