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
	if(w->deleted || w == wkeyboard || w->desk != d)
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
	Window *v[Maxwin], *t;
	Channel *k;
	char *s;
	Rune c;
	int i, n, done;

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
	if(done > 0 && iswindow(v[i]))
		wmakecurrent(v[i]);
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
		if(!w->deleted && Dx(w->screenr) > 0 && (t == nil || w->topped > t->topped))
			t = w;
	}
	return t != nil && t->fullscreen;
}

static Window*	deskgo1(int);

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
 * let go at the first frame.
 */
void
slide(Image *o, Rectangle r, Image *a, Image *b, int dir, int shade)
{
	Image *f;
	vlong t0;
	int t, k, dx;

	f = allocimage(display, r, screen->chan, 0, DNofill);
	if(f == nil){
		draw(o, r, b, nil, r.min);
		comphold(0);
		flushimage(display, 1);
		return;
	}
	t0 = nsec();
	for(;;){
		t = (nsec()-t0)/(Slidetime*1000LL);
		if(t > 1000)
			t = 1000;
		k = 1000 - (1000-t)*(1000-t)/1000;
		dx = Dx(r)*k/1000;
		draw(f, r, a, nil, Pt(r.min.x+dir*dx, r.min.y));
		if(dir > 0)
			draw(f, Rect(r.max.x-dx, r.min.y, r.max.x, r.max.y), b, nil, r.min);
		else
			draw(f, Rect(r.min.x, r.min.y, r.min.x+dx, r.max.y), b, nil, Pt(r.max.x-dx, r.min.y));
		if(shade)
			barshade(f);
		draw(o, r, f, nil, r.min);
		if(t == 0)
			comphold(0);
		flushimage(display, 1);
		if(t == 1000)
			break;
		sleep(Slidestep);
	}
	freeimage(f);
}

void
deskswitch(int d, int doslide)
{
	Image *a, *b, *f, *o;
	Rectangle r;
	Timer *tm;
	Window *c;
	int full, dir;

	if(d < 0 || d >= ndesk || d == curdesk)
		return;
	a = b = f = o = nil;
	full = fullshown();
	r = full? screen->r : deskr;
	dir = d > curdesk? 1 : -1;
	if(doslide && composing > 1){
		a = allocimage(display, screen->r, screen->chan, 0, DNofill);
		b = allocimage(display, screen->r, screen->chan, 0, DNofill);
		f = allocimage(display, r, screen->chan, 0, DNofill);
	}
	if(a == nil || b == nil || f == nil || composeto(a, nil, !full) < 0){
		c = deskgo1(d);
		goto Out;
	}
	comphold(1);
	flushimage(display, 1);
	c = deskgo1(d);
	/* let the windows shown paint before the picture */
	tm = timerstart(3*Slidestep);
	recv(tm->c, nil);
	timerstop(tm);
	if(!full && fullshown()){
		full = 1;
		r = screen->r;
		freeimage(f);
		f = allocimage(display, r, screen->chan, 0, DNofill);
	}
	composeto(b, nil, !full);
	if(f != nil)
		o = allocwindow(wscreen, r, Refbackup, DNofill);
	if(o == nil){
		comphold(0);
		flushimage(display, 1);
		goto Out;
	}
	if(!full)
		topwindow(bar);
	slide(o, r, a, b, dir, !full);
	freeimage(o);
	flushimage(display, 1);
Out:
	freeimage(a);
	freeimage(b);
	freeimage(f);
	if(c != nil && iswindow(c))
		wmakecurrent(c);
}

void
deskgo(int d)
{
	deskswitch(d, 1);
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
	int i;

	for(i=0; i<Maxdesk; i++)
		if(deskcur[i] == w)
			deskcur[i] = nil;
	if(w == wkprint)
		wkprint = nil;
	if(deskfrom[w->desk])
		nbsendul(cmdc, Cspaces);
}

/*
 * a fullscreen window has a space of its own: a desktop after the
 * one it came from, which goes when the window leaves fullscreen
 * or goes away.  deskfrom[d] is that desktop plus one, 0 if d is
 * not a space
 */
static void
deskinsert(int d)
{
	int i;

	for(i=ndesk; i>d; i--){
		deskcur[i] = deskcur[i-1];
		deskfrom[i] = deskfrom[i-1];
	}
	deskcur[d] = nil;
	deskfrom[d] = 0;
	ndesk++;
	for(i=0; i<ndesk; i++)
		if(deskfrom[i] > d)
			deskfrom[i]++;
	for(i=0; i<nwindow; i++)
		if(window[i]->desk >= d)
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
	}
	ndesk--;
	deskcur[ndesk] = nil;
	deskfrom[ndesk] = 0;
	for(i=0; i<ndesk; i++)
		if(deskfrom[i] == d+1)
			deskfrom[i] = from;
		else if(deskfrom[i] > d+1)
			deskfrom[i]--;
	for(i=0; i<nwindow; i++)
		if(window[i]->desk > d)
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

/* w back on the desktop it came from, its space gone */
void
fullout(Window *w)
{
	int d, from;

	d = w->desk;
	if(d < 0 || d >= ndesk || deskfrom[d] == 0)
		return;
	from = deskfrom[d]-1;
	w->desk = from;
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
			if(!window[i]->deleted && window[i]->desk == d)
				n++;
		if(n > 0)
			continue;
		if(curdesk == d)
			deskgo(deskfrom[d]-1);
		deskremove(d);
	}
	barchanged();
}

/* w to desktop d, which stays or goes as shown */
char*
deskmove(Window *w, int d)
{
	if(d < 0 || d >= ndesk)
		return "no such desktop";
	if(w->fullscreen || deskfrom[w->desk] != 0)
		return "window is fullscreen";
	if(deskfrom[d] != 0)
		return "desktop is a fullscreen space";
	if(w->desk == d)
		return nil;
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
		if(!window[i]->deleted && window[i]->fullscreen && deskfrom[window[i]->desk] == d+1)
			v[n++] = window[i];
	for(i=0; i<n; i++)
		if(iswindow(v[i]) && v[i]->fullscreen){
			if(v[i]->desk != curdesk)
				deskswitch(v[i]->desk, 0);
			wfullscreen(v[i]);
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
		deskswitch(t, 1);
	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++)
		if(!window[i]->deleted && window[i]->desk == d)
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
	barchanged();
}

/* wsys/ctl: the desktop shown and how many, from 1, and bar or nobar */
char*
wsysctlread(void)
{
	return smprint("%d %d %s\n", curdesk+1, ndesk, nobar? "nobar" : "bar");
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
	Fulltime	= 250,	/* ms, going fullscreen or back */
	Fullstep	= 16,
};

static Image	*deskshot;	/* the desktop before going fullscreen */

/*
 * Going fullscreen, the window grows from where it is to the screen
 * while the desktop slides away left; coming back, the reverse.  As
 * in a resize, the window keeps its old picture, and what it grows
 * into is filled with the back colour.  It is all drawn in a window
 * over everything, from pictures taken off the screen first; the
 * frames go by the clock, so a slow screen gets fewer of them.  The
 * caller frees the window once the real one is in place.
 */
static Image*
fullanim(Rectangle from, Rectangle to, int in)
{
	Image *a, *pic;
	Rectangle s, r;
	Timer *tm;
	int t, t0, dx;
	double p;

	s = screen->r;
	pic = allocimage(display, from, screen->chan, 0, DNofill);
	if(pic == nil)
		return nil;
	draw(pic, from, screen, nil, from.min);
	if(in){
		freeimage(deskshot);
		deskshot = allocimage(display, s, screen->chan, 0, DNofill);
		if(deskshot != nil)
			draw(deskshot, s, screen, nil, s.min);
	}
	a = allocwindow(wscreen, s, Refbackup, DNofill);
	if(a == nil){
		freeimage(pic);
		return nil;
	}
	t0 = nsec()/1000000;
	for(;;){
		t = nsec()/1000000 - t0;
		if(t > Fulltime)
			t = Fulltime;
		p = (double)t/Fulltime;
		p = p*p*(3-2*p);
		dx = (in? p : 1-p) * Dx(s);
		draw(a, s, role[DDesk], nil, ZP);
		if(deskshot != nil)
			draw(a, Rect(s.min.x, s.min.y, s.max.x-dx, s.max.y), deskshot, nil, Pt(s.min.x+dx, s.min.y));
		r.min.x = from.min.x + p*(to.min.x-from.min.x);
		r.min.y = from.min.y + p*(to.min.y-from.min.y);
		r.max.x = from.max.x + p*(to.max.x-from.max.x);
		r.max.y = from.max.y + p*(to.max.y-from.max.y);
		draw(a, r, role[DBack], nil, ZP);
		draw(a, r, pic, nil, pic->r.min);
		border(a, r, 1, role[DBorder], ZP);
		flushimage(display, 1);
		if(t >= Fulltime)
			break;
		tm = timerstart(Fullstep);
		recv(tm->c, nil);
		timerstop(tm);
	}
	freeimage(pic);
	return a;
}

/*
 * fullscreen: the window's content fills the screen, its border just
 * outside it, over the bar, on a space of its own after its desktop;
 * again, back where it was, on its desktop
 */
void
wfullscreen(Window *w)
{
	Image *i, *a;
	Rectangle r;
	Timer *tm;

	if(w == nil || w->deleted || Dx(w->screenr) <= 0)
		return;
	if(w->fullscreen)
		r = w->normr;
	else{
		w->normr = w->screenr;
		r = insetrect(screen->r, -Selborder);
	}
	a = fullanim(w->screenr, r, !w->fullscreen);
	w->fullscreen = !w->fullscreen;
	if(w->fullscreen)
		fullin(w);
	else
		fullout(w);
	/* after the desktop's windows are back, so it is on top of them */
	i = allocwindow(wscreen, r, Refbackup, DNofill);
	if(i == nil){
		freeimage(a);
		return;
	}
	incref(w);
	wcurrent(w);
	wtopme(w);
	wsendctlmesg(w, Reshaped, r, i);
	wclose(w);
	if(a != nil){
		/* let the window and its program draw before it shows */
		tm = timerstart(4*Fullstep);
		recv(tm->c, nil);
		timerstop(tm);
		freeimage(a);
		flushimage(display, 1);
	}
	if(!w->fullscreen){
		freeimage(deskshot);
		deskshot = nil;
	}
}

/*
 * to theme th, or the same one again: the colours change in place,
 * then every window shown gets a new image, as after a resize, so
 * it repaints and its program redraws
 */
void
themeto(int th)
{
	Window *v[Maxwin];
	Image *im;
	Timer *tm;
	int i, n, t;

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
	qsort(v, n, sizeof v[0], wtopcmp);
	for(i=0; i<n; i++){
		im = allocwindow(wscreen, v[i]->screenr, Refbackup, DNofill);
		if(im == nil)
			continue;
		incref(v[i]);
		wsendctlmesg(v[i], Reshaped, v[i]->screenr, im);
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
	drawbar();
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
	for(i=0; i<nhidden && k<Maxwin; i++)
		if(hidden[i]->desk == curdesk && !hidden[i]->deskaway && hidden[i] != wkeyboard){
			listw[k] = hidden[i];
			liststr[k++] = shortlabel(hidden[i]->label);
		}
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
