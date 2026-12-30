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
#include <ctype.h>

/*
 * desktops, fullscreen and the window list.
 * a desktop is a set of windows: switching hides one set and
 * unhides the other, with rio's hide and unhide
 */

enum
{
	Shown,	/* on the screen */
	Away,		/* hidden with its desktop */
	Solo,		/* hidden by solo */
};

static int
wants(Window *w, int what, int d)
{
	if(w->deleted || w == wkeyboard || w->desk != d || !onmon(w))
		return 0;
	switch(what){
	case Shown:
		return Dx(w->screenr) > 0;
	case Away:
		return w->deskaway;
	case Solo:
		return w->soloed;
	}
	return 0;
}

/* the windows of desktop d that are what, bottom first */
static int
deskwins(Window **v, int what, int d)
{
	int i, n;

	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++)
		if(wants(window[i], what, d))
			v[n++] = window[i];
	qsort(v, n, sizeof v[0], wtopcmp);
	return n;
}

static int
iswindow(Window *w)
{
	int i;

	for(i=0; i<nwindow; i++)
		if(window[i] == w)
			return 1;
	return 0;
}

void
wmakecurrent(Window *w)
{
	if(w == nil || w->deleted || Dx(w->screenr) <= 0)
		return;
	incref(w);
	wcurrent(w);
	wtopme(w);
	wsendctlmesg(w, Topped, ZR, nil);
	wclose(w);
}

/*
 * a frame of thin windows over r's edge, width wid, its corners
 * rounded like the windows'; a nil col takes it away
 */
static void
frame(Rectangle r, int wid, Image *col)
{
	static Image *e[8];
	Rectangle b[8];
	int i, n, rc, k;

	for(i=0; i<nelem(e); i++){
		freeimage(e[i]);
		e[i] = nil;
	}
	flushimage(display, 1);
	if(col == nil)
		return;
	rc = cornerradius();
	k = rc > wid? rc : wid;
	b[0] = Rect(r.min.x+rc, r.min.y, r.max.x-rc, r.min.y+wid);
	b[1] = Rect(r.min.x+rc, r.max.y-wid, r.max.x-rc, r.max.y);
	b[2] = Rect(r.min.x, r.min.y+k, r.min.x+wid, r.max.y-k);
	b[3] = Rect(r.max.x-wid, r.min.y+k, r.max.x, r.max.y-k);
	n = 4;
	if(rc > 0){
		b[n++] = Rect(r.min.x, r.min.y, r.min.x+rc, r.min.y+rc);
		b[n++] = Rect(r.max.x-rc, r.min.y, r.max.x, r.min.y+rc);
		b[n++] = Rect(r.min.x, r.max.y-rc, r.min.x+rc, r.max.y);
		b[n++] = Rect(r.max.x-rc, r.max.y-rc, r.max.x, r.max.y);
	}
	for(i=0; i<n; i++){
		e[i] = allocwindow(wscreen, b[i], Refbackup, DNofill);
		if(e[i] == nil)
			continue;
		if(i < 4)
			draw(e[i], b[i], col, nil, ZP);
		else
			ringcorner(e[i], i-4, col, wid);
	}
	flushimage(display, 1);
}

/*
 * Super-Tab, Super-Shift-Tab: while Super is held, Tab moves a
 * focus coloured frame over the windows shown, down the stack from
 * the current one, Shift-Tab up; nothing changes until Super is
 * let go, when the framed window is made current.  Escape cancels.
 */
void
cycle(int back)
{
	Window *v[Maxwin], *t, *was;
	Channel *k;
	char *s;
	Rune c;
	int i, n, done;

	was = topfull();
	n = deskwins(v, Shown, curdesk);
	if(n == 0)
		return;
	/* top first */
	for(i=0; i<n/2; i++){
		t = v[i];
		v[i] = v[n-1-i];
		v[n-1-i] = t;
	}
	i = 0;
	while(i < n && v[i] != input)
		i++;
	if(i == n)
		i = 0;
	i = (i + (back? n-1 : 1)) % n;
	frame(v[i]->screenr, Selborder, role[DFocus]);
	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	done = 0;
	if(!superdown)	/* let go already */
		done = 1;
	while(done == 0){
		s = recvp(k);
		switch(*s){
		case 'c':
			chartorune(&c, s+1);
			if(c == '\t'){
				i = (i + (shiftdown? n-1 : 1)) % n;
				frame(v[i]->screenr, Selborder, role[DFocus]);
			}else if(c == Kesc)
				done = -1;
			break;
		case 'k':
		case 'K':
			if(utfrune(s+1, Kmod4) == nil)
				done = 1;
			break;
		}
		free(s);
	}
	kbdgrab = nil;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	frame(ZR, 0, nil);
	if(done > 0 && iswindow(v[i])){
		/* back on the window it began from: lit again all the same */
		if(v[i] == input)
			wlit(v[i]);
		wmakecurrent(v[i]);
		barpeek(was);
	}
}

/* the top window shown is fullscreen */
static int
fullshown(void)
{
	Window *w, *t;
	int i;

	t = nil;
	for(i=0; i<nwindow; i++){
		w = window[i];
		if(!w->deleted && onmon(w) && Dx(w->screenr) > 0 && (t == nil || w->topped > t->topped))
			t = w;
	}
	return t != nil && t->fullscreen;
}

static Window*	deskgo1(int);
static void	deskinsert(int);
static void	deskremove(int);

enum
{
	Slidetime	= 200,	/* ms, from one desktop to another */
	Slidestep	= 10,	/* ms at least between frames */
};

/*
 * Going from one desktop to another, the old one slides out to one
 * side as the new one comes in from the other, left for a later
 * one.  devdraw composes both into pictures, the old before the
 * switch and the new after it, while what the screen shows is held;
 * the slide is drawn in a window over them, a frame at a time by
 * the clock, and goes, leaving the new desktop as it was in the
 * last frame.  The bar stays, its shadow over the slide, unless a
 * fullscreen window is on either side: then all the screen slides.
 */
/*
 * in window o, over r, picture a slides out to the left (dir 1) or
 * the right (-1) as b comes in from the other side, by the clock;
 * with shade, the bar's shadow over it.  What the screen shows is
 * let go at the first frame.  With fresh, b is the screen under o,
 * taken again for the last frame, so that frame is what shows once
 * o goes.
 */
/* one frame, in o through f: a dx over to dir's side, b come in after it */
static void
slideframe(Image *o, Image *f, Rectangle r, Image *a, Image *b, int dir, int dx, int shade)
{
	draw(f, r, a, nil, Pt(r.min.x+dir*dx, r.min.y));
	if(dir > 0)
		draw(f, Rect(r.max.x-dx, r.min.y, r.max.x, r.max.y), b, nil, r.min);
	else
		draw(f, Rect(r.min.x, r.min.y, r.min.x+dx, r.max.y), b, nil, Pt(r.max.x-dx, r.min.y));
	if(shade)
		barshade(f);
	draw(o, r, f, nil, r.min);
}

/*
 * from dx to dx1 by the clock, easing out, in the time the whole
 * slide takes for that part of it; with fresh, b taken again for the
 * last frame
 */
static void
slideby(Image *o, Image *f, Rectangle r, Image *a, Image *b, int dir, int shade, int fresh, int dx, int dx1)
{
	vlong t0, t1, ms;
	int t, k, x, left;

	ms = Slidetime*abs(dx1-dx)/Dx(r);
	if(ms < 2*Slidestep)
		ms = 2*Slidestep;
	t0 = nsec();
	for(;;){
		t1 = nsec();
		t = (t1-t0)/(ms*1000LL);
		if(t > 1000)
			t = 1000;
		k = 1000 - (1000-t)*(1000-t)/1000;
		x = dx + (dx1-dx)*k/1000;
		if(t == 1000 && fresh)
			composeto(b, o, shade);
		slideframe(o, f, r, a, b, dir, x, shade);
		if(t == 0)
			comphold(0);
		flushimage(display, 1);
		if(t == 1000)
			break;
		/* Slidestep from this frame's start, not after it */
		left = Slidestep - (nsec()-t1)/1000000;
		if(left > 0)
			sleep(left);
	}
}

void
slide(Image *o, Rectangle r, Image *a, Image *b, int dir, int shade, int fresh)
{
	Image *f;

	f = allocimage(display, r, screen->chan, 0, DNofill);
	if(f == nil){
		draw(o, r, b, nil, r.min);
		comphold(0);
		flushimage(display, 1);
		return;
	}
	slideby(o, f, r, a, b, dir, shade, fresh, 0, Dx(r));
	freeimage(f);
}

/* a moment for the windows shown to paint */
static void
settle(void)
{
	Timer *tm;

	tm = timerstart(3*Slidestep);
	recv(tm->c, nil);
	timerstop(tm);
}

/*
 * wait for the windows of the desktop shown that are on their way
 * back to be on the screen
 */
static void
deskwait(void)
{
	Window *w;
	int i, t;

	for(t=0; t<20; t++){
		for(i=0; i<nwindow; i++){
			w = window[i];
			if(!w->deleted && w != wkeyboard && onmon(w) && w->desk == curdesk
			&& Dx(w->screenr) <= 0 && !w->deskaway && !ishidden(w))
				break;
		}
		if(i == nwindow)
			break;
		settle();
	}
}

/* with no window current, the top one of the desktop shown made so */
void
deskinput(void)
{
	Window *v[Maxwin];
	int n;

	if(input != nil)
		return;
	deskwait();
	n = deskwins(v, Shown, curdesk);
	if(n > 0 && input == nil)
		wmakecurrent(v[n-1]);
}

/* desktop shown: c, its current window when it was left, made so again, or its top one */
static void
deskcurrent(Window *c)
{
	deskwait();
	if(c != nil && iswindow(c))
		wmakecurrent(c);
	deskinput();
}

static void
slidefree(Slide *s)
{
	freeimage(s->a);
	freeimage(s->b);
	freeimage(s->f);
	freeimage(s->o);
	memset(s, 0, sizeof *s);
}

/*
 * a slide to desktop d, held at its start: the pictures of both
 * desktops taken, d's windows shown under window o, which shows the
 * old one still.  0, the desktop not changed, if there is no
 * compositor or no memory
 */
int
slidestart(Slide *s, int d)
{
	memset(s, 0, sizeof *s);
	if(d < 0 || d >= ndesk || d == curdesk || composing < 2)
		return 0;
	s->from = curdesk;
	s->to = d;
	s->full = fullshown();
	s->r = s->full? curmon->r : deskr;
	s->dir = d > curdesk? 1 : -1;
	s->a = allocimage(display, screen->r, screen->chan, 0, DNofill);
	s->b = allocimage(display, screen->r, screen->chan, 0, DNofill);
	s->f = allocimage(display, curmon->r, screen->chan, 0, DNofill);
	if(s->a == nil || s->b == nil || s->f == nil || composeto(s->a, nil, !s->full) < 0){
		slidefree(s);
		return 0;
	}
	comphold(1);
	flushimage(display, 1);
	s->c = deskgo1(d);
	settle();
	if(!s->full && fullshown()){
		s->full = 1;
		s->r = curmon->r;
	}
	composeto(s->b, nil, !s->full);
	s->o = allocwindow(wscreen, s->r, Refbackup, DNofill);
	if(s->o == nil){
		deskgo1(s->from);
		comphold(0);
		flushimage(display, 1);
		slidefree(s);
		return 0;
	}
	if(!s->full)
		topwindow(bar);
	return 1;
}

/* the slide held dx along */
void
slideat(Slide *s, int dx)
{
	dx = dx < 0? 0 : dx > Dx(s->r)? Dx(s->r) : dx;
	slideframe(s->o, s->f, s->r, s->a, s->b, s->dir, dx, !s->full);
	comphold(0);
	flushimage(display, 1);
	s->dx = dx;
}

/* the slide finished from where it is held: on to d, or back */
void
slideend(Slide *s, int on)
{
	Window *c;

	if(on){
		slideby(s->o, s->f, s->r, s->a, s->b, s->dir, !s->full, 1, s->dx, Dx(s->r));
		c = s->c;
	}else{
		slideby(s->o, s->f, s->r, s->a, s->b, s->dir, !s->full, 0, s->dx, 0);
		/* under the old picture, the old desktop back */
		c = deskgo1(s->from);
		topwindow(s->o);
		settle();
	}
	slidefree(s);
	flushimage(display, 1);
	deskcurrent(c);
}

void
deskswitch(int d, int doslide)
{
	Slide s;
	Window *c;

	if(d < 0 || d >= ndesk || d == curdesk)
		return;
	if(doslide && slidestart(&s, d)){
		slideend(&s, 1);
		return;
	}
	c = deskgo1(d);
	deskcurrent(c);
}

void
deskgo(int d)
{
	Window *t;

	t = topfull();
	deskswitch(d, 1);
	barpeek(t);
}

/*
 * the switch itself: one desktop's windows hidden, the other's
 * shown as they were left, none current; its current window to be
 * made so, once, when the switch is over
 */
static Window*
deskgo1(int d)
{
	Window *v[Maxwin], *c;
	int i, n;

	deskcur[curdesk] = input;
	n = deskwins(v, Shown, curdesk);
	for(i=0; i<n; i++){
		v[i]->deskaway = 1;
		whide(v[i]);
	}
	curdesk = d;
	c = deskcur[d];
	n = deskwins(v, Away, d);
	for(i=0; i<n; i++){
		v[i]->deskaway = 0;
		wback(v[i], 0);
	}
	barchanged();
	if(c != nil && iswindow(c))
		return c;
	return nil;
}

void
desknew(void)
{
	if(ndesk >= Maxdesk)
		return;
	ndesk++;
	deskgo(ndesk-1);
	barchanged();
}

/*
 * on, hide every window of c's desktop but c;
 * off, bring back exactly those
 */
int
desksoloed(Window *c)
{
	Window *v[Maxwin];

	return deskwins(v, Solo, c->desk) > 0;
}

char*
desksolo(Window *c, int on)
{
	Window *v[Maxwin];
	int i, n;

	if(c->desk != curdesk)
		return "window's desktop not shown";
	n = deskwins(v, Solo, curdesk);
	if(!on){
		for(i=0; i<n; i++)
			wback(v[i], 0);
		if(n > 0 && input != nil)
			wmakecurrent(input);
	}else if(n == 0){
		n = deskwins(v, Shown, curdesk);
		for(i=0; i<n; i++)
			if(v[i] != c){
				v[i]->soloed = 1;
				whide(v[i]);
			}
	}
	barchanged();
	return nil;
}

/* the window gone: forget it; a space it leaves empty goes */
void
deskforget(Window *w)
{
	int i, m;

	for(m=0; m<nmon; m++)
		for(i=0; i<Maxdesk; i++)
			if(mon[m].mdeskcur[i] == w)
				mon[m].mdeskcur[i] = nil;
	if(w == wkprint)
		wkprint = nil;
	if(w->mon < nmon && w->desk >= 0 && w->desk < Maxdesk && mon[w->mon].mdeskfrom[w->desk])
		nbsendul(cmdc, Cspaces);
}

/*
 * a fullscreen window has a space of its own: a desktop after the
 * one it came from, which goes when the window leaves fullscreen
 * or goes away.  deskfrom[d] is that desktop plus one, 0 if d is
 * not a space
 */
void
deskput(int d)
{
	deskinsert(d);
}

void
deskcut(int d)
{
	deskremove(d);
}

/*
 * desktop or space s moved to where t is in the row, the others
 * closing up after it: each space still goes back to the desktop it
 * came from
 */
void
deskorder(int s, int t)
{
	Window *cur[Maxdesk];
	int ord[Maxdesk], map[Maxdesk], from[Maxdesk], i, j;
	uchar g[Maxdesk];

	if(s < 0 || s >= ndesk || t < 0 || t >= ndesk || s == t)
		return;
	j = 0;
	for(i=0; i<ndesk; i++)
		if(i != s)
			ord[j++] = i;
	memmove(ord+t+1, ord+t, (ndesk-1-t)*sizeof ord[0]);
	ord[t] = s;
	for(i=0; i<ndesk; i++)
		map[ord[i]] = i;
	for(i=0; i<ndesk; i++){
		cur[i] = deskcur[ord[i]];
		from[i] = deskfrom[ord[i]];
		g[i] = deskguest[ord[i]];
	}
	for(i=0; i<ndesk; i++){
		deskcur[i] = cur[i];
		deskfrom[i] = from[i]? map[from[i]-1]+1 : 0;
		deskguest[i] = g[i];
	}
	for(i=0; i<nwindow; i++)
		if(onmon(window[i]) && window[i]->desk >= 0 && window[i]->desk < ndesk)
			window[i]->desk = map[window[i]->desk];
	curdesk = map[curdesk];
	barchanged();
}

static void
deskinsert(int d)
{
	int i;

	for(i=ndesk; i>d; i--){
		deskcur[i] = deskcur[i-1];
		deskfrom[i] = deskfrom[i-1];
		deskguest[i] = deskguest[i-1];
	}
	deskcur[d] = nil;
	deskfrom[d] = 0;
	deskguest[d] = 0;
	ndesk++;
	for(i=0; i<ndesk; i++)
		if(deskfrom[i] > d)
			deskfrom[i]++;
	for(i=0; i<nwindow; i++)
		if(onmon(window[i]) && window[i]->desk >= d)
			window[i]->desk++;
	if(curdesk >= d)
		curdesk++;
}

static void
deskremove(int d)
{
	int i, from;

	from = deskfrom[d];
	for(i=d; i<ndesk-1; i++){
		deskcur[i] = deskcur[i+1];
		deskfrom[i] = deskfrom[i+1];
		deskguest[i] = deskguest[i+1];
	}
	ndesk--;
	deskcur[ndesk] = nil;
	deskfrom[ndesk] = 0;
	deskguest[ndesk] = 0;
	for(i=0; i<ndesk; i++)
		if(deskfrom[i] == d+1)
			deskfrom[i] = from;
		else if(deskfrom[i] > d+1)
			deskfrom[i]--;
	for(i=0; i<nwindow; i++)
		if(onmon(window[i]) && window[i]->desk > d)
			window[i]->desk--;
	if(curdesk > d)
		curdesk--;
}

/* w on a space of its own after its desktop, which is shown */
static void
fullin(Window *w)
{
	int from;

	if(ndesk >= Maxdesk)
		return;
	from = w->desk;
	deskinsert(from+1);
	deskfrom[from+1] = from+1;
	w->desk = from+1;
	if(curdesk == from)
		deskswitch(from+1, 0);
	if(deskcur[from] == w)
		deskcur[from] = nil;
	barchanged();
}

/*
 * space d's window out of fullscreen, back on the desktop it came
 * from: shown first, if d is away, for wfullscreen works on what
 * is on the screen
 */
void
spaceleave(int d)
{
	Window *w, *v;
	int i;

	if(d < 0 || d >= ndesk || deskfrom[d] == 0)
		return;
	w = nil;
	for(i=0; i<nwindow && w == nil; i++){
		v = window[i];
		if(!v->deleted && v->fullscreen && v->desk == d && onmon(v))
			w = v;
	}
	if(w == nil)
		return;
	deskswitch(d, 0);
	for(i=0; i<20 && Dx(w->screenr) <= 0; i++)
		settle();
	wfullscreen(w);
}

/* w back on the desktop it came from, its space gone */
void
fullout(Window *w)
{
	Window *v;
	int d, from, i;

	d = w->desk;
	if(d < 0 || d >= ndesk || deskfrom[d] == 0)
		return;
	from = deskfrom[d]-1;
	w->desk = from;
	/* any other window on the space goes back with it */
	for(i=0; i<nwindow; i++){
		v = window[i];
		if(v == w || v->deleted || !onmon(v) || v->desk != d)
			continue;
		v->desk = from;
		if(curdesk == from && v->deskaway){
			v->deskaway = 0;
			wback(v, 0);
		}
	}
	if(curdesk == d){
		deskcur[from] = w;
		deskswitch(from, 0);
	}
	deskremove(d);
	barchanged();
}

/* spaces left empty go, back to where they came from */
void
deskspaces(void)
{
	int d, i, n;

	for(d=ndesk-1; d>=0; d--){
		if(deskfrom[d] == 0)
			continue;
		n = 0;
		for(i=0; i<nwindow; i++)
			if(!window[i]->deleted && onmon(window[i]) && window[i]->desk == d)
				n++;
		if(n > 0)
			continue;
		if(curdesk == d)
			deskgo(deskfrom[d]-1);
		deskremove(d);
	}
	barchanged();
}

/*
 * desktops kept for a monitor unplugged, left empty when it came
 * back, go; so do spaces left empty
 */
void
deskguests(void)
{
	int d, i, n;

	for(d=ndesk-1; d>=0; d--){
		if(!deskguest[d] || d == curdesk)
			continue;
		n = 0;
		for(i=0; i<nwindow; i++)
			if(!window[i]->deleted && onmon(window[i]) && window[i]->desk == d)
				n++;
		if(n == 0)
			deskremove(d);
	}
	deskspaces();
}

/* w to desktop d, which stays or goes as shown */
char*
deskmove(Window *w, int d)
{
	setmon(w->mon);
	if(d < 0 || d >= ndesk)
		return "no such desktop";
	if(w->fullscreen)
		return "window is fullscreen";
	if(deskfrom[d] != 0)
		return "desktop is a fullscreen space";
	if(w->desk == d)
		return nil;
	/* a window on a space that is not its own may leave it */
	if(deskfrom[w->desk] != 0)
		nbsendul(cmdc, Cspaces);
	if(deskcur[w->desk] == w)
		deskcur[w->desk] = nil;
	if(w->desk == curdesk && Dx(w->screenr) > 0){
		w->deskaway = 1;
		whide(w);
	}
	w->desk = d;
	if(d == curdesk && w->deskaway){
		w->deskaway = 0;
		wback(w, 1);
	}
	barchanged();
	return nil;
}

/*
 * w out of fullscreen at once, without a slide, back at its size on
 * the desktop it came from
 */
void
fullquit(Window *w)
{
	Image *i;
	Rectangle r;

	setmon(w->mon);
	fullout(w);
	w->fullscreen = 0;
	r = w->normr;
	if(Dx(w->screenr) > 0)
		i = allocwindow(wscreen, r, Refbackup, DNofill);
	else{
		i = allocimage(display, r, w->i->chan, 0, DNofill);
		r = ZR;
	}
	if(i == nil)
		return;
	incref(w);
	wsendctlmesg(w, Reshaped, r, i);
	/* as it is now, before it is hidden or shown again */
	waitdrawn(w, i);
	/* its space was away, the desktop it came from is not */
	if(!w->deleted && w->desk == curdesk && w->deskaway){
		w->deskaway = 0;
		wback(w, 0);
	}
	wclose(w);
}

/*
 * w out of fullscreen onto the desktop shown, to be given a new size;
 * its own desktop is shown if that is a space
 */
void
fullresize(Window *w)
{
	int i;

	setmon(w->mon);
	if(w->desk == curdesk){
		fullout(w);
		w->fullscreen = 0;
		return;
	}
	fullquit(w);
	if(w->desk != curdesk){
		if(deskfrom[curdesk] != 0)
			deskswitch(w->desk, 0);
		else
			deskmove(w, curdesk);
	}
	for(i=0; i<20 && !w->deleted && Dx(w->screenr) <= 0; i++)
		settle();
}

/*
 * w dropped on desktop d on the bar, ndesk for a new one: w goes
 * there as it is, a fullscreen one out of fullscreen; the desktop
 * shown stays
 */
void
deskdrop(Window *w, int d)
{
	int sp;

	setmon(w->mon);
	if(w->fullscreen){
		/* its space goes: the desktops after it move down one */
		sp = deskfrom[w->desk] != 0? w->desk : ndesk;
		fullquit(w);
		if(d > sp)
			d--;
	}
	if(d == ndesk){
		if(ndesk >= Maxdesk)
			return;
		ndesk++;
	}
	deskmove(w, d);
	barchanged();
}

/*
 * desktop d goes: its fullscreen windows come out first, the rest
 * go to the desktop on its left, desktop 1's to the next one
 */
void
deskdelete(int d)
{
	Window *v[Maxwin];
	int i, n, t;

	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++)
		if(!window[i]->deleted && onmon(window[i]) && window[i]->fullscreen && deskfrom[window[i]->desk] == d+1)
			v[n++] = window[i];
	for(i=0; i<n; i++)
		if(iswindow(v[i]) && v[i]->fullscreen){
			/* its space goes: d moves down one if after it */
			t = v[i]->desk;
			if(overviewing)
				fullquit(v[i]);
			else{
				if(v[i]->desk != curdesk)
					deskswitch(v[i]->desk, 0);
				wfullscreen(v[i]);
			}
			if(t < d)
				d--;
		}
	if(d < 0 || d >= ndesk || deskfrom[d] != 0)
		return;
	for(t=d-1; t>=0 && deskfrom[t]!=0; t--)
		;
	if(t < 0)
		for(t=d+1; t<ndesk && deskfrom[t]!=0; t++)
			;
	if(t >= ndesk)
		return;
	if(curdesk == d)
		deskswitch(t, !overviewing);
	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++)
		if(!window[i]->deleted && onmon(window[i]) && window[i]->desk == d)
			v[n++] = window[i];
	for(i=0; i<n; i++){
		v[i]->desk = t;
		if(t == curdesk && v[i]->deskaway){
			v[i]->deskaway = 0;
			wback(v[i], 0);
		}
	}
	if(deskcur[t] == nil)
		deskcur[t] = deskcur[d];
	deskremove(d);
	deskinput();
	barchanged();
}

/* wsys/ctl: the desktop shown and how many, from 1, bar or nobar, and quiet */
char*
wsysctlread(void)
{
	return smprint("%d %d %s%s\n", curdesk+1, ndesk, nobar? "nobar" : "bar", quiet? " quiet" : "");
}

static struct {
	char	*s;
	int	c;
} verbs[] = {
	"kprint",	Ckprint,
	"nokprint",	Cnokprint,
	"redraw",	Credraw,
	"bar",	Cbar,
	"nobar",	Cnobar,
	"halt",	Chalt,
};

char*
wsysctlwrite(char *s)
{
	char *f[3];
	int i, n, nf;

	nf = tokenize(s, f, nelem(f));
	if(nf < 1)
		return "empty ctl message";
	if(strcmp(f[0], "new") == 0 && nf == 1){
		if(ndesk >= Maxdesk)
			return "too many desktops";
		nbsendul(cmdc, Cnewdesk);
		return nil;
	}
	if(strcmp(f[0], "overview") == 0 && nf == 1){
		if(!overviewing)
			nbsendul(cmdc, Coverview);
		return nil;
	}
	if(strcmp(f[0], "quiet") == 0 && nf == 1){
		quiet = 1;
		return nil;
	}
	if(strcmp(f[0], "noquiet") == 0 && nf == 1){
		quiet = 0;
		barchanged();
		return nil;
	}
	if(strcmp(f[0], "nooverview") == 0 && nf == 1){
		if(overviewing && kbdgrab != nil)
			nbsendp(kbdgrab, smprint("c%C", Kesc));
		return nil;
	}
	if(nf == 1){
		for(i=0; i<nelem(verbs); i++)
			if(strcmp(f[0], verbs[i].s) == 0){
				nbsendul(cmdc, verbs[i].c);
				return nil;
			}
	}
	if(strcmp(f[0], "delete") == 0 && nf <= 2){
		n = curdesk;
		if(nf == 2){
			n = atoi(f[1])-1;
			if(!isdigit(f[1][0]) || n < 0 || n >= ndesk)
				return "no such desktop";
		}
		if(deskfrom[n] != 0)
			return "desktop is a fullscreen space";
		nf = 0;
		for(i=0; i<ndesk; i++)
			if(deskfrom[i] == 0)
				nf++;
		if(nf <= 1)
			return "the last desktop stays";
		nbsendul(cmdc, Cdeldesk+n);
		return nil;
	}
	if(nf == 1 && isdigit(f[0][0])){
		n = atoi(f[0]);
		if(n < 1 || n > ndesk)
			return "no such desktop";
		nbsendul(cmdc, Cdesk+n-1);
		return nil;
	}
	return "bad ctl message";
}

enum
{
	Drawnwait	= 150,	/* ms at most for a program to draw at its new size */
};

/*
 * wait, by the clock and Drawnwait at most, for w to have image i
 * and its program to have drawn in it: it has read its new name,
 * and a moment more to draw and flush
 */
void
waitdrawn(Window *w, Image *i)
{
	Timer *tm;
	int t;

	for(t=0; t<Drawnwait; t+=Slidestep){
		if(w->i == i && (!w->mouseopen || w->winnameread))
			break;
		tm = timerstart(Slidestep);
		recv(tm->c, nil);
		timerstop(tm);
	}
	tm = timerstart(3*Slidestep);
	recv(tm->c, nil);
	timerstop(tm);
}

/*
 * fullscreen: the window's content fills the screen, its border just
 * outside it, over the bar, on a space of its own after its desktop;
 * again, back where it was, on its desktop.  As in going from one
 * desktop to another, the screen as it was is kept in a window over
 * everything while the switch is made under it and the window's
 * program draws at its new size; then the old picture slides out to
 * the left as the new comes in from the right, or the reverse coming
 * back, and the window over it goes, showing what its last frame
 * showed.
 */
void
wfullscreen(Window *w)
{
	Image *i, *a, *b, *o;
	Rectangle r, s;
	int dir;

	if(w == nil || w->deleted || Dx(w->screenr) <= 0)
		return;
	setmon(w->mon);
	if(w->fullscreen)
		r = w->normr;
	else{
		w->normr = w->screenr;
		r = insetrect(curmon->r, -Selborder);
	}
	dir = w->fullscreen? -1 : 1;
	s = curmon->r;
	a = b = o = nil;
	if(composing > 1){
		a = allocimage(display, s, screen->chan, 0, DNofill);
		b = allocimage(display, s, screen->chan, 0, DNofill);
	}
	if(a != nil && b != nil && composeto(a, nil, 0) >= 0)
		o = allocwindow(wscreen, s, Refbackup, DNofill);
	if(o != nil){
		draw(o, s, a, nil, s.min);
		comphold(1);
		flushimage(display, 1);
	}
	w->fullscreen = !w->fullscreen;
	if(w->fullscreen)
		fullin(w);
	else
		fullout(w);
	/* after the desktop's windows are back, so it is on top of them */
	i = allocwindow(wscreen, r, Refbackup, DNofill);
	if(i != nil){
		incref(w);
		wcurrent(w);
		wtopme(w);
		wsendctlmesg(w, Reshaped, r, i);
		wclose(w);
	}
	if(o != nil){
		if(i != nil)
			waitdrawn(w, i);
		/* over the bar, which the switch may have brought up */
		topwindow(o);
		composeto(b, o, 0);
		slide(o, s, a, b, dir, 0, 1);
		freeimage(o);
		flushimage(display, 1);
	}
	freeimage(a);
	freeimage(b);
}

/* a hidden window gets a new image, so it repaints and its program redraws */
static void
hiddenanew(Window *w)
{
	Image *im;

	if(w->deleted || w->fullscreen || w->i == nil || w->cctl->n >= w->cctl->s)
		return;
	im = allocimage(display, w->i->r, w->i->chan, 0, DNofill);
	if(im == nil)
		return;
	/* the picture it had, should its program not redraw */
	draw(im, im->r, w->i, nil, w->i->r.min);
	incref(w);
	wsendctlmesg(w, Reshaped, ZR, im);
	wclose(w);
}

/*
 * to theme th, or the same one again: the colours change in place,
 * then every window shown gets a new image, as after a resize, so
 * it repaints and its program redraws; those hidden too, out of
 * sight, as Overview shows them
 */
void
themeto(int th)
{
	Window *v[Maxwin];
	Image *im;
	Timer *tm;
	Rectangle r;
	int i, n, t, new;

	/*
	 * what the screen shows held while the windows repaint, each
	 * in its own thread at once; the backdrop and the bar, drawn
	 * straight to the screen, last, so all shows in one flush
	 */
	comphold(1);
	flushimage(display, 1);
	barheld = 1;
	themeset(th);
	compshadows();
	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++)
		if(!window[i]->deleted && Dx(window[i]->screenr) > 0)
			v[n++] = window[i];
		else{
			window[i]->parked = 0;	/* to be drawn anew once back */
			hiddenanew(window[i]);
		}
	qsort(v, n, sizeof v[0], wtopcmp);
	new = 0;
	for(i=0; i<n; i++){
		r = v[i]->screenr;
		/* the bar may have grown */
		if(!v[i]->fullscreen && r.min.y < mon[v[i]->mon].mdeskr.min.y)
			r = rectaddpt(r, Pt(0, mon[v[i]->mon].mdeskr.min.y-r.min.y));
		/* busy with the mouse, as in a selection: what it has waiting will draw it */
		if(v[i]->cctl->n >= v[i]->cctl->s)
			continue;
		incref(v[i]);
		if(eqrect(r, v[i]->screenr) && v[i]->i != nil && eqrect(r, v[i]->i->r)){
			/* its size kept: its image too, above the new ones of those below it */
			if(new)
				topwindow(v[i]->i);
			wsendctlmesg(v[i], Rethemed, r, nil);
		}else if((im = allocwindow(wscreen, r, Refbackup, DNofill)) != nil){
			new = 1;
			wsendctlmesg(v[i], Reshaped, r, im);
		}
		wclose(v[i]);
	}
	/* until each window has taken its message, and a little more */
	for(t=0; t<400; t+=10){
		tm = timerstart(10);
		recv(tm->c, nil);
		timerstop(tm);
		for(i=0; i<n; i++)
			if(v[i]->cctl->n > 0)
				break;
		if(i == n)
			break;
	}
	tm = timerstart(30);
	recv(tm->c, nil);
	timerstop(tm);
	backdrop();
	draw(view, view->r, background, nil, ZP);
	bartop();
	barheld = 0;
	drawbars();
	comphold(0);
	flushimage(display, 1);
}

/* dark to light and back */
void
themeswitch(void)
{
	themeto(!theme);
}

/*
 * the windows hidden by Hide or the bar on this monitor, not those
 * of a desktop not shown: the desktop's own first, then the others',
 * so one hidden on another desktop is found too; how many
 */
int
hiddenwins(Window **v, int max)
{
	int i, k, pass;
	Window *w;

	k = 0;
	for(pass=0; pass<2; pass++)
		for(i=0; i<nhidden && k<max; i++){
			w = hidden[i];
			if(w->deleted || w == wkeyboard || w->panel || !onmon(w) || w->deskaway)
				continue;
			if((w->desk == curdesk) == (pass == 0))
				v[k++] = w;
		}
	return k;
}

/*
 * the tiles' button 2 menu, a menu like button 3's: the desktop's
 * windows, top first, then the hidden ones; it opens at the mouse
 * with the last one chosen under it
 */
static char	*liststr[Maxwin+1];
static Window	*listw[Maxwin+1];
static Menu	listmenu = { liststr };

void
windowlist(Mousectl *mc)
{
	Window *v[Maxwin];
	int i, n, k;

	for(i=0; liststr[i]; i++){
		free(liststr[i]);
		liststr[i] = nil;
	}
	k = 0;
	n = deskwins(v, Shown, curdesk);
	for(i=n-1; i>=0; i--){
		listw[k] = v[i];
		liststr[k++] = shortlabel(v[i]->label);
	}
	k += hiddenwins(listw+k, Maxwin-k);
	for(i=n; i<k; i++)
		liststr[i] = shortlabel(listw[i]->label);
	liststr[k] = nil;
	if(k == 0)
		return;
	i = rmenuhit(2, mc, &listmenu, wscreen, k > n? n : 0);
	if(i < 0 || !iswindow(listw[i]))
		return;
	if(Dx(listw[i]->screenr) <= 0)
		wunhide(listw[i]);
	else
		wmakecurrent(listw[i]);
}

/*
 * The launcher: one window marked panel by wctl, or started here
 * from $launcher (dist/pick if unset).  Super-Space or the bar's
 * launcher mark shows it in the middle of the monitor under the
 * pointer, current, or puts it away if it is that already; it goes
 * by itself when another window is made current.
 */
static Window*
panelwin(void)
{
	int i;

	for(i=0; i<nwindow; i++)
		if(window[i]->panel && !window[i]->deleted)
			return window[i];
	return nil;
}

/*
 * r in the middle of the desktop shown: most of it, five sixths
 * each way, or w's own size if that is bigger
 */
static Rectangle
panelrect(Window *w)
{
	Point s;

	s = Pt(Dx(deskr)*5/6, Dy(deskr)*5/6);
	if(w != nil){
		if(Dx(w->i->r) > s.x)
			s.x = Dx(w->i->r);
		if(Dy(w->i->r) > s.y)
			s.y = Dy(w->i->r);
	}
	if(s.x > Dx(deskr))
		s.x = Dx(deskr);
	if(s.y > Dy(deskr))
		s.y = Dy(deskr);
	return rectaddpt(Rect(0, 0, s.x, s.y),
		Pt(deskr.min.x+(Dx(deskr)-s.x)/2, deskr.min.y+(Dy(deskr)-s.y)/2));
}

void
launcher(void)
{
	static char *argv[] = { "rc", "-c", nil, nil };
	static char *cmd;
	Window *w;
	Image *i;

	setmon(monat(mouse->xy));
	w = panelwin();
	if(w == nil){
		free(cmd);
		cmd = getenv("launcher");
		if(cmd == nil || *cmd == 0){
			free(cmd);
			cmd = estrdup("exec dist/pick");
		}
		argv[2] = cmd;
		i = allocwindow(wscreen, panelrect(nil), Refbackup, DNofill);
		if(i == nil)
			return;
		w = new(i, FALSE, scrolling, 0, nil, "/bin/rc", argv);
		if(w != nil)
			setpanel(w, 1);
		return;
	}
	if(Dx(w->screenr) > 0){
		if(w == input && onmon(w)){
			whide(w);
			return;
		}
		if(onmon(w)){
			wmakecurrent(w);
			return;
		}
		/* on another monitor: to this one */
		whide(w);
	}
	/* one gone with its desktop comes to this one, and stays */
	w->deskaway = 0;
	wbackat(w, 1, w->fullscreen? ZR : panelrect(w));
}

/* w is the launcher's window, and no other; or it is no longer */
void
setpanel(Window *w, int on)
{
	int i;

	if(on)
		for(i=0; i<nwindow; i++)
			window[i]->panel = 0;
	w->panel = on;
}

/* a window was made current: the panel, if it is another and shown, is to go */
void
panelnote(void)
{
	Window *w;

	w = panelwin();
	if(w != nil && w != input && Dx(w->screenr) > 0)
		nbsendul(cmdc, Cpanelaway);
}

/* another window current: the panel, if shown, goes */
void
panelaway(void)
{
	Window *w;

	w = panelwin();
	if(w != nil && input != nil && w != input && Dx(w->screenr) > 0)
		whide(w);
}
