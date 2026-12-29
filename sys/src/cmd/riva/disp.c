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
 * The displays item, on the bar with two displays connected: an
 * icon for how they are used, and a panel to choose Mirror, Extend
 * or This screen only, and for Extend the side the other display
 * is on: left, right (the default), above or below.  What is
 * connected and lit comes from
 * aux/vga -D, run in a proc at start, when the panel opens and after
 * a resize, never polled; the panel shows what was last read and
 * never waits for it.  A lit built-in panel counts as connected
 * though its EDID read fails, as it does while another aux/vga
 * reads DDC, and a -D that reads nothing changes nothing.  Two displays lit is
 * extend if vgactl has two display lines then, else a mirror; where
 * the second line's part lies from the first's is the side.  A
 * choice is aux/vga -l, run in a proc of its own; the new screen
 * comes as a resize.
 */

enum
{
	Ndisp	= 8,
	Mmirror	= 0,
	Mextend,
	Monly,
	Nmode,

	/* Extend's sides, as aux/vga's @side; the panel shows them in this order */
	Sleft	= 0,
	Sright,
	Sabove,
	Sbelow,
	Nside,
};

typedef struct Disp Disp;
struct Disp
{
	char	name[16];
	int	conn;
	int	on;
	int	dx;		/* its mode, 0 unknown */
	int	dy;
};

typedef struct Dreq Dreq;
struct Dreq
{
	char	*sel;		/* for aux/vga -l, nil for -D only */
};

static Lock	displk;
static Disp	disp[Ndisp];
static int	ndisp;
static int	dpanel = -1;	/* the built-in panel's, else the first connected */
static int	dother = -1;	/* the other connected */
static int	ndline;		/* vgactl's display lines */
static int	dside = Sright;	/* the second's side of the first, extended */
static char	disperr[128];	/* the last choice's error */
static Channel	*dispc;	/* chan(Dreq*) */
static Rectangle	dispr;

static char	*modename[Nmode] = { "Mirror", "Extend", "This screen only" };
static char	*modeword[Nmode] = { "mirror", "extend", "only" };
static char	*sidename[Nside] = { "Left", "Right", "Above", "Below" };
static char	*sideword[Nside] = { "left", "right", "above", "below" };

/* aux/vga with args; its output, stdout and stderr, in out; 0 if it went well */
static int
runvga(char **argv, char *out, int nout)
{
	Waitmsg *w;
	int p[2], fd, pid, n, m, ok;

	out[0] = 0;
	if(pipe(p) < 0)
		return -1;
	switch(pid = rfork(RFPROC|RFFDG|RFNOTEG)){
	case -1:
		close(p[0]);
		close(p[1]);
		return -1;
	case 0:
		close(p[0]);
		dup(p[1], 1);
		dup(p[1], 2);
		close(p[1]);
		if((fd = open("/dev/null", OREAD)) >= 0){
			dup(fd, 0);
			close(fd);
		}
		exec("/bin/aux/vga", argv);
		fprint(2, "exec aux/vga: %r\n");
		_exits("exec");
	}
	close(p[1]);
	m = 0;
	while(m < nout-1 && (n = read(p[0], out+m, nout-1-m)) > 0)
		m += n;
	out[m] = 0;
	close(p[0]);
	ok = -1;
	while((w = wait()) != nil){
		if(w->pid == pid){
			ok = w->msg[0] == 0? 0 : -1;
			free(w);
			break;
		}
		free(w);
	}
	return ok;
}

static int
builtin(char *name)
{
	return strcmp(name, "lvds") == 0 || strcmp(name, "edp") == 0;
}

/* aux/vga -D's lines: number, connector, connected, on, the monitor's mode */
static void
dispscan(void)
{
	static char buf[4096];
	char *argv[] = { "vga", "-D", nil };
	char *l, *e, *f[8], *x;
	Disp d[Ndisp];
	Rectangle dr[2];
	int n, i, nf, p, o, o2, side;

	n = 0;
	runvga(argv, buf, sizeof buf);
	for(l=buf; l != nil && *l != 0 && n < Ndisp; l=e){
		if((e = strchr(l, '\n')) != nil)
			*e++ = 0;
		nf = tokenize(l, f, nelem(f));
		if(nf < 4 || f[0][0] < '0' || f[0][0] > '9')
			continue;
		memset(&d[n], 0, sizeof d[n]);
		snprint(d[n].name, sizeof d[n].name, "%s", f[1]);
		/*
		 * a built-in panel that is lit is there though its EDID
		 * read failed; one that is dark and says none is a
		 * connector with no panel on it, as edp on an lvds laptop
		 */
		d[n].on = strcmp(f[3], "on") == 0;
		d[n].conn = strcmp(f[2], "connected") == 0 || (builtin(f[1]) && d[n].on);
		if(nf > 4 && (x = strchr(f[4], 'x')) != nil && strstr(f[4], "cm") == nil){
			d[n].dx = atoi(f[4]);
			d[n].dy = atoi(x+1);
		}
		n++;
	}
	if(n == 0)
		return;	/* aux/vga failed this time: keep what was known */
	p = o = -1;
	for(i=0; i<n; i++)
		if(d[i].conn && builtin(d[i].name)){
			p = i;
			break;
		}
	for(i=0; i<n; i++){
		if(!d[i].conn)
			continue;
		if(p < 0)
			p = i;
		else if(i != p && o < 0)
			o = i;
	}
	o2 = 0;
	side = Sright;
	if(readfile("/dev/vgactl", buf, sizeof buf) != nil || readfile("#v/vgactl", buf, sizeof buf) != nil)
		for(l=buf; (l = strstr(l, "display ")) != nil; l++)
			if(l == buf || l[-1] == '\n' || l[-1] == 0){
				/* display minx miny maxx maxy [dpi] */
				if(o2 < 2 && (e = strchr(l, '\n')) != nil){
					*e = 0;
					if(tokenize(l, f, nelem(f)) >= 5)
						dr[o2] = Rect(atoi(f[1]), atoi(f[2]), atoi(f[3]), atoi(f[4]));
					l = e;
				}
				o2++;
			}
	if(o2 > 1){
		if(dr[1].max.x <= dr[0].min.x)
			side = Sleft;
		else if(dr[1].max.y <= dr[0].min.y)
			side = Sabove;
		else if(dr[1].min.y >= dr[0].max.y)
			side = Sbelow;
	}
	lock(&displk);
	ndline = o2;
	dside = side;
	memmove(disp, d, n*sizeof d[0]);
	ndisp = n;
	dpanel = p;
	dother = o;
	unlock(&displk);
}

static void
dispproc(void*)
{
	char buf[1024], *argv[4], *l, *e;
	Dreq *q, *n;
	int o;

	threadsetname("dispproc");
	for(;;){
		q = recvp(dispc);
		/* of those that came meanwhile only the newest choice */
		while((n = nbrecvp(dispc)) != nil){
			if(n->sel == nil){
				free(n);
				continue;
			}
			free(q->sel);
			free(q);
			q = n;
		}
		if(q->sel != nil){
			argv[0] = "vga";
			argv[1] = "-l";
			argv[2] = q->sel;
			argv[3] = nil;
			if(runvga(argv, buf, sizeof buf) < 0){
				/* the last line it printed */
				l = buf;
				while((e = strchr(l, '\n')) != nil && e[1] != 0)
					l = e+1;
				if(e != nil)
					*e = 0;
				lock(&displk);
				snprint(disperr, sizeof disperr, "%s", *l? l : "aux/vga failed");
				unlock(&displk);
			}else{
				lock(&displk);
				disperr[0] = 0;
				unlock(&displk);
			}
		}
		o = dother;
		dispscan();
		if(o >= 0 && dother < 0){
			/* gone, or a DDC read that clashed: ask again */
			sleep(1500);
			dispscan();
		}
		barchanged();
		free(q->sel);
		free(q);
	}
}

static void
dispreq(char *sel)
{
	Dreq *q;

	q = emalloc(sizeof *q);
	q->sel = sel != nil? estrdup(sel) : nil;
	if(nbsendp(dispc, q) != 1){
		free(q->sel);
		free(q);
	}
}

void
dispinit(void)
{
	dispc = chancreate(sizeof(Dreq*), 16);
	proccreate(dispproc, nil, STACK);
	dispreq(nil);
}

/* the screen changed: what is connected and lit, again */
void
dispresized(void)
{
	if(dispc != nil)
		dispreq(nil);
}

/* how the two are used now */
static int
dispmode(void)
{
	if(dpanel < 0 || dother < 0 || !disp[dpanel].on || !disp[dother].on)
		return Monly;
	return ndline > 1? Mextend : Mmirror;
}

/* the widest screen the 3D engine draws, 0 for no limit: 2048 on Gen3 */
static int
max3d(void)
{
	static int lim = -1;
	static ulong gen3[] = { 0x2582, 0x2592, 0x2772, 0x27a2, 0x27ae };
	Dir *d;
	char name[64], buf[64], *p;
	int fd, i, j, n;

	if(lim >= 0)
		return lim;
	lim = 0;
	if((fd = open("#$/pci", OREAD)) < 0)
		return lim;
	n = dirreadall(fd, &d);
	close(fd);
	for(i=0; i<n && lim == 0; i++){
		if(strstr(d[i].name, "ctl") == nil)
			continue;
		snprint(name, sizeof name, "#$/pci/%s", d[i].name);
		if(readfile(name, buf, sizeof buf) == nil || strncmp(buf, "03.", 3) != 0)
			continue;
		if((p = strstr(buf, "8086/")) == nil)
			continue;
		for(j=0; j<nelem(gen3); j++)
			if(strtoul(p+5, nil, 16) == gen3[j])
				lim = 2048;
	}
	if(n > 0)
		free(d);
	return lim;
}

/* Extend's screen at side s: its size, 0 if a mode is unknown */
static Point
extsize(int s)
{
	Disp *p, *o;

	p = &disp[dpanel];
	o = &disp[dother];
	if(p->dx == 0 || o->dx == 0)
		return ZP;
	if(s == Sabove || s == Sbelow)
		return Pt(p->dx > o->dx? p->dx : o->dx, p->dy+o->dy);
	return Pt(p->dx+o->dx, p->dy > o->dy? p->dy : o->dy);
}

/* Extend's width at side s, too wide for the chip: why, else nil */
static char*
toowide(int s, char *buf, int n)
{
	int w, lim;

	lim = max3d();
	if(lim == 0 || dpanel < 0 || dother < 0)
		return nil;
	w = extsize(s).x;
	if(w <= lim)
		return nil;
	snprint(buf, n, "%d px wide: over this chip's %d px", w, lim);
	return buf;
}

/* the selector for mode m, Extend at side s */
static char*
dispsel(int m, int s, char *buf, int n)
{
	char *p, *e;

	p = disp[dpanel].name;
	e = disp[dother].name;
	switch(m){
	case Mmirror:
		snprint(buf, n, "auto,%s+%s", p, e);
		break;
	case Mextend:
		if(s == Sright)
			snprint(buf, n, "auto,%s,%s", p, e);
		else
			snprint(buf, n, "auto,%s,%s@%s", p, e, sideword[s]);
		break;
	default:
		snprint(buf, n, "auto,%s", p);
		break;
	}
	return buf;
}

/*
 * the icon's coverage for mode m, ih high: on a 25 by 17 grid, one
 * display shape, 16 by 10 with corners of 2, on a stand, a stem
 * 1.5 by 2 and a foot 1.5 high; Extend's two are 11.5 by 7.2 side
 * by side, or 12 by 6.5 one on the other, the top one with no stand,
 * the other's drawn larger.  A mirror's back display is cut 1.5
 * clear of the front one.
 */
static double
display1(double x, double y, double sx, double sy, double w, double h)
{
	double d, a;

	d = boxdist(x, y, sx+w/2, sy+h/2, w/2, h/2, 2);
	a = boxdist(x, y, sx+w/2, sy+h+0.5, 0.75, 1, 0);
	if(a < d)
		d = a;
	a = boxdist(x, y, sx+w/2, sy+h+2.25, w*0.22, 0.75, 0.75);
	if(a < d)
		d = a;
	return d;
}

/* the screen part alone, no stand */
static double
screen1(double x, double y, double sx, double sy, double w, double h)
{
	return boxdist(x, y, sx+w/2, sy+h/2, w/2, h/2, 2);
}

static Image*
dispmask(int ih, int m, int side)
{
	static struct { int h, m; Image *i; } cache[8];
	static int next;
	Image *im;
	uchar *buf;
	double s, x, y, a, b;
	int i, w, px, py;

	if(m == Mextend)
		m = Nmode+side;
	for(i=0; i<nelem(cache); i++)
		if(cache[i].i != nil && cache[i].h == ih && cache[i].m == m)
			return cache[i].i;
	s = ih/17.0;
	w = 25*s + 0.5;
	buf = emalloc(w*ih);
	for(py=0; py<ih; py++)
		for(px=0; px<w; px++){
			x = (px+0.5)/s;
			y = (py+0.5)/s;
			switch(m){
			case Mmirror:
				b = cover(display1(x, y, 9, 0, 16, 10)*s);
				b *= 1 - cover(boxdist(x, y, 8, 10.5, 9.5, 8, 3.5)*s);
				a = cover(display1(x, y, 0, 4, 16, 10)*s);
				if(b > a)
					a = b;
				break;
			case Nmode+Sleft:
			case Nmode+Sright:
				a = cover(display1(x, y, 0, 3.4, 11.5, 7.2)*s);
				b = cover(display1(x, y, 13.5, 3.4, 11.5, 7.2)*s);
				if(b > a)
					a = b;
				break;
			case Nmode+Sabove:
			case Nmode+Sbelow:
				a = cover(screen1(x, y, 6.5, 0, 12, 6.5)*s);
				b = cover(display1(x, y, 6.5, 7.5, 12, 6.5)*s);
				if(b > a)
					a = b;
				break;
			default:
				a = cover(display1(x, y, 4.5, 2, 16, 10)*s);
				break;
			}
			buf[py*w+px] = a*255 + 0.5;
		}
	im = allocimage(display, Rect(0, 0, w, ih), GREY8, 0, DBlack);
	if(im != nil)
		loadimage(im, im->r, buf, w*ih);
	free(buf);
	if(im != nil){
		i = next++ % nelem(cache);
		freeimage(cache[i].i);
		cache[i].h = ih;
		cache[i].m = m;
		cache[i].i = im;
	}
	return im;
}

/* the item, right to left from x: its left end */
int
dispdraw(Image *b, int x)
{
	Image *m;
	Rectangle r;
	int md, sd;

	lock(&displk);
	if(dpanel < 0 || dother < 0){
		unlock(&displk);
		dispr = ZR;
		return x;
	}
	md = dispmode();
	sd = dside;
	unlock(&displk);
	if((m = dispmask(17*Dy(bar->r)/29, md, sd)) == nil)
		return x;
	r = rectaddpt(m->r, Pt(x-4-Dx(m->r), bar->r.min.y+(Dy(bar->r)-Dy(m->r))/2));
	draw(b, r, role[DTextdim], m, ZP);
	dispr = Rect(r.min.x-2, bar->r.min.y, r.max.x+2, bar->r.max.y);
	return r.min.x - 10;
}

int
dispat(Point p)
{
	return dpanel >= 0 && dother >= 0 && ptinrect(p, dispr);
}

/* the dim text two fifths of the way out of the panel's back */
static Image*
dispoff(void)
{
	return allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1,
		mixcol(rolecol(DBackalt), rolecol(DTextdim), 2, 5));
}

typedef struct Dpanel Dpanel;
struct Dpanel
{
	Image	*c;
	Image	*off;
	Rectangle	r;
	Rectangle	row[Nmode];
	char	why[Nmode][64];
	int	gone[Nmode];	/* greyed */
	int	cur;
	int	cside;		/* the side now, extended */
	int	side;		/* Extend's side chosen in the panel */
	Rectangle	chip[Nside];	/* Extend's sides, in its row */
	char	swhy[Nside][64];	/* Extend's second line for each */
	int	sgone[Nside];
	char	hdr[40];
	char	foot[128];
	int	alert;
};

static void
panelrow(Dpanel *p, int i, int lit)
{
	Image *m, *c;
	Rectangle r;
	int ih, x, y, k;

	r = p->row[i];
	draw(p->c, r, role[DBackalt], nil, ZP);
	if(lit && !p->gone[i]){
		roundfill(p->c, r, 6, role[DOutlinelo], ZP);
		draw(p->c, Rect(r.min.x, r.min.y+(Dy(r)-12)/2, r.min.x+3, r.min.y+(Dy(r)+12)/2), role[DFocus], nil, ZP);
	}
	if(i == p->cur){
		roundfill(p->c, r, 6, role[DFocus], ZP);
		roundfill(p->c, insetrect(r, 1), 5, lit? role[DOutlinelo] : role[DBackalt], ZP);
		if(lit)
			draw(p->c, Rect(r.min.x+1, r.min.y+(Dy(r)-12)/2, r.min.x+4, r.min.y+(Dy(r)+12)/2), role[DFocus], nil, ZP);
	}
	c = p->gone[i]? p->off : role[DText];
	ih = 2*font->height;
	x = r.min.x+10;
	if((m = dispmask(ih, i, p->side)) != nil){
		draw(p->c, rectaddpt(m->r, Pt(x, r.min.y+(Dy(r)-ih)/2)), c, m, ZP);
		x += Dx(m->r);
	}
	x += 14;
	y = r.min.y+(Dy(r)-2*font->height)/2;
	string(p->c, Pt(x, y), c, ZP, font, modename[i]);
	string(p->c, Pt(x, y+font->height), role[DTextdim], ZP, font, i == Mextend? p->swhy[p->side] : p->why[i]);
	if(i != Mextend || p->gone[i])
		return;
	for(k=0; k<Nside; k++){
		if(k == p->side){
			roundfill(p->c, p->chip[k], 4, role[DFocus], ZP);
			roundfill(p->c, insetrect(p->chip[k], 1), 3, role[DBackalt], ZP);
		}
		c = p->sgone[k]? p->off : k == p->side? role[DText] : role[DTextdim];
		string(p->c, Pt(p->chip[k].min.x+6, p->chip[k].min.y+2), c, ZP, font, sidename[k]);
	}
}

static void
paneldraw(Dpanel *p, int lit)
{
	Rectangle r;
	int i, y;

	r = p->r;
	draw(p->c, r, role[DBackalt], nil, ZP);
	contour(p->c, r, 8, role[DBackalt]);
	y = r.min.y+10;
	string(p->c, Pt(r.min.x+16, y), role[DText], ZP, font, "Displays");
	string(p->c, Pt(r.max.x-16-stringwidth(font, p->hdr), y), role[DTextdim], ZP, font, p->hdr);
	y += font->height+8;
	draw(p->c, Rect(r.min.x+10, y, r.max.x-10, y+1), role[DBorder], nil, ZP);
	for(i=0; i<Nmode; i++)
		panelrow(p, i, i == lit);
	y = p->row[Nmode-1].max.y+6;
	draw(p->c, Rect(r.min.x+10, y, r.max.x-10, y+1), role[DBorder], nil, ZP);
	string(p->c, Pt(r.min.x+16, y+8), role[p->alert? DAlert : DTextdim], ZP, font, p->foot);
	flushimage(display, 1);
}

static int
rowat(Dpanel *p, Point pt)
{
	int i;

	for(i=0; i<Nmode; i++)
		if(ptinrect(pt, p->row[i]))
			return i;
	return -1;
}

/* Extend's side at pt, else -1 */
static int
chipat(Dpanel *p, Point pt)
{
	int k;

	if(p->gone[Mextend])
		return -1;
	for(k=0; k<Nside; k++)
		if(ptinrect(pt, p->chip[k]))
			return k;
	return -1;
}

/* the next side from s that can be chosen, by d */
static int
nextside(Dpanel *p, int s, int d)
{
	int k;

	for(k=0; k<Nside; k++){
		s = (s+d+Nside) % Nside;
		if(!p->sgone[s])
			return s;
	}
	return s;
}

/* the next row from i that can be chosen, by d */
static int
nextrow(Dpanel *p, int i, int d)
{
	int k;

	for(k=0; k<Nmode; k++){
		i = (i+d+Nmode) % Nmode;
		if(!p->gone[i])
			return i;
	}
	return i;
}

/*
 * the panel under the item, with what was last read; with no other
 * display, only to say so:
 * a click on a row, or Return on the row the keys moved to, chooses
 */
void
dispanel(void)
{
	Dpanel p;
	Disp pd, od;
	Channel *kc;
	Alt alts[3];
	char sel[64], buf[64], *s;
	int i, k, w, x, rh, ih, hit, lit, kb, pick, but, chip;
	Rune ch;
	Rectangle r;
	Point sz;

	/* what was last read: aux/vga -D again in the background */
	dispreq(nil);
	memset(&p, 0, sizeof p);
	lock(&displk);
	p.cur = dispmode();
	p.cside = p.side = p.cur == Mextend? dside : Sright;
	if(dpanel < 0 || dother < 0){
		snprint(p.hdr, sizeof p.hdr, "%s", dpanel >= 0? disp[dpanel].name : "");
		for(i=0; i<Nmode; i++){
			p.gone[i] = i != Monly;
			snprint(p.why[i], 64, "no other display connected");
		}
		for(k=0; k<Nside; k++)
			snprint(p.swhy[k], 64, "no other display connected");
		snprint(p.why[Monly], 64, "%s", dpanel >= 0? "the only one" : "aux/vga -D names none");
		snprint(p.foot, sizeof p.foot, "%s", disperr[0]? disperr : "plug a display in to choose");
		p.alert = disperr[0] != 0;
		unlock(&displk);
		goto Show;
	}
	pd = disp[dpanel];
	od = disp[dother];
	snprint(p.hdr, sizeof p.hdr, "%s · %s", pd.name, od.name);
	if(pd.dx > 0)
		snprint(p.why[Mmirror], 64, "both show %d×%d", pd.dx, pd.dy);
	else
		snprint(p.why[Mmirror], 64, "both show the same");
	/* each side greyed if too wide, all if the other's mode is unknown */
	for(k=0; k<Nside; k++){
		sz = extsize(k);
		if(toowide(k, buf, sizeof buf) != nil){
			snprint(p.swhy[k], 64, "%s", buf);
			p.sgone[k] = p.cur != Mextend || k != p.cside;
		}else if(od.dx == 0 && p.cur != Mextend){
			snprint(p.swhy[k], 64, "%s: no mode from its EDID", od.name);
			p.sgone[k] = 1;
		}else if(sz.x > 0)
			snprint(p.swhy[k], 64, "%s %s%s: %d×%d", od.name, k < Sabove? "to the " : "",
				sideword[k], sz.x, sz.y);
		else
			snprint(p.swhy[k], 64, "%s %s%s", od.name, k < Sabove? "to the " : "", sideword[k]);
	}
	if(p.sgone[p.side])
		p.side = nextside(&p, p.side, 1);
	p.gone[Mextend] = p.sgone[p.side];
	snprint(p.why[Monly], 64, "%s alone; %s off", pd.name, od.name);
	if(disperr[0]){
		snprint(p.foot, sizeof p.foot, "%s", disperr);
		p.alert = 1;
	}else
		snprint(p.foot, sizeof p.foot, "aux/vga -l %s", dispsel(p.cur, p.cside, sel, sizeof sel));
	unlock(&displk);

Show:
	ih = 2*font->height;
	rh = ih+12;
	w = stringwidth(font, "Displays")+24+stringwidth(font, p.hdr);
	for(i=0; i<Nmode; i++){
		if(stringwidth(font, p.why[i]) > w-ih*25/17-14)
			w = stringwidth(font, p.why[i])+ih*25/17+14;
	}
	for(k=0; k<Nside; k++)
		if(stringwidth(font, p.swhy[k]) > w-ih*25/17-14)
			w = stringwidth(font, p.swhy[k])+ih*25/17+14;
	/* Extend's name and its sides, on its first line */
	x = stringwidth(font, modename[Mextend])+16;
	for(k=0; k<Nside; k++)
		x += stringwidth(font, sidename[k])+12+4;
	if(x > w-ih*25/17-14)
		w = x+ih*25/17+14;
	if(stringwidth(font, p.foot) > w)
		w = stringwidth(font, p.foot);
	w += 32;
	r = Rect(0, 0, w, 10+font->height+8+1+6+Nmode*(rh+4)+6+1+8+font->height+10);
	x = dispr.max.x;
	if(Dx(dispr) == 0)
		x = curmon->r.max.x-4;	/* no icon: Super-P */
	r = rectaddpt(r, Pt(x-Dx(r), curmon->r.min.y+barheight+4));
	if(r.max.x > curmon->r.max.x-4)
		r = rectaddpt(r, Pt(curmon->r.max.x-4-r.max.x, 0));
	if(r.min.x < curmon->r.min.x)
		r = rectaddpt(r, Pt(curmon->r.min.x-r.min.x, 0));
	p.r = r;
	for(i=0; i<Nmode; i++)
		p.row[i] = Rect(r.min.x+8, r.min.y+10+font->height+8+1+6+i*(rh+4),
			r.max.x-8, r.min.y+10+font->height+8+1+6+i*(rh+4)+rh);
	/* right to left from the row's end, on the line of its name */
	x = p.row[Mextend].max.x-8;
	for(k=Nside-1; k>=0; k--){
		i = stringwidth(font, sidename[k])+12;
		p.chip[k] = Rect(x-i, p.row[Mextend].min.y+(Dy(p.row[Mextend])-2*font->height)/2-2, x, 0);
		p.chip[k].max.y = p.chip[k].min.y+font->height+4;
		x -= i+4;
	}
	p.c = allocwindow(wscreen, r, Refbackup, DNofill);
	if(p.c == nil)
		return;
	p.off = dispoff();
	compmark(p.c, Kshadow);

	kb = p.cur;
	lit = -1;
	pick = -1;
	paneldraw(&p, lit);
	kc = chancreate(sizeof(char*), 16);
	kbdgrab = kc;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = kc;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	for(;;){
		if(alt(alts) == 1){
			ch = 0;
			if(*s == 'c')
				chartorune(&ch, s+1);
			free(s);
			if(ch == Kesc)
				break;
			if(ch == '\n' || ch == '\r'){
				pick = kb;
				break;
			}
			if(ch == 'p' || ch == 'P' || ch == Kdown)
				kb = nextrow(&p, kb, 1);
			else if(ch == Kup)
				kb = nextrow(&p, kb, -1);
			else if((ch == Kleft || ch == Kright) && kb == Mextend && !p.gone[Mextend])
				p.side = nextside(&p, p.side, ch == Kright? 1 : -1);
			else
				continue;
			lit = kb;
			paneldraw(&p, lit);
			continue;
		}
		hit = rowat(&p, mouse->xy);
		if(hit != lit && (hit >= 0 || !ptinrect(mouse->xy, p.r))){
			lit = hit;
			if(hit >= 0)
				kb = hit;
			paneldraw(&p, lit);
		}
		if(mouse->buttons & 1){
			if(!ptinrect(mouse->xy, p.r))
				break;
			but = hit;
			chip = chipat(&p, mouse->xy);
			while(mouse->buttons)
				readmouse(mousectl);
			if(chip >= 0 && chipat(&p, mouse->xy) == chip){
				if(p.sgone[chip])
					continue;
				p.side = chip;
				pick = Mextend;
				break;
			}
			if(but >= 0 && rowat(&p, mouse->xy) == but){
				pick = but;
				break;
			}
		}
	}
	kbdgrab = nil;
	while(nbrecv(kc, &s) > 0)
		free(s);
	chanfree(kc);
	while(mouse->buttons)
		readmouse(mousectl);
	freeimage(p.off);
	freeimage(p.c);
	flushimage(display, 1);
	if(pick < 0 || p.gone[pick])
		return;
	if(pick != p.cur || pick == Mextend && p.side != p.cside)
		dispset(pick, p.side);
}

/* mode m, Extend at side s, chosen: aux/vga -l in its proc; 0 if it can't be */
int
dispset(int m, int s)
{
	char sel[64], buf[64];

	lock(&displk);
	if(m < 0 || m >= Nmode || s < 0 || s >= Nside || dpanel < 0 || dother < 0
	|| m == Mextend && toowide(s, buf, sizeof buf) != nil){
		unlock(&displk);
		return 0;
	}
	dispsel(m, s, sel, sizeof sel);
	unlock(&displk);
	dispreq(sel);
	return 1;
}

/* the item's file: the mode and the two connectors, extended the side; or none */
char*
dispread(void)
{
	char *s;
	int m;

	lock(&displk);
	m = dispmode();
	if(dpanel < 0 || dother < 0)
		s = smprint("none\n");
	else
		s = smprint("%s %s %s%s%s%s%s\n", modeword[m], disp[dpanel].name, disp[dother].name,
			m == Mextend? " " : "", m == Mextend? sideword[dside] : "",
			disperr[0]? "\nerror " : "", disperr);
	unlock(&displk);
	return s;
}

/* mirror, extend [side], only or panel */
char*
dispwrite(char *s, char *side)
{
	int m, k;

	if(strcmp(s, "panel") == 0){
		nbsendul(cmdc, Cdisplays);
		return nil;
	}
	for(m=0; m<Nmode; m++)
		if(strcmp(s, modeword[m]) == 0)
			break;
	k = Sright;
	if(side != nil){
		for(k=0; k<Nside; k++)
			if(strcmp(side, sideword[k]) == 0)
				break;
		if(m != Mextend || k == Nside)
			return "bad displays control";
	}
	if(m == Nmode)
		return "bad displays control";
	if(!dispset(m, k))
		return "can't do that here";
	return nil;
}
