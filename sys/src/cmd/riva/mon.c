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

/* the monitors' parts of the screen from vgactl; 0 if none */
static int
readmons(Rectangle *r, int max)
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
		if(tokenize(l, f, nelem(f)) != 5 || strcmp(f[0], "display") != 0)
			continue;
		r[k] = Rect(atoi(f[1]), atoi(f[2]), atoi(f[3]), atoi(f[4]));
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
	int i, n, cur;

	n = readmons(r, Maxmon);
	if(n == 0){
		n = 1;
		r[0] = screen->r;
	}
	cur = curmon != nil ? curmon - mon : 0;
	for(i=0; i<n; i++){
		if(i >= nmon){
			memset(&mon[i], 0, sizeof mon[i]);
			mon[i].mndesk = 2;
		}
		mon[i].r = r[i];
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
