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
 * The bar's items left of the clock, right to left: the battery and
 * a wifi mark (each only if there is one), the keyboard layout,
 * and little load graphs, which button 3 adds and drops with the
 * menu of stats(1).  A proc samples them every second.  The clock's
 * month calendar is here too.
 */

enum
{
	Nhist	= 128,		/* samples kept, a pixel each; the newest shown */
	Sample	= 1000,		/* ms */
	Opwid	= 5,		/* strlen("add  ") */
};

/* stats(1)'s button 3 menu, word for word */
static char *graphstr[] = {
	"add  battery ",
	"add  context ",
	"add  ether   ",
	"add  ethererr",
	"add  etherin ",
	"add  etherout",
	"add  etherovf",
	"add  fault   ",
	"add  gpu     ",
	"add  idle    ",
	"add  inintr  ",
	"add  intr    ",
	"add  load    ",
	"add  mem     ",
	"add  swap    ",
	"add  reclaim ",
	"add  kern    ",
	"add  draw    ",
	"add  syscall ",
	"add  tlbmiss ",
	"add  tlbpurge",
	"add  temp    ",
	nil,
};

enum
{
	Gbattery,
	Gcontext,
	Gether,
	Gethererr,
	Getherin,
	Getherout,
	Getherovf,
	Gfault,
	Ggpu,
	Gidle,
	Ginintr,
	Gintr,
	Gload,
	Gmem,
	Gswap,
	Greclaim,
	Gkern,
	Gdraw,
	Gsyscall,
	Gtlbmiss,
	Gtlbpurge,
	Gtemp,
	Ngraph,
};

typedef struct Graph Graph;
struct Graph
{
	int	on;
	uvlong	v[Nhist];	/* newest last */
	uvlong	max;		/* 0: the biggest of v */
	Rectangle	r;	/* on the bar */
};

static char	*graphmenustr[Ngraph+1];
static Menu	graphmenu = { graphmenustr };
static Graph	graph[Ngraph];

/* the sampled state, written by itemproc */
static int	battery = -1;	/* percent, -1 for none */
static char	essid[32];	/* the wifi network, "" for none */

/* keyboard layouts: /sys/lib/kbmap files; the first is the one at start */
static char	*layouts[8];
static int	nlayout;
static int	layout;
static Rectangle	layoutr;

static Rectangle	clockr;

static char*
readfile(char *f, char *buf, int n)
{
	int fd, m;

	fd = open(f, OREAD);
	if(fd < 0)
		return nil;
	m = readn(fd, buf, n-1);
	close(fd);
	if(m < 0)
		return nil;
	buf[m] = 0;
	return buf;
}

static void
push(int g, uvlong v, uvlong max)
{
	Graph *p;

	p = &graph[g];
	memmove(p->v, p->v+1, (Nhist-1)*sizeof p->v[0]);
	p->v[Nhist-1] = v;
	p->max = max;
}

/* /dev/swap: "used/max name" lines */
static void
swapline(char *s, char *name, int g)
{
	char *p;
	uvlong v;

	p = strstr(s, name);
	if(p == nil)
		return;
	while(p > s && p[-1] != '\n')
		p--;
	v = strtoull(p, &p, 10);
	if(*p == '/')
		push(g, v, strtoull(p+1, nil, 10));
}

static void
sample(int ncpu)
{
	static uvlong prev[10], prevg[2];
	static int first = 1;
	uvlong g[2];
	uvlong st[10], a[10];
	static char buf[8192];
	char *p, *e, *f[12];
	int i, n, nf;
	static int dg[] = { Gcontext, Gintr, Gsyscall, Gfault, Gtlbmiss, Gtlbpurge };

	memset(st, 0, sizeof st);
	if(readfile("/dev/sysstat", buf, sizeof buf) != nil){
		p = buf;
		for(n=0; n<ncpu; n++){
			e = strchr(p, '\n');
			if(e == nil)
				break;
			*e = 0;
			nf = tokenize(p, f, nelem(f));
			for(i=0; i<10 && i<nf; i++){
				a[i] = strtoull(f[i], nil, 10);
				st[i] += a[i];
			}
			p = e+1;
		}
		if(!first)
			for(i=0; i<nelem(dg); i++)
				push(dg[i], st[1+i]-prev[1+i], 0);
		push(Gload, st[7], 1000*ncpu);
		push(Gidle, st[8], 100*ncpu);
		push(Ginintr, st[9], 100*ncpu);
		memmove(prev, st, sizeof prev);
		first = 0;
	}
	if(readfile("/dev/swap", buf, sizeof buf) != nil){
		swapline(buf, " user", Gmem);
		swapline(buf, " swap", Gswap);
		swapline(buf, " reclaim", Greclaim);
		swapline(buf, " kernel malloc", Gkern);
		swapline(buf, " kernel draw", Gdraw);
	}
	/* vgactl's gpubusy line: ns each GPU engine drew; the busier one, as stats(8) */
	if(readfile("/dev/vgactl", buf, sizeof buf) != nil && (p = strstr(buf, "gpubusy ")) != nil){
		g[0] = strtoull(p+8, &p, 10);
		g[1] = strtoull(p, nil, 10);
		if(prevg[0] != 0 || prevg[1] != 0){
			/* a count that went back gives 0, not a wrapped huge value */
			a[0] = g[0] > prevg[0]? g[0]-prevg[0] : 0;
			a[1] = g[1] > prevg[1]? g[1]-prevg[1] : 0;
			if(a[1] > a[0])
				a[0] = a[1];
			if(a[0] > Sample*1000000ULL)
				a[0] = Sample*1000000ULL;
			push(Ggpu, a[0], Sample*1000000ULL);
		}
		prevg[0] = g[0];
		prevg[1] = g[1];
	}
	battery = -1;
	if(readfile("/mnt/acpi/battery", buf, sizeof buf) != nil
	|| readfile("/dev/battery", buf, sizeof buf) != nil){
		n = strtol(buf, &p, 10);
		if(p != buf && n >= 0 && n <= 100)
			battery = n;
		push(Gbattery, battery<0? 0 : battery, 100);
	}
}

/* the network of the first wifi interface, from its ifstats */
static void
wifi(void)
{
	static char buf[4096];
	char name[64], *p, *e;
	int i;

	essid[0] = 0;
	for(i=0; i<4; i++){
		snprint(name, sizeof name, "/net/ether%d/ifstats", i);
		if(readfile(name, buf, sizeof buf) == nil)
			continue;
		p = strstr(buf, "essid:");
		if(p == nil)
			continue;
		p += 6;
		while(*p == ' ' || *p == '\t')
			p++;
		e = strchr(p, '\n');
		if(e != nil)
			*e = 0;
		snprint(essid, sizeof essid, "%s", p);
		return;
	}
}

static void
itemproc(void*)
{
	static char buf[8192];
	int ncpu;
	char *p;

	threadsetname("itemproc");
	ncpu = 0;
	if(readfile("/dev/sysstat", buf, sizeof buf) != nil)
		for(p=buf; (p = strchr(p, '\n')) != nil; p++)
			ncpu++;
	if(ncpu == 0)
		ncpu = 1;
	for(;;){
		sample(ncpu);
		wifi();
		barchanged();
		sleep(Sample);
	}
}

void
iteminit(void)
{
	int i;

	for(i=0; i<Ngraph; i++)
		graphmenustr[i] = estrdup(graphstr[i]);
	layouts[nlayout++] = estrdup("us");
	layouts[nlayout++] = estrdup("ru");
	graph[Gload].on = 1;
	graph[Gmem].on = 1;
	proccreate(itemproc, nil, STACK);
}

static void
drawgraph(Image *b, Graph *g, Rectangle r)
{
	static Image *faint;
	static int faintof = -1;
	char name[16], *e;
	uvlong max, v;
	int i, h, n;

	draw(b, r, role[DTextdim], role[DHint], ZP);
	/* its name under the samples, faint, as a watermark */
	if(faintof != theme){
		freeimage(faint);
		faint = allocimage(display, Rect(0, 0, 1, 1), RGBA32, 1, setalpha(rolecol(DTextdim), 0x60));
		faintof = theme;
	}
	snprint(name, sizeof name, "%s", graphstr[g-graph]+Opwid);
	for(e = name+strlen(name); e > name && e[-1] == ' '; e--)
		e[-1] = 0;
	if(faint != nil)
		string(b, Pt((r.min.x+r.max.x-stringwidth(font, name))/2, (r.min.y+r.max.y-font->height)/2),
			faint, ZP, font, name);
	max = g->max;
	if(max == 0)
		for(i=0; i<Nhist; i++)
			if(g->v[i] > max)
				max = g->v[i];
	if(max == 0)
		max = 1;
	n = Dx(r);
	if(n > Nhist)
		n = Nhist;
	for(i=0; i<n; i++){
		v = g->v[Nhist-n+i];
		h = v * Dy(r) / max;
		if(h == 0 && v > 0)
			h = 1;
		if(h > Dy(r))
			h = Dy(r);
		if(h > 0)
			draw(b, Rect(r.max.x-n+i, r.max.y-h, r.max.x-n+i+1, r.max.y), role[DTextdim], nil, ZP);
	}
}

static char*
layoutname(void)
{
	static char buf[8];
	char *p;

	if(strcmp(layouts[layout], "us") == 0 || strcmp(layouts[layout], "uk") == 0)
		return "en";
	snprint(buf, sizeof buf, "%.2s", layouts[layout]);
	for(p=buf; *p; p++)
		if(*p >= 'A' && *p <= 'Z')
			*p += 'a'-'A';
	return buf;
}

/*
 * draw the items right to left from x, the clock's left; y is the
 * bar's middle; the left end
 */
int
drawitems(Image *b, int x, int cy, Rectangle clock)
{
	Point p;
	char buf[64], *s;
	int i, n;
	Rectangle r;

	clockr = clock;
	if(battery >= 0){
		snprint(buf, sizeof buf, "%d%%", battery);
		x -= stringwidth(font, buf);
		string(b, Pt(x, bartexty()), role[DTextdim], ZP, font, buf);
		/* the body 1.2 by 0.55 chips, the tip a third of its height */
		n = chipht*55/100;
		r = Rect(x-6-chipht*12/10, cy-n/2, x-6, cy-n/2+n);
		border(b, r, 1, role[DTextdim], ZP);
		draw(b, Rect(r.max.x, cy-n/6, r.max.x+2, cy-n/6+n/3+1), role[DTextdim], nil, ZP);
		draw(b, Rect(r.min.x+2, r.min.y+2, r.min.x+2+(Dx(r)-4)*battery/100, r.max.y-2), role[battery<15? DAlert : DTextdim], nil, ZP);
		x = r.min.x - 14;
	}
	if(essid[0]){
		/* the network's name only in wifi/ctl: three arcs, the outer as high as the chip but 4 */
		n = (chipht-4)/3;
		p = Pt(x-6-2*n, cy+(chipht-4)/2);
		for(i=1; i<=3; i++)
			arc(b, p, n*i, n*i, 0, role[DTextdim], ZP, 45, 90);
		x -= 14+4*n;
	}
	s = layoutname();
	n = stringwidth(font, s) + 2*(chipht/5);
	if(n < chipht*16/10)
		n = chipht*16/10;
	/* a thin inactive window round it in the band, the name clear of it */
	layoutr = barband(x-n, x);
	chip(b, layoutr);
	string(b, Pt((layoutr.min.x+layoutr.max.x-stringwidth(font, s))/2, bartexty()), role[DTextdim], ZP, font, s);
	x = layoutr.min.x - 14;
	for(i=Ngraph-1; i>=0; i--){
		if(!graph[i].on)
			continue;
		/* each graph in a thin frame of its own, as the layout's */
		x -= chipht*23/10;
		graph[i].r = barband(x, x+chipht*23/10);
		chip(b, graph[i].r);
		drawgraph(b, &graph[i], insetrect(graph[i].r, 2));
		x -= 4;
	}
	return x - 10;
}

/* the next keyboard layout: its /sys/lib/kbmap file into /dev/kbmap */
static void
nextlayout(void)
{
	char name[64], buf[1024];
	int in, out, n;

	layout = (layout+1) % nlayout;
	snprint(name, sizeof name, "/sys/lib/kbmap/%s", layouts[layout]);
	in = open(name, OREAD);
	if(in < 0){
		fprint(2, "riva: %r\n");
		return;
	}
	out = open("/dev/kbmap", OWRITE);
	if(out >= 0){
		while((n = read(in, buf, sizeof buf)) > 0)
			if(write(out, buf, n) != n){
				fprint(2, "riva: kbmap: %r\n");
				break;
			}
		close(out);
	}
	close(in);
}

static void
graphmenu3(void)
{
	int i, n;

	for(i=0; i<Ngraph; i++)
		memmove(graphmenustr[i], graph[i].on? "drop " : "add  ", Opwid);
	n = rmenuhit(3, mousectl, &graphmenu, wscreen, 0);
	if(n >= 0 && n < Ngraph)
		graph[n].on = !graph[n].on;
}

static char *wdays[] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
static char *mnames[] = { "January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December" };

/* the month calendar, dropped under the clock until a click elsewhere or Esc */
static void
calendar(void)
{
	Image *c;
	Rectangle r;
	Channel *k;
	Tm *tm;
	char buf[64], *s;
	Rune ch;
	int cw, lh, x, y, d, wd, ndays, mday, mon, year, i;
	Alt alts[3];
	static int mlen[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	tm = localtime(time(0));
	mday = tm->mday;
	mon = tm->mon;
	year = tm->year+1900;
	ndays = mlen[mon];
	if(mon == 1 && (year%4 == 0 && (year%100 != 0 || year%400 == 0)))
		ndays = 29;
	wd = (tm->wday - (mday-1)%7 + 7) % 7;	/* of the 1st */
	cw = stringwidth(font, "000");
	lh = font->height+4;
	r = Rect(0, 0, 7*cw+16, 8*lh+16);
	r = rectaddpt(r, Pt(clockr.max.x-Dx(r), deskr.min.y+4));
	if(r.min.x < screen->r.min.x)
		r = rectaddpt(r, Pt(screen->r.min.x-r.min.x, 0));
	c = allocwindow(wscreen, r, Refbackup, DNofill);
	if(c == nil)
		return;
	compmark(c, Kshadow);
	draw(c, r, role[DBackalt], nil, ZP);
	border(c, r, 1, role[DBorder], ZP);
	snprint(buf, sizeof buf, "%s %d", mnames[mon], year);
	string(c, Pt(r.min.x+(Dx(r)-stringwidth(font, buf))/2, r.min.y+8), role[DText], ZP, font, buf);
	y = r.min.y+8+lh;
	for(i=0; i<7; i++)
		string(c, Pt(r.min.x+8+i*cw+(cw-stringwidth(font, wdays[i]))/2, y), role[DTextdim], ZP, font, wdays[i]);
	y += lh;
	for(d=1; d<=ndays; d++){
		i = (wd+d-1)%7;
		x = r.min.x+8+i*cw;
		snprint(buf, sizeof buf, "%d", d);
		if(d == mday){
			draw(c, Rect(x, y-1, x+cw-2, y+font->height+1), role[DSelect], nil, ZP);
			border(c, Rect(x, y-1, x+cw-2, y+font->height+1), 1, role[DFocus], ZP);
		}
		string(c, Pt(x+cw-4-stringwidth(font, buf), y), role[DText], ZP, font, buf);
		if(i == 6)
			y += lh;
	}
	flushimage(display, 1);

	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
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
		if(alt(alts) == 1){
			ch = 0;
			if(*s == 'c')
				chartorune(&ch, s+1);
			free(s);
			if(ch == Kesc)
				break;
			continue;
		}
		if((mouse->buttons & 1) && !ptinrect(mouse->xy, r))
			break;
	}
	kbdgrab = nil;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	freeimage(c);
	flushimage(display, 1);
	while(mouse->buttons)
		readmouse(mousectl);
}

/* a button on the bar at an item: 1 if it was one */
int
itemclick(Mouse *m)
{
	int i;

	if(ptinrect(m->xy, clockr)){
		if(m->buttons & 1)
			calendar();
		else if(m->buttons & 2){
			clockshort = !clockshort;
			barchanged();
		}
		return 1;
	}
	if(ptinrect(m->xy, layoutr)){
		if(m->buttons & 1){
			nextlayout();
			barchanged();
		}
		return 1;
	}
	for(i=0; i<Ngraph; i++)
		if(graph[i].on && ptinrect(m->xy, graph[i].r)){
			if(m->buttons & 4){
				graphmenu3();
				barchanged();
			}
			return 1;
		}
	return 0;
}

/*
 * The items as files, /dev/wsys/bar/name/ctl.  Reading gives an
 * item's state; writing changes it, for those that can change:
 *	layout	layouts us ru ...	the cycle, from its first
 *		next
 *	load	add temp, drop mem	a graph, by stats(1)'s name
 *	theme	dark, light, toggle
 */
char *baritems[] = {
	[Bbattery]	"battery",
	[Bclock]	"clock",
	[Blayout]	"layout",
	[Bload]	"load",
	[Btheme]	"theme",
	[Bwifi]	"wifi",
	nil
};

/* graph g's name, as in stats(1)'s menu */
static char*
graphname(int g)
{
	static char buf[16];
	char *p;

	snprint(buf, sizeof buf, "%s", graphstr[g]+Opwid);
	if((p = strchr(buf, ' ')) != nil)
		*p = 0;
	return buf;
}

char*
itemread(int i)
{
	Fmt f;
	int k;
	char *sep;

	fmtstrinit(&f);
	switch(i){
	case Bbattery:
		if(battery >= 0)
			fmtprint(&f, "%d\n", battery);
		break;
	case Bclock:
		fmtprint(&f, "%s%s\n", ctime(time(0)), clockshort? "short" : "long");
		break;
	case Blayout:
		fmtprint(&f, "layouts");
		for(k=0; k<nlayout; k++)
			fmtprint(&f, " %s", layouts[k]);
		fmtprint(&f, "\ncurrent %s\n", layouts[layout]);
		break;
	case Bload:
		sep = "";
		for(k=0; k<Ngraph; k++)
			if(graph[k].on){
				fmtprint(&f, "%s%s", sep, graphname(k));
				sep = " ";
			}
		fmtprint(&f, "\n");
		break;
	case Btheme:
		fmtprint(&f, "%s\n", themes[theme]);
		break;
	case Bwifi:
		if(essid[0])
			fmtprint(&f, "%s\n", essid);
		break;
	}
	return fmtstrflush(&f);
}

/* change item i as s says: nil, or what went wrong */
char*
itemwrite(int i, char *s)
{
	char *f[nelem(layouts)+2], name[64];
	int nf, k, on;

	nf = tokenize(s, f, nelem(f));
	if(nf == 0)
		return "empty control message";
	switch(i){
	default:
		return "read only";
	case Bclock:
		if(nf != 1 || strcmp(f[0], "long") != 0 && strcmp(f[0], "short") != 0)
			return "bad clock control";
		clockshort = f[0][0] == 's';
		break;
	case Blayout:
		if(strcmp(f[0], "next") == 0 && nf == 1){
			nextlayout();
			break;
		}
		if(strcmp(f[0], "layouts") != 0 || nf < 2 || nf-1 > nelem(layouts))
			return "bad layout control";
		for(k=1; k<nf; k++){
			snprint(name, sizeof name, "/sys/lib/kbmap/%s", f[k]);
			if(access(name, AREAD) < 0)
				return "no such layout";
		}
		for(k=0; k<nlayout; k++)
			free(layouts[k]);
		for(nlayout=0; nlayout<nf-1; nlayout++)
			layouts[nlayout] = estrdup(f[nlayout+1]);
		layout = nlayout-1;
		nextlayout();	/* to the first */
		break;
	case Bload:
		if(nf != 2 || (on = strcmp(f[0], "add") == 0) == 0 && strcmp(f[0], "drop") != 0)
			return "bad load control";
		for(k=0; k<Ngraph; k++)
			if(strcmp(f[1], graphname(k)) == 0)
				break;
		if(k == Ngraph)
			return "no such graph";
		graph[k].on = on;
		break;
	case Btheme:
		for(k=0; themes[k] != nil; k++)
			if(strcmp(f[0], themes[k]) == 0)
				break;
		if(strcmp(f[0], "toggle") == 0)
			k = !theme;
		else if(themes[k] == nil || nf != 1)
			return "bad theme control";
		if(k != theme)
			themeswitch();
		break;
	}
	barchanged();
	return nil;
}
