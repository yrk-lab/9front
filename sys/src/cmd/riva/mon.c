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
 * Monitors.  A screen extended over several monitors (see vga(3):
 * the display lines in vgactl) has a status bar and desktops on
 * each; a window is on one monitor, the one its middle is on, and
 * on one of that monitor's desktops.  With no display lines, or
 * riva in a window, the whole screen is one monitor.
 */

/* the monitors' parts of the screen and dpi from vgactl; 0 if none */
static int
readmons(Rectangle *r, int *dpi, int max)
{
	char buf[2048], *l, *e, *f[6];
	int fd, n, k;

	fd = open("/dev/vgactl", OREAD);
	if(fd < 0)
		fd = open("#v/vgactl", OREAD);
	if(fd < 0)
		return 0;
	n = read(fd, buf, sizeof buf-1);
	close(fd);
	if(n <= 0)
		return 0;
	buf[n] = 0;
	k = 0;
	for(l=buf; l!=nil && *l!=0 && k<max; l=e){
		if((e = strchr(l, '\n')) != nil)
			*e++ = 0;
		/* display minx miny maxx maxy [dpi] */
		n = tokenize(l, f, nelem(f));
		if(n < 5 || n > 6 || strcmp(f[0], "display") != 0)
			continue;
		r[k] = Rect(atoi(f[1]), atoi(f[2]), atoi(f[3]), atoi(f[4]));
		dpi[k] = n == 6 ? atoi(f[5]) : 0;
		r[k] = rectaddpt(r[k], screen->r.min);
		/* not this screen's (riva in a window): one monitor */
		if(!rectinrect(r[k], screen->r) || Dx(r[k]) <= 0 || Dy(r[k]) <= 0)
			return 0;
		k++;
	}
	return k;
}

/*
 * the monitors as the screen is now; monitors kept keep their
 * desktops, new ones get two.  Windows on monitors gone are left
 * for resized() to bring to the first.
 */
void
moninit(void)
{
	Rectangle r[Maxmon];
	int dpi[Maxmon], i, n, cur;

	n = readmons(r, dpi, Maxmon);
	if(n == 0){
		n = 1;
		r[0] = screen->r;
		dpi[0] = 0;
	}
	cur = curmon != nil ? curmon - mon : 0;
	for(i=0; i<n; i++){
		if(i >= nmon){
			memset(&mon[i], 0, sizeof mon[i]);
			mon[i].mndesk = 2;
		}
		mon[i].r = r[i];
		mon[i].dpi = dpi[i];
		mon[i].mdeskr = r[i];
	}
	for(i=n; i<nmon; i++){
		freeimage(mon[i].mbar);
		memset(&mon[i], 0, sizeof mon[i]);
	}
	nmon = n;
	curmon = &mon[cur < n ? cur : 0];
}

/* the monitor p is on, else the nearest */
int
monat(Point p)
{
	int i, d, b, bd;
	Rectangle r;

	b = 0;
	bd = -1;
	for(i=0; i<nmon; i++){
		r = mon[i].r;
		if(ptinrect(p, r))
			return i;
		d = 0;
		if(p.x < r.min.x)
			d += r.min.x - p.x;
		else if(p.x >= r.max.x)
			d += p.x - r.max.x + 1;
		if(p.y < r.min.y)
			d += r.min.y - p.y;
		else if(p.y >= r.max.y)
			d += p.y - r.max.y + 1;
		if(bd < 0 || d < bd){
			b = i;
			bd = d;
		}
	}
	return b;
}

/* monitor m the one worked on */
void
setmon(int m)
{
	if(m < 0 || m >= nmon)
		m = 0;
	curmon = &mon[m];
}

int
curmonn(void)
{
	return curmon - mon;
}

/* w is on the monitor worked on */
int
onmon(Window *w)
{
	return w->mon == curmon - mon;
}

/*
 * w moved or resized: if its middle is now on another monitor,
 * it goes there, onto the desktop shown
 */
void
wmonfix(Window *w)
{
	Rectangle r;
	Mon *o;
	int m;

	r = w->screenr;
	if(nmon < 2 || w->deleted || Dx(r) <= 0 || w->fullscreen)
		return;
	m = monat(Pt((r.min.x+r.max.x)/2, (r.min.y+r.max.y)/2));
	if(m == w->mon)
		return;
	o = &mon[w->mon];
	if(w->desk >= 0 && w->desk < Maxdesk && o->mdeskcur[w->desk] == w)
		o->mdeskcur[w->desk] = nil;
	w->mon = m;
	w->desk = mon[m].mcurdesk;
	barchanged();
}

/* r moved from monitor o to n, where it was on o, kept inside n's desktop */
static Rectangle
monput(Rectangle r, Mon *o, Mon *n)
{
	Rectangle d;

	d = n->mdeskr;
	r = rectaddpt(rectsubpt(r, o->r.min), n->r.min);
	if(Dx(r) > Dx(d))
		r.max.x = r.min.x + Dx(d);
	if(Dy(r) > Dy(d))
		r.max.y = r.min.y + Dy(d);
	if(r.max.x > d.max.x)
		r = rectaddpt(r, Pt(d.max.x-r.max.x, 0));
	if(r.max.y > d.max.y)
		r = rectaddpt(r, Pt(0, d.max.y-r.max.y));
	if(r.min.x < d.min.x)
		r = rectaddpt(r, Pt(d.min.x-r.min.x, 0));
	if(r.min.y < d.min.y)
		r = rectaddpt(r, Pt(0, d.min.y-r.min.y));
	return r;
}

/*
 * w, shown and not fullscreen, to monitor m, onto its desktop d (-1:
 * the one shown), in the same place there; on a desktop not shown it
 * goes hidden
 */
void
monsend(Window *w, int m, int d)
{
	Mon *o, *n;
	Rectangle r;
	Image *i;

	if(w == nil || w->deleted || w->fullscreen || m < 0 || m >= nmon || Dx(w->screenr) <= 0)
		return;
	n = &mon[m];
	if(d < 0 || d >= n->mndesk)
		d = n->mcurdesk;
	if(n->mdeskfrom[d] != 0)
		d = n->mdeskfrom[d]-1;
	if(m == w->mon){
		deskmove(w, d);
		return;
	}
	o = &mon[w->mon];
	if(w->desk >= 0 && w->desk < Maxdesk){
		if(o->mdeskcur[w->desk] == w)
			o->mdeskcur[w->desk] = nil;
		if(o->mdeskfrom[w->desk] != 0)
			nbsendul(cmdc, Cspaces);
	}
	r = monput(w->screenr, o, n);
	w->mon = m;
	w->desk = d;
	if(d != n->mcurdesk){
		w->deskaway = 1;
		whideat(w, r);
	}else{
		i = allocwindow(wscreen, r, Refbackup, DNofill);
		if(i == nil)
			return;
		incref(w);
		wsendctlmesg(w, Reshaped, r, i);
		wclose(w);
	}
	barchanged();
}

/*
 * fullscreen w with its space to monitor m: the space goes from its
 * monitor, and a new one comes after the desktop m shows; w is there
 * at m's size, hidden till that space is shown
 */
void
fullsend(Window *w, int m)
{
	Mon *o, *n;
	Window *v;
	int s, from, t, i;

	if(w == nil || w->deleted || !w->fullscreen || m < 0 || m >= nmon || m == w->mon)
		return;
	o = &mon[w->mon];
	n = &mon[m];
	s = w->desk;
	if(s < 0 || s >= o->mndesk || o->mdeskfrom[s] == 0 || n->mndesk >= Maxdesk)
		return;
	setmon(w->mon);
	from = deskfrom[s]-1;
	if(curdesk == s)
		deskswitch(from, 0);
	/* any other window on the space stays, on the desktop it came from */
	for(i=0; i<nwindow; i++){
		v = window[i];
		if(v != w && !v->deleted && onmon(v) && v->desk == s)
			v->desk = from;
	}
	w->desk = -1;
	deskcut(s);
	w->mon = m;
	setmon(m);
	t = curdesk;
	if(deskfrom[t] != 0)
		t = deskfrom[t]-1;
	deskput(t+1);
	deskfrom[t+1] = t+1;
	w->desk = t+1;
	w->deskaway = 1;
	w->normr = monput(w->normr, o, n);
	whideat(w, insetrect(n->r, -Selborder));
	barchanged();
}

/*
 * r of a window on a monitor that was at o, now at n: moved and
 * scaled with it
 */
Rectangle
monmap(Rectangle r, Rectangle o, Rectangle n)
{
	Point a, b;

	if(eqrect(o, n) || Dx(o) <= 0 || Dy(o) <= 0)
		return r;
	a = subpt(o.max, o.min);
	b = subpt(n.max, n.min);
	r = rectsubpt(r, o.min);
	r.min.x = r.min.x*b.x/a.x;
	r.min.y = r.min.y*b.y/a.y;
	r.max.x = r.max.x*b.x/a.x;
	r.max.y = r.max.y*b.y/a.y;
	return rectaddpt(r, n.min);
}

/*
 * Unplugged and back.  The windows of a monitor unplugged move to
 * the first, scaled to it: those of its desktop shown onto the
 * first's desktop shown, those of its other desktops onto desktops
 * added for them, fullscreen ones onto spaces of their own.  Each
 * keeps where it was; when a monitor of the same size comes back
 * in the same place, they go back to it as they were.
 */
static struct {
	Point	size;	/* 0: none gone */
	int	gndesk;	/* its desktops, spaces left out */
	int	cur;	/* the one shown */
} gone[Maxmon];
static int	deskmap[Maxmon][Maxdesk];	/* a gone monitor's desktop: the first's it went to */
static uchar	back[Maxmon];		/* the monitor come back */

/* desktop d of m counted without the spaces before it */
static int
ordinal(Mon *m, int d)
{
	int i, n;

	n = 0;
	for(i=0; i<d && i<Maxdesk; i++)
		if(m->mdeskfrom[i] == 0)
			n++;
	return n;
}

/* the desktop d is, or the one its space came from */
static int
origin(Mon *m, int d)
{
	if(d >= 0 && d < Maxdesk && m->mdeskfrom[d] != 0)
		return m->mdeskfrom[d]-1;
	return d;
}

/* a desktop added to m: a guest, or a space after desktop from (+1) */
static int
monadd(Mon *m, int from, int guest)
{
	int s;

	if(m->mndesk >= Maxdesk)
		return -1;
	s = m->mndesk++;
	m->mdeskcur[s] = nil;
	m->mdeskfrom[s] = from;
	m->mguest[s] = guest;
	return s;
}

/*
 * after moninit, with the monitors as they were (old, oldn, at
 * oldr): desktops on the first for the monitors gone, and those
 * come back set up as they were
 */
void
monlost(Mon *old, int oldn, Rectangle *oldr)
{
	Mon *o, *z;
	int g, d, t, cur, i, n;

	z = &mon[0];
	for(g=nmon; g<oldn; g++){
		o = &old[g];
		cur = origin(o, o->mcurdesk);
		gone[g].size = subpt(oldr[g].max, oldr[g].min);
		gone[g].gndesk = ordinal(o, o->mndesk);
		gone[g].cur = ordinal(o, cur);
		for(d=0; d<Maxdesk; d++){
			deskmap[g][d] = origin(z, z->mcurdesk);
			if(d >= o->mndesk || o->mdeskfrom[d] != 0 || d == cur)
				continue;
			if((t = monadd(z, 0, 1)) >= 0)
				deskmap[g][d] = t;
		}
	}
	for(i=0; i<Maxmon; i++)
		back[i] = 0;
	for(i=oldn; i<nmon; i++){
		if(gone[i].size.x <= 0 || !eqpt(gone[i].size, subpt(mon[i].r.max, mon[i].r.min)))
			continue;
		back[i] = 1;
		n = gone[i].gndesk;
		if(n < 1)
			n = 1;
		mon[i].mndesk = n;
		mon[i].mcurdesk = gone[i].cur < n ? gone[i].cur : n-1;
		gone[i].size = ZP;
	}
}

/*
 * where w goes now the monitors are as they are, from old: kept on
 * its monitor, moved off one gone, or back to its own; *moved if it
 * changed monitor, *full if it is fullscreen there
 */
Rectangle
monmove(Window *w, Mon *old, int oldn, Rectangle *oldr, int *movedp)
{
	Rectangle nr;
	Mon *o;
	int g, d, base, sp, t, s, i;

	*movedp = 0;
	g = w->mon;
	if(g < 0 || g >= oldn)
		g = 0;
	w->mon = g;
	if(g >= nmon){
		/* its monitor gone: to the first */
		o = &old[g];
		d = w->desk;
		if(d < 0 || d >= o->mndesk)
			d = 0;
		sp = o->mdeskfrom[d] != 0;
		base = origin(o, d);
		w->home = g+1;
		w->homedesk = ordinal(o, base);
		w->homefull = w->fullscreen && sp;
		w->homeshown = w->homefull && d == o->mcurdesk;
		w->homecur = w == input;
		nr = w->homefull ? w->normr : w->i->r;
		w->homer = rectsubpt(nr, oldr[g].min);
		w->mon = 0;
		*movedp = 1;
		t = deskmap[g][base];
		if(w->homefull && (s = monadd(&mon[0], t+1, 0)) >= 0){
			w->desk = s;
			w->normr = monmap(w->normr, oldr[g], mon[0].r);
			return insetrect(mon[0].r, -Selborder);
		}
		w->fullscreen = 0;
		w->desk = t;
		return monmap(nr, oldr[g], mon[0].r);
	}
	i = w->home-1;
	if(i >= oldn && i < nmon && back[i]){
		/* back where it was */
		w->home = 0;
		w->mon = i;
		*movedp = 1;
		d = w->homedesk;
		if(d >= mon[i].mndesk)
			d = mon[i].mndesk-1;
		nr = rectaddpt(w->homer, mon[i].r.min);
		if(w->homefull && (s = monadd(&mon[i], d+1, 0)) >= 0){
			w->desk = s;
			w->fullscreen = 1;
			w->normr = nr;
			if(w->homeshown)
				mon[i].mcurdesk = s;
			return insetrect(mon[i].r, -Selborder);
		}
		w->fullscreen = 0;
		w->desk = d;
		return nr;
	}
	if(w->fullscreen && mon[g].mdeskfrom[w->desk] != 0)
		return insetrect(mon[g].r, -Selborder);
	return monmap(w->i->r, oldr[g], mon[g].r);
}
