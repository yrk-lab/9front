#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include <thread.h>
#include <cursor.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <fcall.h>
#include "dat.h"
#include "fns.h"

/*
 * the look: window borders, focus marks, the status bar
 */

static Channel	*barc;	/* chan(ulong): redraw the status bar */

/*
 * fill r with gradient g, in bands over the height of span
 */
void
gradfill(Image *dst, Rectangle r, int g, Rectangle span)
{
	int k, h, y0, y1;
	Rectangle b;

	h = Dy(span);
	if(h <= 0)
		return;
	for(k=0; k<Nband; k++){
		y0 = span.min.y + h*k/Nband;
		y1 = span.min.y + h*(k+1)/Nband;
		b = Rect(r.min.x, max(y0, r.min.y), r.max.x, min(y1, r.max.y));
		if(b.min.y < b.max.y)
			draw(dst, b, grad[g][k], nil, ZP);
	}
}

int
wgrad(Window *w)
{
	if(w->sizing)
		return Gother;
	if(w->holding)
		return Ghold;
	if(w == input)
		return Gcur;
	return Gother;
}

/*
 * The focus animation: a window that becomes current lights its
 * whole border for Litfull ms, then the light drains down the sides
 * and opens at the bottom middle into the two focus marks, over
 * Nlit-1 frames of Litstep ms.  w->lit is the frame, from 1.  If
 * the frames come late (slow drawing), it jumps to the end.
 */
enum
{
	Litfull	= 600,
	Litstep	= 60,
	Nlit	= 6,
};

static void
litborder(Window *w, Rectangle r)
{
	int f, y, gap, mid;
	Image *c;

	c = role[DFocus];
	if(w->lit == 1){
		border(w->i, r, Focuswid, c, ZP);
		return;
	}
	f = w->lit - 1;	/* 1 to Nlit-1 */
	y = r.min.y + (Dy(r)-Focusup)*f/(Nlit-1);
	gap = (Dx(r)-2*Focuslen)*f/(Nlit-1);
	mid = (r.min.x+r.max.x)/2;
	draw(w->i, Rect(r.min.x, y, r.min.x+Focuswid, r.max.y), c, nil, ZP);
	draw(w->i, Rect(r.max.x-Focuswid, y, r.max.x, r.max.y), c, nil, ZP);
	draw(w->i, Rect(r.min.x, r.max.y-Focuswid, mid-gap/2, r.max.y), c, nil, ZP);
	draw(w->i, Rect(mid+gap/2, r.max.y-Focuswid, r.max.x, r.max.y), c, nil, ZP);
}

static void
litstep(Window *w)
{
	Wctlmesg wcm;

	wcm.type = Relit;
	wcm.r = ZR;
	wcm.p = nil;
	nbsend(w->cctl, &wcm);
}

static Channel	*litc;

static int
msec(void)
{
	return nsec()/1000000;
}

/*
 * one thread, in the main proc for its timers, steps every lit
 * window; it sleeps on litc while none is
 */
static void
litthread(void*)
{
	Window *w;
	Timer *t;
	int i, f, n, now, then;

	threadsetname("litthread");
	for(;;){
		recvul(litc);
		then = msec();
		do{
			t = timerstart(Litstep);
			recv(t->c, nil);
			timerstop(t);
			now = msec();
			n = 0;
			for(i=0; i<nwindow; i++){
				w = window[i];
				if(w->lit == 0)
					continue;
				f = 1;
				if(now-w->litt >= Litfull)
					f = 2 + (now-w->litt-Litfull)/Litstep;
				if(w->deleted || w != input || f >= Nlit || now-then > 4*Litstep)
					f = 0;	/* done, or frames too slow */
				if(f != w->lit){
					w->lit = f;
					if(!w->deleted)
						litstep(w);
				}
				if(f)
					n++;
			}
			then = now;
		}while(n > 0);
	}
}

void
litinit(void)
{
	litc = chancreate(sizeof(ulong), 1);
	threadcreate(litthread, nil, STACK);
}

/* light w's border: it has just become current, or is new */
void
wlight(Window *w)
{
	if(quiet)
		return;
	w->lit = 1;
	w->litt = msec();
	nbsendul(litc, 1);
}

/*
 * the focus marks, over the outer line and the gradient: from each
 * bottom corner along the bottom and up to the end of the corner,
 * the ends rounded by a pixel; devdraw draws the corners themselves
 * round, from the border's corner image
 */
static void
focusmarks(Image *i, Rectangle r)
{
	Image *c;
	int y;

	c = role[DFocus];
	y = r.max.y - Focuswid;
	draw(i, Rect(r.min.x, y, r.min.x+Focuslen-1, r.max.y), c, nil, ZP);
	draw(i, Rect(r.min.x+Focuslen-1, y+1, r.min.x+Focuslen, r.max.y-1), c, nil, ZP);
	draw(i, Rect(r.max.x-Focuslen+1, y, r.max.x, r.max.y), c, nil, ZP);
	draw(i, Rect(r.max.x-Focuslen, y+1, r.max.x-Focuslen+1, r.max.y-1), c, nil, ZP);
	y = r.max.y - Focusup;
	draw(i, Rect(r.min.x, y+1, r.min.x+Focuswid, r.max.y), c, nil, ZP);
	draw(i, Rect(r.min.x+1, y, r.min.x+Focuswid-1, y+1), c, nil, ZP);
	draw(i, Rect(r.max.x-Focuswid, y+1, r.max.x, r.max.y), c, nil, ZP);
	draw(i, Rect(r.max.x-Focuswid+1, y, r.max.x-1, y+1), c, nil, ZP);
}

/*
 * the 4 pixel border: a dark line, two pixels of gradient, a dark line;
 * the current window has focus marks at its bottom corners
 */
void
wborder(Window *w)
{
	Rectangle r, s;
	int g;

	if(w->i == nil)
		return;
	r = w->i->r;
	g = wgrad(w);
	border(w->i, r, 1, role[DBorder], ZP);
	s = insetrect(r, 1);
	gradfill(w->i, Rect(s.min.x, s.min.y, s.max.x, s.min.y+2), g, r);
	gradfill(w->i, Rect(s.min.x, s.max.y-2, s.max.x, s.max.y), g, r);
	gradfill(w->i, Rect(s.min.x, s.min.y, s.min.x+2, s.max.y), g, r);
	gradfill(w->i, Rect(s.max.x-2, s.min.y, s.max.x, s.max.y), g, r);
	border(w->i, insetrect(r, Selborder-1), 1, role[DBorder], ZP);
	if(w->lit > 0 && !w->sizing){
		litborder(w, r);
		wcomp(w);
		return;
	}
	if(w == input && !w->sizing)
		focusmarks(w->i, r);
	wcomp(w);
}

/*
 * the backdrop, under all windows: the desk's colour with the mark,
 * Glenda and the word Plan 9 (/lib/riva/logo, their outlines, drawn
 * at each monitor's dpi), in the desk mark's colour at the bottom right
 */
static Image	*logos[Maxmon];
static int	logodpi[Maxmon];	/* those after the first: what each was drawn at */
#define	logo	logos[0]

enum { Logomax = 64*1024, Logodpi = 125 };

/*
 * the dpi across for dy down: the same, but on a screen in a mode
 * the loader set not of the panel's shape (*bootaspect=w:h), which
 * the panel stretches, as the kernel draws the boot screen; of the
 * first monitor, where the boot screen is, on an extended screen
 */
static int
bootxdpi(int dy)
{
	char buf[32], *p;
	vlong w, h, x, y;
	int fd, n;

	if((fd = open("#ec/*bootaspect", OREAD)) < 0)
		return dy;
	n = read(fd, buf, sizeof buf-1);
	close(fd);
	if(n <= 0)
		return dy;
	buf[n] = 0;
	w = strtol(buf, &p, 10);
	if(*p++ != ':')
		return dy;
	h = strtol(p, nil, 10);
	x = Dx(mon[0].r);
	y = Dy(mon[0].r);
	if(w <= 0 || h <= 0 || x <= 0 || y <= 0)
		return dy;
	return dy*h*x / (w*y);
}

/*
 * the dpi the kernel draws the boot screen's logo at: the screen's
 * if the kernel knows it (vgactl's dpi line), else memlogo's own, not
 * libdraw's guess; off the console (no #v), the screen's
 */
static int
logody(void)
{
	char buf[1024], *p;
	int fd, n;

	if((fd = open("#v/vgactl", OREAD)) < 0)
		return display->dpi;
	n = read(fd, buf, sizeof buf-1);
	close(fd);
	if(n <= 0)
		return Logodpi;
	buf[n] = 0;
	if((p = strstr(buf, "\ndpi ")) != nil && atoi(p+5) > 0)
		return atoi(p+5);
	return Logodpi;
}

/* at the screen's dpi for the first monitor, m's as it is to that */
static Image*
readlogo(char *file, int m0)
{
	Memimage *m;
	Image *i;
	uchar *b;
	char *s;
	int fd, n, k, dy;

	if((fd = open(file, OREAD)) < 0)
		return nil;
	s = malloc(Logomax);
	n = 0;
	while(s != nil && n < Logomax && (k = read(fd, s+n, Logomax-n)) > 0)
		n += k;
	close(fd);
	if(s == nil)
		return nil;
	memimageinit();
	dy = logody();
	if(m0 == 0)
		m = memlogo(s, n, bootxdpi(dy), dy);
	else{
		dy = (dy*mon[m0].sdpi + mon[0].sdpi/2) / mon[0].sdpi;
		m = memlogo(s, n, dy, dy);
	}
	free(s);
	if(m == nil)
		return nil;
	i = nil;
	n = Dx(m->r)*Dy(m->r);
	if((b = malloc(n)) != nil && unloadmemimage(m, m->r, b, n) == n
	&& (i = allocimage(display, m->r, GREY8, 0, DNofill)) != nil)
		loadimage(i, i->r, b, n);
	free(b);
	freememimage(m);
	return i;
}

/* monitor m's logo: the first's unless their dpi differ */
static Image*
monlogo(int m)
{
	if(m == 0 || mon[m].sdpi == mon[0].sdpi)
		return logo;
	if(logos[m] == nil || logodpi[m] != mon[m].sdpi){
		freeimage(logos[m]);
		logos[m] = readlogo("/lib/riva/logo", m);
		logodpi[m] = mon[m].sdpi;
	}
	return logos[m];
}

void
backdrop(void)
{
	Rectangle r;
	Image *l;
	int i;

	if(logo == nil)
		logo = readlogo("/lib/riva/logo", 0);
	if(logo == nil || Dy(logo->r) > Dy(screen->r)/2 || Dx(logo->r) > Dx(screen->r)/2){
		background = role[DDesk];
		return;
	}
	if(background == nil || background == role[DDesk] || !eqrect(background->r, screen->r)){
		if(background != nil && background != role[DDesk])
			freeimage(background);
		background = allocimage(display, screen->r, screen->chan, 0, DNofill);
		if(background == nil){
			background = role[DDesk];
			return;
		}
	}
	draw(background, background->r, role[DDesk], nil, ZP);
	/* at each monitor's bottom right */
	for(i=0; i<nmon; i++){
		l = monlogo(i);
		if(l == nil || Dy(l->r) > Dy(mon[i].r)/2 || Dx(l->r) > Dx(mon[i].r)/2)
			continue;
		r = rectaddpt(l->r, subpt(mon[i].r.max, l->r.max));
		r = rectaddpt(r, Pt(-Dy(l->r)*19/100, -Dy(l->r)*11/100));
		draw(background, r, role[DDeskmark], l, l->r.min);
	}
}

/* a colour k/n of the way from a to b, both RGBA */
ulong
mixcol(ulong a, ulong b, int k, int n)
{
	ulong c;
	int i, x, y;

	c = 0;
	for(i=8; i<32; i+=8){
		x = a>>i & 0xFF;
		y = b>>i & 0xFF;
		c |= (ulong)(x + (y-x)*k/n) << i;
	}
	return c | 0xFF;
}

/*
 * riva's first frames on the bare console: the kernel's boot screen
 * again, the logo on the dark desk where the kernel drew it, held a
 * moment, then the desk and the logo fading in place to the theme's
 * colours, then the logo gliding to the backdrop's mark; on every
 * monitor at once, each with its own logo and mark
 */
enum { Bootdesk = 0x58585CFF, Bootlogo = 0xE8E8E6FF, Hold = 700, Steps = 16, Step = 25, Fades = 8 };

/* monitor m's logo in the glide, nil if it is too big, as for the backdrop and the kernel */
static Image*
glidelogo(int m)
{
	Image *l;

	l = monlogo(m);
	if(m > 0 && l != nil && (Dy(l->r) > Dy(mon[m].r)/2 || Dx(l->r) > Dx(mon[m].r)/2))
		return nil;
	return l;
}

/*
 * logo l's place on monitor m in frame k of Steps of the glide: from
 * the boot screen's (k = 0) to the backdrop's mark (k = Steps), easing
 * out
 */
static Rectangle
glidespot(Image *l, int m, int k)
{
	Rectangle s, r;
	Point p0, p1;

	s = mon[m].r;
	r = rectsubpt(l->r, l->r.min);
	p0 = Pt((s.min.x+s.max.x)/2, s.min.y + Dy(s)*467/1000);
	p0 = subpt(p0, divpt(r.max, 2));
	p1 = subpt(s.max, r.max);
	p1 = addpt(p1, Pt(-r.max.y*19/100, -r.max.y*11/100));
	p0.x += (p1.x-p0.x)*(k*(2*Steps-k))/(Steps*Steps);
	p0.y += (p1.y-p0.y)*(k*(2*Steps-k))/(Steps*Steps);
	return rectaddpt(r, p0);
}

/* what of r no monitor from m on shows, in c */
static void
fillgaps(Image *i, Rectangle r, int m, Image *c)
{
	Rectangle s;

	if(Dx(r) <= 0 || Dy(r) <= 0)
		return;
	if(m >= nmon){
		draw(i, r, c, nil, ZP);
		return;
	}
	s = r;
	if(!rectclip(&s, mon[m].r)){
		fillgaps(i, r, m+1, c);
		return;
	}
	fillgaps(i, Rect(r.min.x, r.min.y, r.max.x, s.min.y), m+1, c);
	fillgaps(i, Rect(r.min.x, s.max.y, r.max.x, r.max.y), m+1, c);
	fillgaps(i, Rect(r.min.x, s.min.y, s.min.x, s.max.y), m+1, c);
	fillgaps(i, Rect(s.max.x, s.min.y, r.max.x, s.max.y), m+1, c);
}

/*
 * all of i: each monitor's logo at its r on the desk, in colours k of
 * Fades from the boot screen's (0) to the theme's (Fades); the logo in
 * one piece, not to blink on a bare screen
 */
static int
glidedesk(Image *i, Rectangle *r, int k)
{
	Image *desk, *col, *t, *l;
	Rectangle clipr;
	int m, rc;

	rc = -1;
	desk = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, mixcol(Bootdesk, rolecol(DDesk), k, Fades));
	col = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, mixcol(Bootlogo, rolecol(DDeskmark), k, Fades));
	if(desk != nil && col != nil){
		rc = 0;
		clipr = i->clipr;
		for(m=0; m<nmon; m++){
			if(nmon > 1)
				replclipr(i, 0, mon[m].r);
			if((l = glidelogo(m)) == nil){
				draw(i, mon[m].r, desk, nil, ZP);
				continue;
			}
			t = allocimage(display, r[m], screen->chan, 0, DNofill);
			if(t == nil){
				rc = -1;
				break;
			}
			draw(t, r[m], desk, nil, ZP);
			draw(t, r[m], col, l, l->r.min);
			draw(i, r[m], t, nil, r[m].min);
			border(i, r[m], -(Dx(screen->r)+Dy(screen->r)), desk, ZP);
			freeimage(t);
		}
		if(nmon > 1){
			replclipr(i, 0, clipr);
			fillgaps(i, i->r, 0, desk);
		}
		flushimage(display, 1);
	}
	freeimage(desk);
	freeimage(col);
	return rc;
}

/*
 * the logo from o to r on i, on the theme's desk: scrolled there, then
 * the desk drawn only where that uncovers it
 */
static void
glidemove(Image *i, Rectangle o, Rectangle r)
{
	Rectangle e;

	draw(i, r, i, nil, o.min);
	if(rectXrect(o, r)){
		/* beside r, then above or below it */
		e = o;
		if(r.min.x > o.min.x)
			e.max.x = r.min.x;
		else
			e.min.x = r.max.x;
		draw(i, e, role[DDesk], nil, ZP);
		if(r.min.x > o.min.x)
			o.min.x = r.min.x;
		else
			o.max.x = r.max.x;
		if(r.min.y > o.min.y)
			o.max.y = r.min.y;
		else
			o.min.y = r.max.y;
	}
	draw(i, o, role[DDesk], nil, ZP);
}

/* frames 1 to n of what step draws, by the clock, Step ms apart */
static int
clocked(int n, int (*step)(Image*, int, void*), Image *i, void *a)
{
	vlong t0, t;
	int k;

	t0 = nsec();
	for(k=0; k<n;){
		t = (nsec()-t0)/1000000;
		k = t/Step + 1;
		if(k > n)
			k = n;
		if(step(i, k, a) < 0)
			return -1;
		t = (nsec()-t0)/1000000;
		if(k < n && t < (vlong)k*Step)
			sleep(k*Step - t);
	}
	return 0;
}

typedef struct Glide Glide;
struct Glide {
	int	from, to;
	Rectangle	r[Maxmon];
};

static int
fadestep(Image *i, int k, void *a)
{
	Glide *g;

	g = a;
	return glidedesk(i, g->r, g->from == 0? k : Fades-k);
}

static int
movestep(Image *i, int k, void *a)
{
	Glide *g;
	Rectangle o;
	Image *l;
	int m;

	g = a;
	for(m=0; m<nmon; m++){
		if((l = glidelogo(m)) == nil)
			continue;
		o = g->r[m];
		g->r[m] = glidespot(l, m, g->from < g->to? g->from+k : g->from-k);
		glidemove(i, o, g->r[m]);
	}
	flushimage(display, 1);
	return 0;
}

/*
 * the glide's frames from from to to (0 or Steps) after the first one
 * held hold ms, by the clock: a frame is the one due when it can be
 * drawn, so a slow screen drops frames instead of slowing the glide.
 * The colours fade only where the logo is the boot screen's, so the
 * move is on one desk: a frame there is a scroll, not the whole screen
 */
static void
glide(Image *i, int from, int to, int hold)
{
	Glide g;
	Image *l;
	int m;

	g.from = from;
	g.to = to;
	for(m=0; m<nmon; m++)
		if((l = glidelogo(m)) != nil)
			g.r[m] = glidespot(l, m, from);
	if(glidedesk(i, g.r, from == 0? 0 : Fades) < 0)
		return;
	sleep(hold);
	if(from == 0 && clocked(Fades, fadestep, i, &g) < 0)
		return;
	clocked(Steps, movestep, i, &g);
	if(to == 0){
		g.from = Steps;
		clocked(Fades, fadestep, i, &g);
	}
}

void
bootglide(void)
{
	if(logo == nil || background == role[DDesk])
		return;
	glide(screen, 0, Steps, Hold);
}

/*
 * riva's last frames, at fshalt (wsys/ctl halt): the windows and the
 * bar gone under the backdrop, then the glide backwards, the logo back
 * where the kernel's boot screen draws it, which takes over as riva goes
 */
void
haltglide(void)
{
	Image *i;

	if(logo == nil || background == role[DDesk])
		return;
	i = allocwindow(wscreen, screen->r, Refnone, DNofill);
	if(i == nil)
		return;
	glide(i, Steps, 0, Hold/2);
}

/*
 * the status bar
 */
static char *days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static char *months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static Rectangle
barrect(void)
{
	Rectangle r;

	r = curmon->r;
	r.max.y = r.min.y+barheight;
	return r;
}

/* r on the desktop, in little in m */
Rectangle
minirect(Rectangle m, Rectangle r)
{
	r = rectsubpt(r, deskr.min);
	r.min.x = m.min.x + r.min.x*Dx(m)/Dx(deskr);
	r.max.x = m.min.x + r.max.x*Dx(m)/Dx(deskr);
	r.min.y = m.min.y + r.min.y*Dy(m)/Dy(deskr);
	r.max.y = m.min.y + r.max.y*Dy(m)/Dy(deskr);
	if(r.max.x <= r.min.x)
		r.max.x = r.min.x+1;
	if(r.max.y <= r.min.y)
		r.max.y = r.min.y+1;
	rectclip(&r, m);
	return r;
}

/* where things are on the bar, for clicks */
static Image	*dimmask;	/* leaves 60% of what is under it */
static Image	*edgemask;	/* lets 55% through */

/*
 * the label being edited, if editing: its text in a frame on the
 * bar, selected, ticked and snarfed as in a window
 */
enum { Maxlabel = 256 };
static int	editing;
static int	editmon;	/* on this monitor's bar */
static int	editsweep;	/* button 1 selects: the frame has the selection */
static Rune	editr[Maxlabel+1];
static int	nedit;
static uint	eq0, eq1;
static uint	editorg;	/* the first rune shown of a label too long */
static Frame	editf;
static Rectangle	editrect;
static void	editdraw(void);

/*
 * desktop d in little: its windows, its current one lit; a fullscreen
 * space's window is its picture in little
 */
static void
drawmini(Image *b, Rectangle m, int d)
{
	Window *v[Maxwin], *w, *c;
	Rectangle r;
	int i, n;

	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++){
		w = window[i];
		if(w->deleted || w == wkeyboard || w->desk != d || !onmon(w))
			continue;
		if(d == curdesk ? Dx(w->screenr) > 0 : w->deskaway)
			v[n++] = w;
	}
	qsort(v, n, sizeof v[0], wtopcmp);
	c = d == curdesk ? input : deskcur[d];
	draw(b, m, role[DDesk], nil, ZP);
	for(i=0; i<n; i++){
		w = v[i];
		r = Dx(w->screenr) > 0 ? w->screenr : w->i->r;
		if(w->fullscreen && deskfrom[d] != 0){
			shrink(b, minirect(m, r), w->i, w->i->r);
			continue;
		}
		draw(b, minirect(m, r), role[w == c ? DOutlinehi : DOutline], nil, ZP);
		border(b, minirect(m, r), 1, role[DBorder], ZP);
	}
	if(d == curdesk){
		border(b, insetrect(m, -1), 1, role[DBorder], ZP);
		border(b, insetrect(m, -2), 1, role[DFocus], ZP);
		border(b, insetrect(m, -3), 1, role[DBorder], ZP);
	}else{
		draw(b, m, role[DBar], dimmask, ZP);
		border(b, insetrect(m, -1), 1, role[DTextdim], ZP);
	}
}

/*
 * antialiased discs of radius rad, 2rad square, as masks: the
 * coverage of each pixel, from 4×4 samples
 */
static Image*
aadisc(int rad)
{
	static Image *disc[32];
	uchar *buf;
	int x, y, i, j, n, d;
	double px, py;

	if(rad <= 0 || rad >= nelem(disc))
		return nil;
	if(disc[rad] != nil)
		return disc[rad];
	d = 2*rad;
	buf = emalloc(d*d);
	for(y=0; y<d; y++)
		for(x=0; x<d; x++){
			n = 0;
			for(j=0; j<4; j++)
				for(i=0; i<4; i++){
					px = x + (i+0.5)/4 - rad;
					py = y + (j+0.5)/4 - rad;
					if(px*px + py*py <= rad*rad)
						n++;
				}
			buf[y*d+x] = n*255/16;
		}
	disc[rad] = allocimage(display, Rect(0, 0, d, d), GREY8, 0, DBlack);
	if(disc[rad] != nil)
		loadimage(disc[rad], disc[rad]->r, buf, d*d);
	free(buf);
	return disc[rad];
}

/* a mask of r with its corners rounded to rad; the caller frees it */
static Image*
roundmask(Rectangle r, int rad)
{
	Image *m, *d;
	Rectangle c;
	int i;

	m = allocimage(display, r, GREY8, 0, DWhite);
	if(m == nil)
		return nil;
	if(rad > Dx(r)/2)
		rad = Dx(r)/2;
	if(rad > Dy(r)/2)
		rad = Dy(r)/2;
	d = aadisc(rad);
	if(d == nil)
		return m;
	for(i=0; i<4; i++){
		c.min.x = i&1? r.max.x-rad : r.min.x;
		c.min.y = i&2? r.max.y-rad : r.min.y;
		c.max = addpt(c.min, Pt(rad, rad));
		draw(m, c, display->black, nil, ZP);
		gendraw(m, c, display->white, ZP, d, Pt(i&1? rad : 0, i&2? rad : 0));
	}
	return m;
}

/* draw src over r of dst through a mask rounding its corners to rad */
void
roundfill(Image *dst, Rectangle r, int rad, Image *src, Point sp)
{
	Image *m;

	if(Dx(r) <= 0 || Dy(r) <= 0)
		return;
	m = roundmask(r, rad);
	gendraw(dst, r, src, sp, m, r.min);
	freeimage(m);
}

/*
 * the contour of a thin window round r, corners rounded to rad: a
 * line of the border's colour, inside it a line of outline gradient
 * gr (Gother an inactive window's, Gcur the current one's), and
 * inside that col
 */
void
contourg(Image *dst, Rectangle r, int rad, Image *col, int gr)
{
	Image *g;
	Rectangle r1;

	roundfill(dst, r, rad, role[DBorder], ZP);
	r1 = insetrect(r, 1);
	g = allocimage(display, r1, screen->chan, 0, DNofill);
	if(g != nil){
		gradfill(g, r1, gr, r1);
		roundfill(dst, r1, rad-1, g, r1.min);
		freeimage(g);
	}
	roundfill(dst, insetrect(r, 2), rad-2, col, ZP);
}

void
contour(Image *dst, Rectangle r, int rad, Image *col)
{
	contourg(dst, r, rad, col, Gother);
}

/*
 * sun and moon: a capsule with both, the current theme's in a round
 * knob, the other dim
 */
/* an antialiased disc of radius rad round c */
static void
disc(Image *b, Point c, int rad, Image *col)
{
	roundfill(b, Rect(c.x-rad, c.y-rad, c.x+rad, c.y+rad), rad, col, ZP);
}

/* a moon about 11 across, its dark side cut in bg */
static void
moon(Image *b, Point c, int r, Image *col, Image *bg)
{
	disc(b, c, r, col);
	disc(b, Pt(c.x+r/2, c.y-r/2), r*5/6, bg);
}

/* a sun: a disc and eight rays */
static void
sun(Image *b, Point c, int r, Image *col)
{
	int i;
	double a;

	disc(b, c, r/2, col);
	for(i=0; i<8; i++){
		a = i*PI/4;
		line(b, Pt(c.x+0.72*r*cos(a)+0.5, c.y+0.72*r*sin(a)+0.5),
			Pt(c.x+0.98*r*cos(a)+0.5, c.y+0.98*r*sin(a)+0.5), Endsquare, Endsquare, 0, col, ZP);
	}
}

/*
 * sun and moon: a capsule with the moon at its left and the sun at
 * its right, the current theme's in a round knob, the other dim
 */
static void
drawpill(Image *b, Rectangle p)
{
	static Image *sixty;
	Rectangle k;
	Point mc, sc, kc;
	Image *t;
	int cy, kr;

	if(sixty == nil)
		sixty = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x999999FF);
	contour(b, p, Dy(p)/2, role[DBar]);
	cy = (p.min.y+p.max.y)/2;
	kr = Dy(p)/2-2;
	mc = Pt(p.min.x+Dy(p)/2+3, cy);
	sc = Pt(p.max.x-Dy(p)/2-3, cy);
	kc = theme == 0? mc : sc;
	/* the knob: the back colour in a ring of dim text at 60% */
	k = Rect(kc.x-kr, kc.y-kr, kc.x+kr, kc.y+kr);
	t = allocimage(display, k, screen->chan, 0, DNofill);
	if(t != nil){
		draw(t, k, b, nil, k.min);
		roundfill(t, k, kr, role[DTextdim], ZP);
		draw(b, k, t, sixty, ZP);
		freeimage(t);
	}
	roundfill(b, insetrect(k, 1), kr-1, role[DBack], ZP);
	if(theme == 0){
		moon(b, mc, kr*3/4, role[DText], role[DBack]);
		sun(b, sc, kr*3/4, role[DTextdim]);
	}else{
		moon(b, mc, kr*3/4, role[DTextdim], role[DBar]);
		sun(b, sc, kr*3/4, role[DText]);
	}
}

void
drawbar(void)
{
	Rectangle r, m, f;
	Point p;
	int x, d, cy, n, wid, right;
	char clock[32], *s;
	Tm *tm;

	if(bar == nil)
		return;
	r = bar->r;
	draw(bar, r, role[DBar], nil, ZP);
	draw(bar, Rect(r.min.x, r.max.y-1, r.max.x, r.max.y), role[DBorder], nil, ZP);
	cy = r.min.y+2 + chipht/2;

	/*
	 * the overview's mark: three windows, a tall one at the left and
	 * two stacked at its right, edged in text at 55% over the bar,
	 * filled with the back colour, the lower one lit as the current
	 */
	x = r.min.x+10;
	n = (chipht*7/10-2)/2;	/* the mark is 2n+2 high */
	wid = 3*n/2+1+n+1;
	tilesr = Rect(x-6, r.min.y, x+wid+6, r.max.y);
	for(d=0; d<3; d++){
		f.min = Pt(x, cy-n-1);
		f.max = Pt(x+3*n/2, cy+n+1);
		if(d > 0){
			f.min.x = f.max.x+1;
			f.max.x = x+wid;
			if(d == 1)
				f.max.y = f.min.y+n;
			else
				f.min.y += n+1;
		}
		draw(bar, f, role[DText], edgemask, ZP);
		draw(bar, insetrect(f, 1), role[d == 2? DOutlinehi : DBack], nil, ZP);
	}
	if(kprintnew && wkprint != nil && ishidden(wkprint))
		fillellipse(bar, Pt(x+wid, cy-n-1), 2, 2, role[DAlert], ZP);
	else
		kprintnew = 0;
	x += wid+14;

	/* the desktops */
	m = barband(0, 0);
	n = Dy(m);
	wid = n*Dx(deskr)/Dy(deskr);
	for(d=0; d<ndesk; d++){
		m = barband(x, x+wid);
		minir[d] = insetrect(m, -3);
		drawmini(bar, m, d);
		x = m.max.x+10;
	}
	plusr = ZR;
	if(ndesk < Maxdesk){
		plusr = barband(x, x+n);
		m = insetrect(plusr, 3);
		draw(bar, Rect(m.min.x, cy, m.max.x, cy+1), role[DTextdim], nil, ZP);
		draw(bar, Rect((m.min.x+m.max.x)/2, m.min.y, (m.min.x+m.max.x)/2+1, m.max.y), role[DTextdim], nil, ZP);
		x = plusr.max.x+10;
	}
	/* the launcher's mark: three by three dots */
	launchr = barband(x, x+n);
	m = insetrect(launchr, 3);
	for(d=0; d<9; d++){
		Point c;

		c = Pt(m.min.x+(d%3)*(Dx(m)-2)/2, m.min.y+(d/3)*(Dy(m)-2)/2);
		draw(bar, Rpt(c, addpt(c, Pt(2, 2))), role[DTextdim], nil, ZP);
	}
	x = launchr.max.x+10;
	x += 4;

	/* right to left: the theme, the clock, the other items */
	/* a chip 2.3 times as wide as high */
	piller = barband(r.max.x-12-chipht*23/10, r.max.x-12);
	drawpill(bar, piller);
	tm = localtime(time(0));
	if(clockshort)
		snprint(clock, sizeof clock, "%.2d:%.2d", tm->hour, tm->min);
	else
		snprint(clock, sizeof clock, "%s %d %s  %.2d:%.2d",
			days[tm->wday], tm->mday, months[tm->mon], tm->hour, tm->min);
	p = Pt(piller.min.x-16-stringwidth(font, clock), bartexty());
	string(bar, p, role[DTextdim], ZP, font, clock);
	right = drawitems(bar, p.x-16, cy, Rect(p.x-4, r.min.y, piller.min.x-8, r.max.y));

	/* the current window's label, between */
	labelr = Rect(x, r.min.y, right, r.max.y);
	if(editing && curmonn() == editmon){
		/* a chip, lit as the current window is */
		n = frmargin(font);
		/* some room even if there is none */
		f = barband(x-4, max(labelr.max.x, x+8*n+8));
		contourg(bar, f, Dy(f)/4, role[DBackalt], Gcur);
		/* the text where the label has it */
		editrect = Rect(x-n, bartexty(), f.max.x-8, bartexty()+font->height);
		editdraw();
		return;
	}
	if(input == nil || input->deleted || input->label == nil)
		return;
	/* its face before it, as high as the text */
	if(input->icon != nil && Dx(labelr) > 3*font->height){
		f = Rect(x, bartexty(), x+font->height, bartexty()+font->height);
		shrink(bar, f, input->icon, input->icon->r);
		x += font->height+6;
		labelr.min.x = x;
	}
	s = input->label;
	n = strlen(s);
	wid = Dx(labelr);
	while(n > 0 && stringnwidth(font, s, n) > wid)
		n--;
	stringn(bar, Pt(x, bartexty()), role[DTextdim], ZP, font, s, n);
}

static int	floating;	/* the bar is down over a window, from away */

/*
 * a button went down on the bar: act on it.
 * 0 if the point is not on the bar, or the bar is away
 */
int
barclick(Mouse *m)
{
	int d, b;

	if(!barunder(m->xy))
		return 0;
	b = m->buttons;
	if(ptinrect(m->xy, tilesr)){
		if(b & 1)
			overview();
		else if(b & 2)
			windowlist(mousectl);
		else if(b & 4)
			button3menu();
		return 1;
	}
	for(d=0; d<ndesk; d++)
		if(ptinrect(m->xy, minir[d])){
			if(b & 1)
				deskgo(d);
			else if((b & 2) && d == curdesk && input != nil)
				desksolo(input, !desksoloed(input));
			else if(b & 4)
				button3menu();
			return 1;
		}
	if(ptinrect(m->xy, plusr)){
		if(b & 1)
			desknew();
		else if(b & 4)
			button3menu();
		return 1;
	}
	if(ptinrect(m->xy, launchr)){
		if(b & 1)
			nbsendul(cmdc, Clauncher);
		else if(b & 4)
			button3menu();
		return 1;
	}
	if(ptinrect(m->xy, piller)){
		if(b & 1)
			themeswitch();
		return 1;
	}
	if(itemclick(m))
		return 1;
	if(ptinrect(m->xy, labelr)){
		if(b & 1)
			labeledit(labelr);
		else if((b & 2) && input != nil && input->fullscreen)
			wfullscreen(input);
		else if(b & 4)
			button3menu();
		return 1;
	}
	if(b & 4)
		button3menu();
	return 1;
}

/* the first rune to show, for the tick or the selection's end to be seen */
static void
editscroll(void)
{
	int wid;

	wid = Dx(editrect) - 2*frmargin(font) - FRTICKW;
	if(eq1 < editorg)
		editorg = eq1;
	while(editorg < eq1 && runestringnwidth(font, editr+editorg, eq1-editorg) > wid)
		editorg++;
	/* no room left empty at the right */
	while(editorg > 0 && runestringnwidth(font, editr+editorg-1, nedit-editorg+1) <= wid)
		editorg--;
}

/*
 * the label's frame drawn anew on the bar, its selection or tick
 * shown.  The bar is drawn while button 1 selects, too: frselect goes
 * on with the same text, and what it has selected so far stays
 */
static void
editdraw(void)
{
	Image *c[NCOL];
	uint p0, p1;

	if(editsweep){
		p0 = editf.p0;
		p1 = editf.p1;
	}else{
		editscroll();
		p0 = eq0 > editorg? eq0-editorg : 0;
		p1 = eq1-editorg;
	}
	memmove(c, cols, sizeof c);
	c[BACK] = role[DBackalt];
	c[TEXT] = role[DText];
	frclear(&editf, 0);
	editf.tickstyle = Lit;
	frinit(&editf, editrect, font, bar, c);
	/* not over the chip's edge */
	editf.entire.min.x = editf.r.min.x-2;
	frinsert(&editf, editr+editorg, editr+nedit, 0);
	p0 = min(p0, editf.nchars);
	p1 = min(p1, editf.nchars);
	frdrawsel(&editf, frptofchar(&editf, p0), p0, p1, 1);
	editf.p0 = p0;
	editf.p1 = p1;
}

/*
 * runes q0 to q1 of the label replaced by n of r, selected then if
 * sel; the label is one line, so a newline or tab in r is a space
 */
static void
editreplace(uint q0, uint q1, Rune *r, int n, int sel)
{
	int i;

	if(nedit-(int)(q1-q0)+n > Maxlabel)
		n = Maxlabel - (nedit-(q1-q0));
	if(n < 0)
		n = 0;
	runemove(editr+q0+n, editr+q1, nedit-q1);
	for(i=0; i<n; i++)
		editr[q0+i] = r[i] < ' ' || r[i] == 0x7F? ' ' : r[i];
	nedit += n - (q1-q0);
	eq0 = sel? q0 : q0+n;
	eq1 = q0+n;
}

static void
editsnarf(void)
{
	if(eq1 == eq0)
		return;
	nsnarf = eq1-eq0;
	snarf = runerealloc(snarf, nsnarf);
	snarfversion++;
	runemove(snarf, editr+eq0, nsnarf);
	putsnarf();
}

static void
editpaste(void)
{
	int n;

	getsnarf();
	/* a line snarfed whole: its newline is not for the label */
	for(n=nsnarf; n>0 && snarf[n-1]=='\n'; n--)
		;
	if(n > 0)
		editreplace(eq0, eq1, snarf, n, 1);
}

/* a double click at q: the word there, or all of it at either end */
static void
editword(uint q)
{
	eq0 = eq1 = q;
	if(q == 0 || q == nedit){
		eq0 = 0;
		eq1 = nedit;
		return;
	}
	while(eq1 < nedit && isalnum(editr[eq1]))
		eq1++;
	while(eq0 > 0 && isalnum(editr[eq0-1]))
		eq0--;
}

static char *editmenustr[] = { "cut", "paste", "snarf", nil };
static Menu editmenu = { editmenustr };

/* a button down in the label: select with 1, chords and menu as in a window */
static void
editmouse(void)
{
	static ulong msec;
	static uint clickq;
	uint q;
	int b;

	if(mouse->buttons & 1){
		q = editorg + frcharofpt(&editf, mouse->xy);
		if(eq0 == eq1 && q == clickq && mouse->msec-msec < 500){
			editword(q);
			msec = 0;
			drawbars();
			flushimage(display, 1);
			while(mouse->buttons == 1)
				readmouse(mousectl);
		}else{
			clickq = q;
			msec = mouse->msec;
			editsweep = 1;
			frselect(&editf, mousectl);
			editsweep = 0;
			eq0 = editorg + editf.p0;
			eq1 = editorg + editf.p1;
		}
		/* chords: 2 cuts, 3 pastes, as in a window */
		while(mouse->buttons & 1){
			b = mouse->buttons;
			if(b & 2){
				editsnarf();
				editreplace(eq0, eq1, nil, 0, 0);
			}else if(b & 4)
				editpaste();
			else{
				readmouse(mousectl);
				continue;
			}
			drawbars();
			flushimage(display, 1);
			while(mouse->buttons == b)
				readmouse(mousectl);
		}
	}else if(mouse->buttons & 2){
		switch(rmenuhit(2, mousectl, &editmenu, wscreen, 0)){
		case 0:
			editsnarf();
			editreplace(eq0, eq1, nil, 0, 0);
			break;
		case 1:
			editpaste();
			break;
		case 2:
			editsnarf();
			break;
		}
	}
	while(mouse->buttons)
		readmouse(mousectl);
}

/* a key typed into the label; 0 when it is done */
static int
editkey(Rune r)
{
	uint q;

	switch(r){
	case '\n':
	case Kesc:
		return 0;
	case Kleft:
		if(eq0 > 0)
			eq0--;
		eq1 = eq0;
		break;
	case Kright:
		if(eq1 < nedit)
			eq1++;
		eq0 = eq1;
		break;
	case Khome:
	case 0x01:	/* ^A */
		eq0 = eq1 = 0;
		break;
	case Kend:
	case 0x05:	/* ^E */
		eq0 = eq1 = nedit;
		break;
	case Kbs:
		if(eq0 == eq1 && eq0 > 0)
			eq0--;
		editreplace(eq0, eq1, nil, 0, 0);
		break;
	case 0x15:	/* ^U: to the start */
		editreplace(0, eq0, nil, 0, 0);
		break;
	case 0x17:	/* ^W: the word before */
		q = eq0;
		while(q > 0 && !isalnum(editr[q-1]))
			q--;
		while(q > 0 && isalnum(editr[q-1]))
			q--;
		editreplace(q, eq1, nil, 0, 0);
		break;
	default:
		if(r >= ' ' && r < KF)
			editreplace(eq0, eq1, &r, 1, 0);
		break;
	}
	return 1;
}

/*
 * edit the current window's label in place, as text in a window:
 * button 1 selects, button 2 cuts, pastes and snarfs, and the
 * chords too; Return, Esc or a click off the label keeps it
 */
void
labeledit(Rectangle)
{
	Window *w;
	Channel *k;
	char *s, *t;
	Rune r;
	Alt alts[3];

	w = input;
	if(w == nil || w->deleted)
		return;
	incref(w);
	nedit = 0;
	editorg = 0;
	for(t=w->label; t!=nil && *t && nedit<Maxlabel; ){
		t += chartorune(&r, t);
		editreplace(nedit, nedit, &r, 1, 0);
	}
	eq0 = eq1 = nedit;
	editmon = curmonn();
	memset(&editf, 0, sizeof editf);
	editing = 1;
	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	drawbars();
	flushimage(display, 1);
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	for(;;){
		if(alt(alts) == 0){
			if(mouse->buttons == 0)
				continue;
			if(!ptinrect(mouse->xy, editrect))
				break;
			editmouse();
		}else{
			if(*s != 'c'){
				free(s);
				continue;
			}
			chartorune(&r, s+1);
			free(s);
			if(!editkey(r))
				break;
		}
		drawbars();
		flushimage(display, 1);
	}
	kbdgrab = nil;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	editing = 0;
	frclear(&editf, 1);
	memset(&editf, 0, sizeof editf);
	if(!w->deleted){
		editr[nedit] = 0;
		free(w->label);
		w->label = smprint("%S", editr);
	}
	wclose(w);
	drawbars();
	flushimage(display, 1);
}

static void
barthread(void*)
{
	threadsetname("barthread");
	for(;;){
		recvul(barc);
		if(barheld || quiet)
			continue;
		drawbars();
		flushimage(display, 1);
	}
}

static void
clockproc(void*)
{
	threadsetname("clockproc");
	for(;;){
		sleep(30*1000);
		nbsendul(barc, 1);
	}
}

/*
 * every item on the bar sits in one band, the chip: the font's
 * height and 4, even, 2 under the top of the bar and 2 over its
 * bottom with its line.  Framed items are chips, a thin window's
 * contour round them; text is set in the band by the font's height.
 */
Rectangle
barband(int x0, int x1)
{
	return Rect(x0, bar->r.min.y+2, x1, bar->r.min.y+2+chipht);
}

int
bartexty(void)
{
	return bar->r.min.y+2 + (chipht-font->height)/2;
}

void
chip(Image *b, Rectangle r)
{
	contour(b, r, Dy(r)/4, role[DBar]);
}

static void	barland(void);

/* (re)make the status bar for the screen as it is now */
void
barinit(void)
{
	Mon *c;
	int i;

	c = curmon;
	for(i=0; i<nmon; i++){
		setmon(i);
		chipht = font->height+4;
		chipht += chipht&1;
		barheight = chipht+4;
		deskr = curmon->r;
		if(!nobar)
			deskr.min.y += barheight;
		freeimage(bar);
		bar = allocwindow(wscreen, barrect(), Refbackup, DNofill);
		if(bar == nil)
			error("can't allocate status bar");
		compmark(bar, Kbar);
	}
	setmon(c-mon);
	if(barc == nil){
		dimmask = allocimage(display, Rect(0,0,1,1), GREY8, 1, 0x666666FF);
		edgemask = allocimage(display, Rect(0,0,1,1), GREY8, 1, 0x8C8C8CFF);
		barc = chancreate(sizeof(ulong), 1);
		threadcreate(barthread, nil, STACK);
		proccreate(clockproc, nil, STACK);
		iteminit();
	}
	for(i=0; i<nmon; i++){
		setmon(i);
		barland();
	}
	setmon(c-mon);
	drawbars();
}

/* every monitor's bar, the one worked on last: its items' places are the ones kept */
void
drawbars(void)
{
	Mon *c;
	int i;

	c = curmon;
	for(i=0; i<nmon; i++){
		if(&mon[i] == c)
			continue;
		setmon(i);
		drawbar();
	}
	setmon(c-mon);
	drawbar();
}

/*
 * windows are never over the bar: keep it on top,
 * unless the window on top is fullscreen
 */
/* the top window shown, if it is fullscreen */
Window*
topfull(void)
{
	Window *w, *t;
	int i;

	t = nil;
	for(i=0; i<nwindow; i++){
		w = window[i];
		if(!w->deleted && onmon(w) && Dx(w->screenr) > 0 && (t == nil || w->topped > t->topped))
			t = w;
	}
	if(t != nil && t->fullscreen && t->i != nil)
		return t;
	return nil;
}

/* the bar is away: nobar, or a fullscreen window on top */
static int
away(void)
{
	return nobar || topfull() != nil;
}

static void
bartop1(void)
{
	Window *t;

	if(bar == nil)
		return;
	t = topfull();
	if(t != nil && !floating){
		topwindow(t->i);
		return;
	}
	topwindow(bar);
}

void
bartop(void)
{
	Mon *c;
	int i;

	c = curmon;
	for(i=0; i<nmon; i++){
		setmon(i);
		bartop1();
	}
	if(overviewing)
		overviewtop();
	setmon(c-mon);
}

/*
 * Over a fullscreen window the bar is away, under it; with nobar it
 * is away above the screen.  Pushing the
 * mouse on against the top of the screen, Pushes moves there in a
 * row, each within Pushtime of the last and not going across, for
 * Pushhold at least, brings it down over the window, floating, its
 * shadow over the window: touching the top on the way to a window's
 * tag does not.  There it works as ever.  A second after the mouse
 * leaves it, it goes back up.
 */
enum
{
	Pushes	= 8,
	Pushtime	= 200,	/* ms */
	Pushhold	= 300,	/* ms */
	Barhold	= 1000,	/* ms */
	Floattime	= 120,	/* ms, coming down or going up */
};

static int	pushes;
static vlong	firstpush, lastpush;
static Point	lastxy;
static vlong	leftat;	/* ms, when the mouse left the floating bar; 0 if on it */

/* the bar's top dy below the screen's */
static void
barat(int dy)
{
	originwindow(bar, bar->r.min, Pt(curmon->r.min.x, curmon->r.min.y+dy));
}

static void
barmove(int from, int to)
{
	vlong t0;
	int t, k;

	t0 = nsec();
	for(;;){
		t = (nsec()-t0)/(Floattime*1000LL);
		if(t > 1000)
			t = 1000;
		k = 1000 - (1000-t)*(1000-t)/1000;
		barat(from + (to-from)*k/1000);
		flushimage(display, 1);
		if(t == 1000)
			break;
		sleep(10);
	}
}

/* the bar back in its place: on top, under a fullscreen window, or above the screen */
static void
barland(void)
{
	floating = 0;
	leftat = 0;
	if(nobar){
		barat(-barheight);
		compmark(bar, Kplain);
	}else{
		barat(0);
		compmark(bar, Kbar);
	}
	bartop();
	flushimage(display, 1);
}

static void
sinkproc(void*)
{
	sleep(Barhold);
	nbsendul(cmdc, Cbarsink);
}

/* a second after the mouse left the floating bar: it goes up */
void
barsink(void)
{
	Window *t;

	if(!floating || leftat == 0 || nsec()/1000000 - leftat < Barhold-50 || ptinrect(mouse->xy, bar->r))
		return;
	if(!away()){
		barland();
		return;
	}
	barmove(0, -barheight);
	t = topfull();
	if(nobar || t == nil){
		barland();
		return;
	}
	floating = 0;
	leftat = 0;
	/* moving a window brings it to the front: the window over it after */
	barat(0);
	topwindow(t->i);
	compmark(bar, Kbar);
	flushimage(display, 1);
}

/* the bar, away, down over the screen, floating */
static void
floatdown(void)
{
	floating = 1;
	leftat = 0;
	barat(-barheight);
	compmark(bar, composing > 1? Kfloat : Kbar);
	topwindow(bar);
	drawbar();
	barmove(-barheight, 0);
}

/* the mouse moved: 1 if the floating bar took it */
int
barfloat(Mouse *m)
{
	vlong now;

	if(bar == nil)
		return 0;
	now = nsec()/1000000;
	if(floating){
		if(!away()){
			barland();
			return 0;
		}
		if(!ptinrect(m->xy, bar->r)){
			if(leftat == 0){
				leftat = now;
				proccreate(sinkproc, nil, 1024);
			}
			return 0;
		}
		leftat = 0;
		riosetcursor(nil);
		if(m->buttons){
			barclick(m);
			while(mousectl->buttons)
				readmouse(mousectl);
			if(!away())
				barland();
		}
		return 1;
	}
	return barpush(m);
}

/* the mouse pushed against the top, the bar away: down it comes, 1 */
int
barpush(Mouse *m)
{
	vlong now;

	if(bar == nil || floating)
		return 0;
	if(m->buttons || m->xy.y > curmon->r.min.y || !away()){
		pushes = 0;
		return 0;
	}
	now = nsec()/1000000;
	if(pushes > 0 && now-lastpush < Pushtime && abs(m->xy.x-lastxy.x) <= 2)
		pushes++;
	else{
		pushes = 1;
		firstpush = now;
	}
	lastpush = now;
	lastxy = m->xy;
	if(pushes < Pushes || now-firstpush < Pushhold)
		return 0;
	pushes = 0;
	floatdown();
	return 1;
}

/*
 * a switch from was, the fullscreen window on top before it, nil if
 * none: if it brought another fullscreen window up, the bar comes down
 * over it as when the mouse is pushed against the top, its labels
 * saying which window it is, and goes up as after the mouse leaves it
 */
void
barpeek(Window *was)
{
	Window *t;

	t = topfull();
	if(bar == nil || floating || t == nil || t == was)
		return;
	floatdown();
	if(!ptinrect(mouse->xy, bar->r)){
		leftat = nsec()/1000000;
		proccreate(sinkproc, nil, 1024);
	}
}

/*
 * the bar in its strip, or away as over a fullscreen window, the
 * strip the windows': none of them moves
 */
void
barshow(int on)
{
	Mon *c;
	int i;

	if(nobar == !on)
		return;
	nobar = !on;
	c = curmon;
	for(i=0; i<nmon; i++){
		setmon(i);
		deskr = curmon->r;
		if(!nobar)
			deskr.min.y += barheight;
		barland();
	}
	setmon(c-mon);
	backdrop();
	draw(view, view->r, background, nil, ZP);
	bartop();
	drawbars();
	flushimage(display, 1);
}

/* the desktop on the bar at p, -1 if none */
int
barmini(Point p)
{
	int d;

	for(d=0; d<ndesk; d++)
		if(ptinrect(p, minir[d]))
			return d;
	return -1;
}

/* p is on the bar's + for a new desktop */
int
barplus(Point p)
{
	return barunder(p) && ptinrect(p, plusr);
}

/* p is on the bar, as shown, floating or over Overview */
int
barunder(Point p)
{
	return bar != nil && (!away() || floating || overviewing) && ptinrect(p, bar->r);
}

/* p is on something on the bar that Delete takes away: a graph, a desktop, a space */
int
barhover(Point p)
{
	return barunder(p) && (barmini(p) >= 0 || graphat(p) >= 0);
}

/*
 * Delete on the bar at p, as button 3's drop: a graph goes; a
 * desktop goes, its windows to its neighbour's, unless it is the
 * last; a fullscreen space's window leaves fullscreen, back on its
 * desktop.  Nothing is closed.
 */
void
bardelete(Point p)
{
	int d, i;

	if(!barunder(p))
		return;
	if((i = graphat(p)) >= 0){
		graphdrop(i);
		barchanged();
		return;
	}
	if((d = barmini(p)) >= 0)
		deskgone(d);
}

/* Delete on desktop or space d */
void
deskgone(int d)
{
	Window *w;
	int i, n;

	if(deskfrom[d] != 0){
		if(!overviewing)
			spaceleave(d);
		else if((w = spacewin(d)) != nil)
			fullquit(w);
		return;
	}
	n = 0;
	for(i=0; i<ndesk; i++)
		if(deskfrom[i] == 0)
			n++;
	if(n > 1)
		deskdelete(d);
}

static Image	*popi;	/* the desktop popped under a drag */
static int	popd = -1;

/*
 * a window w dragged to p, nil when the drag is over: on a desktop on
 * the bar, that desktop popped half as big again, tinted and outlined
 * in the focus colour; on +, + so.  The desktop a drop at p would
 * send w to, ndesk for a new one, -1 for none: off the bar, on w's
 * own desktop or on a fullscreen space.  With the bar away, a drag
 * against the top of the screen brings it down as the mouse does
 */
int
bardrag(Window *w, Point p)
{
	static Image *tint;
	Rectangle m, r;
	int d, dx, dy;

	d = -1;
	if(w != nil && bar != nil){
		if(away() && !floating && !overviewing && p.y <= curmon->r.min.y)
			floatdown();
		if(barunder(p)){
			d = barmini(p);
			if(d >= 0 && (deskfrom[d] != 0 || d == w->desk && onmon(w)))
				d = -1;
			else if(d < 0 && ptinrect(p, plusr))
				d = ndesk;
		}
	}
	if(d == popd)
		return d;
	freeimage(popi);
	popi = nil;
	popd = d;
	if(d < 0){
		flushimage(display, 1);
		return d;
	}
	m = d < ndesk ? insetrect(minir[d], 3) : plusr;
	dx = Dx(m)/4;
	dy = Dy(m)/4;
	r = Rect(m.min.x-dx, m.min.y-dy, m.max.x+dx, m.max.y+dy);
	popi = allocwindow(wscreen, insetrect(r, -2), Refbackup, DNofill);
	if(popi == nil)
		return d;
	if(tint == nil)
		tint = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x383838FF);
	if(d < ndesk)
		drawmini(popi, r, d);
	else{
		draw(popi, r, role[DBar], nil, ZP);
		m = insetrect(r, Dx(r)/4);
		draw(popi, Rect(m.min.x, (r.min.y+r.max.y)/2, m.max.x, (r.min.y+r.max.y)/2+2), role[DText], nil, ZP);
		draw(popi, Rect((m.min.x+m.max.x)/2-1, m.min.y, (m.min.x+m.max.x)/2+1, m.max.y), role[DText], nil, ZP);
	}
	draw(popi, r, role[DFocus], tint, ZP);
	border(popi, insetrect(r, -2), 2, role[DFocus], ZP);
	flushimage(display, 1);
	return d;
}

/* something the bar shows has changed */
void
barchanged(void)
{
	if(barc != nil)
		nbsendul(barc, 1);
}
