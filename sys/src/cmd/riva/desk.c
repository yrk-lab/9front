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

void
deskgo(int d)
{
	Window *v[Maxwin], *c;
	int i, n;

	if(d < 0 || d >= ndesk || d == curdesk)
		return;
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
		wunhide(v[i]);
	}
	if(c != nil && iswindow(c))
		wmakecurrent(c);
	barchanged();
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
 * hide every window of the desktop but the current one;
 * again, bring back exactly those
 */
void
desksolo(void)
{
	Window *v[Maxwin], *c;
	int i, n;

	c = input;
	n = deskwins(v, Solo, curdesk);
	if(n > 0){
		for(i=0; i<n; i++)
			wunhide(v[i]);
		if(c != nil)
			wmakecurrent(c);
	}else{
		n = deskwins(v, Shown, curdesk);
		for(i=0; i<n; i++)
			if(v[i] != c){
				v[i]->soloed = 1;
				whide(v[i]);
			}
	}
	barchanged();
}

/* the window gone: forget it */
void
deskforget(Window *w)
{
	int i;

	for(i=0; i<Maxdesk; i++)
		if(deskcur[i] == w)
			deskcur[i] = nil;
}

/*
 * fullscreen: the window's content fills the screen, its border just
 * outside it, over the bar; again, back where it was
 */
void
wfullscreen(Window *w)
{
	Image *i;
	Rectangle r;

	if(w == nil || w->deleted || Dx(w->screenr) <= 0)
		return;
	if(w->fullscreen)
		r = w->normr;
	else{
		w->normr = w->screenr;
		r = insetrect(screen->r, -Selborder);
	}
	i = allocwindow(wscreen, r, Refbackup, DNofill);
	if(i == nil)
		return;
	w->fullscreen = !w->fullscreen;
	incref(w);
	wcurrent(w);
	wtopme(w);
	wsendctlmesg(w, Reshaped, r, i);
	wclose(w);
}

/*
 * dark to light and back: the colours change in place, then
 * every window shown gets a new image, as after a resize, so it
 * repaints and its program redraws
 */
void
themeswitch(void)
{
	Window *v[Maxwin];
	Image *im;
	int i, n;

	themeset(!theme);
	draw(view, view->r, background, nil, ZP);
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
	bartop();
	barchanged();
	flushimage(display, 1);
}

/*
 * the eye's button 2 menu: the desktop's windows, top first,
 * then the hidden ones after a rule
 */
static char	*liststr[Maxwin+2];
static Window	*listw[Maxwin+2];
static Menu	listmenu = { liststr };

void
windowlist(Mousectl *mc)
{
	Window *v[Maxwin];
	int i, n, k;
	Point at;

	for(i=0; liststr[i]; i++){
		free(liststr[i]);
		liststr[i] = nil;
	}
	k = 0;
	n = deskwins(v, Shown, curdesk);
	for(i=n-1; i>=0; i--){
		listw[k] = v[i];
		liststr[k++] = estrdup(v[i]->label);
	}
	n = 0;
	for(i=0; i<nhidden && n<Maxwin; i++)
		if(hidden[i]->desk == curdesk && !hidden[i]->deskaway && hidden[i] != wkeyboard)
			v[n++] = hidden[i];
	if(n > 0 && k > 0){
		listw[k] = nil;
		liststr[k++] = estrdup("――――");
	}
	for(i=0; i<n; i++){
		listw[k] = v[i];
		liststr[k++] = estrdup(v[i]->label);
	}
	liststr[k] = nil;
	if(k == 0)
		return;
	listmenu.lasthit = 0;
	at = Pt(eyer.min.x, deskr.min.y);
	i = rmenuhit(2, mc, &listmenu, wscreen, &at);
	if(i < 0 || listw[i] == nil || !iswindow(listw[i]))
		return;
	if(Dx(listw[i]->screenr) <= 0)
		wunhide(listw[i]);
	else
		wmakecurrent(listw[i]);
}
