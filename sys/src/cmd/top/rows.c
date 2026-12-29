/*
 * the window of top(1) and nettop(1): see rows.h
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <cursor.h>
#include <event.h>
#include <keyboard.h>
#include "rows.h"

typedef struct Item	Item;
typedef struct Pos	Pos;

enum
{
	Nfilter	= 64,
	Holdms	= 5000,		/* rows stay put this long after the mouse moved */
	Dblms	= 500,		/* between the clicks of a double click */
	Scrollwid	= 12,
};

/* a string on the screen, for selecting */
struct Item
{
	Rectangle	r;
	char	*s;
};

/* a place in the text: byte n of items[i] */
struct Pos
{
	int	i;
	int	n;
};

Menu menu;

char *edits[] = {
	"snarf",
	nil
};
Menu editmenu = { edits };

Cursor sight = {
	{-7, -7},
	{0x1F, 0xF8, 0x3F, 0xFC, 0x7F, 0xFE, 0xFB, 0xDF,
	 0xF3, 0xCF, 0xE3, 0xC7, 0xFF, 0xFF, 0xFF, 0xFF,
	 0xFF, 0xFF, 0xFF, 0xFF, 0xE3, 0xC7, 0xF3, 0xCF,
	 0x7B, 0xDF, 0x7F, 0xFE, 0x3F, 0xFC, 0x1F, 0xF8, },
	{0x00, 0x00, 0x0F, 0xF0, 0x31, 0x8C, 0x21, 0x84,
	 0x41, 0x82, 0x41, 0x82, 0x41, 0x82, 0x7F, 0xFE,
	 0x7F, 0xFE, 0x41, 0x82, 0x41, 0x82, 0x41, 0x82,
	 0x21, 0x84, 0x31, 0x8C, 0x0F, 0xF0, 0x00, 0x00, }
};

char	**reports;		/* the next sample, as it comes in */
int	nreport;
Line	*lines;
int	nline;
Item	*items;
int	nitem;

int	sleeptime = 1000;
vlong	sampled;		/* when, in ns */
int	nsample;
int	nmissed;		/* while text was selected */
vlong	moved;			/* the mouse, over the list */
Mouse	mouse;
int	order;
int	verb = -1;
int	off;			/* first line shown */
int	selected;		/* text, from sel0 to sel1; all is still meanwhile */
Pos	sel0;
Pos	sel1;
char	filter[Nfilter];
char	message[ERRMAX+32];

Image	*back;
Rectangle	headr;
Rectangle	scrollr;
Rectangle	listr;
int	lineht;
int	stripw;
int	stripx;

void*
emalloc(ulong n)
{
	void *v;

	v = mallocz(n, 1);
	if(v == nil)
		sysfatal("malloc: %r");
	setmalloctag(v, getcallerpc(&n));
	return v;
}

void*
erealloc(void *v, ulong n)
{
	v = realloc(v, n);
	if(v == nil)
		sysfatal("realloc: %r");
	return v;
}

char*
estrdup(char *s)
{
	s = strdup(s);
	if(s == nil)
		sysfatal("strdup: %r");
	return s;
}

/*
 * Start the reader, and return the file its reports come from.
 * It is a process of its own, so that the window stays quick
 * when what it reads is slow.  After the reports of a sample
 * comes its time, or else what went wrong.
 */
int
startreader(void)
{
	int p[2];

	if(pipe(p) < 0)
		sysfatal("pipe: %r");
	switch(rfork(RFPROC|RFFDG|RFNOWAIT)){
	case -1:
		sysfatal("rfork: %r");
	case 0:
		close(p[0]);
		close(2);
		open("/dev/null", OWRITE);	/* for the kernel's warning of many files */
		reader(p[1]);
	}
	close(p[1]);
	return p[0];
}

/* one sample, and one for each missed */
void
remember(Hist *h, long v)
{
	int i;

	for(i = 0; i <= nmissed; i++){
		h->sum += v - h->v[0];
		memmove(h->v, h->v+1, sizeof h->v - sizeof h->v[0]);
		h->v[Nhist-1] = v;
	}
}

/* rows don't move while one is being picked */
int
held(void)
{
	return verb >= 0 || nsec() - moved < Holdms*1000000LL;
}

void
addline(void *row, void *sub, int *open)
{
	lines = erealloc(lines, (nline+1)*sizeof lines[0]);
	lines[nline].row = row;
	lines[nline].sub = sub;
	lines[nline].open = open;
	nline++;
}

/*
 * drawing
 */

Image*
colour(int role)
{
	return display->theme[role];
}

void
layout(void)
{
	Rectangle r;
	int em;

	r = screen->r;
	em = stringwidth(font, "0");
	lineht = font->height + Pad;

	headr = r;
	headr.max.y = r.min.y + lineht + Pad;
	scrollr = r;
	scrollr.min.y = headr.max.y;
	scrollr.max.x = r.min.x + Scrollwid;
	listr = scrollr;
	listr.min.x = scrollr.max.x;
	listr.max.x = r.max.x;

	stripw = em/4;
	if(stripw < 1)
		stripw = 1;
	if(Dx(r) < 60*em)
		stripw = 0;		/* no room */
	setcolumns();

	freeimage(back);
	back = allocimage(display, r, screen->chan, 0, DNofill);
	if(back == nil)
		sysfatal("allocimage: %r");
}

int
before(Pos a, Pos b)
{
	if(a.i != b.i)
		return a.i < b.i;
	return a.n < b.n;
}

/* the part of item i that is selected, as bytes *n0 to *n1 */
int
selpart(int i, int *n0, int *n1)
{
	Pos a, b;

	if(!selected)
		return 0;
	a = sel0;
	b = sel1;
	if(before(b, a)){
		a = sel1;
		b = sel0;
	}
	if(i < a.i || i > b.i)
		return 0;
	*n0 = 0;
	*n1 = strlen(items[i].s);
	if(i == a.i)
		*n0 = a.n;
	if(i == b.i)
		*n1 = b.n;
	return *n0 < *n1;
}

/* s from x, cut at maxx */
void
text(int x, int y, int maxx, Image *col, char *s)
{
	Item *it;
	Rectangle r;
	int n0, n1;

	r = Rect(x, y, x+stringwidth(font, s), y+font->height);
	if(r.max.x > maxx)
		r.max.x = maxx;
	replclipr(back, 0, r);
	if(y >= listr.min.y){
		items = erealloc(items, (nitem+1)*sizeof items[0]);
		it = &items[nitem++];
		it->r = r;
		it->s = estrdup(s);
		if(selpart(nitem-1, &n0, &n1)){
			r.min.x = x + stringnwidth(font, s, utfnlen(s, n0));
			r.max.x = x + stringnwidth(font, s, utfnlen(s, n1));
			draw(back, r, colour(DSelect), nil, ZP);
		}
	}
	string(back, Pt(x, y), col, ZP, font, s);
	replclipr(back, 0, back->r);
}

void
rtext(int x, int y, Image *col, char *s)
{
	text(x-stringwidth(font, s), y, x, col, s);
}

void
drawnum(int x, int y, Image *col, int n)
{
	char buf[32];

	snprint(buf, sizeof buf, "%d", n);
	rtext(x, y, col, buf);
}

void
drawstrip(Hist *h, Image *line, int y)
{
	Rectangle bar, edge;
	Image *fill;
	int i, ht, top, last;

	fill = colour(DOutlinelo);
	ht = font->height - 2;
	y += font->height;
	last = y - 1;
	for(i = 0; i < Nhist; i++){
		top = y - 1 - stripheight(h->v[i], ht);
		bar = Rect(stripx+i*stripw, top, stripx+(i+1)*stripw, y);
		draw(back, bar, fill, nil, ZP);
		edge = bar;
		edge.max.y = top+1;
		draw(back, edge, line, nil, ZP);

		/* up or down from the sample before */
		edge.max.x = edge.min.x+1;
		if(last < top)
			edge.min.y = last;
		else
			edge.max.y = last+1;
		draw(back, edge, line, nil, ZP);
		last = top;
	}
}

void
drawlabel(int by, int x, int y, char *s)
{
	Image *col;

	col = colour(DTextdim);
	if(order == by)
		col = colour(DText);
	rtext(x, y, col, s);
}

/* the heading of the names; or, returning 0, what there is to say in its place */
int
drawname(int by, int x, int y, char *name)
{
	Image *col;
	char buf[Nfilter+sizeof message];
	int plain;

	plain = 0;
	col = colour(DTextdim);
	if(message[0] != 0){
		col = colour(DAlert);
		snprint(buf, sizeof buf, "%s", message);
	}else if(nsample == 0)
		snprint(buf, sizeof buf, "reading");
	else if(verb >= 0)
		snprint(buf, sizeof buf, "%s which?", verbs[verb]);
	else if(selected)
		snprint(buf, sizeof buf, "still while text is selected");
	else if(filter[0] != 0)
		snprint(buf, sizeof buf, "%s: %s", name, filter);
	else{
		if(order == by)
			col = colour(DText);
		snprint(buf, sizeof buf, "%s", name);
		plain = 1;
	}
	text(x, y, headr.max.x, col, buf);
	return plain;
}

void
drawstriplabel(int y, int maxx)
{
	char buf[32];

	snprint(buf, sizeof buf, "last %d s", Nhist*sleeptime/1000);
	if(sleeptime == 1000)
		strcpy(buf, "last minute");
	text(stripx, y, maxx, colour(DTextdim), buf);
}

int
visible(void)
{
	int n;

	n = Dy(listr)/lineht;
	if(n < 1)
		n = 1;
	return n;
}

void
drawbar(void)
{
	Rectangle t;

	t = scrollr;
	if(nline > visible()){
		t.min.y = scrollr.min.y + (vlong)Dy(scrollr)*off/nline;
		t.max.y = scrollr.min.y + (vlong)Dy(scrollr)*(off+visible())/nline;
	}
	drawscroll(back, scrollr, t, colour(DBack), Lit);
}

/* the line at p, or -1 */
int
lineat(Point p)
{
	int i;

	if(!ptinrect(p, listr))
		return -1;
	i = off + (p.y-listr.min.y)/lineht;
	if(i >= nline)
		return -1;
	return i;
}

void
redraw(void)
{
	Rectangle r;
	Line *l;
	int i, n, aim;

	nline = 0;
	mklines();
	n = visible();
	if(off > nline-n)
		off = nline-n;
	if(off < 0)
		off = 0;

	while(nitem > 0)
		free(items[--nitem].s);
	draw(back, back->r, colour(DBack), nil, ZP);
	aim = -1;
	if(verb >= 0)
		aim = lineat(mouse.xy);
	r = listr;
	for(i = off; i < nline && r.min.y < listr.max.y; i++){
		l = &lines[i];
		r.max.y = r.min.y + lineht;
		if(i == aim)
			draw(back, r, colour(DSelect), nil, ZP);
		else if(*l->open)
			draw(back, r, colour(DBackalt), nil, ZP);
		drawline(l, r.min.y+Pad/2);
		r.min.y = r.max.y;
	}
	drawbar();
	drawhead(headr.min.y+Pad);
	draw(back, Rect(headr.min.x, headr.max.y-1, headr.max.x, headr.max.y),
		colour(DBorder), nil, ZP);
	draw(screen, screen->r, back, nil, back->r.min);
	flushimage(display, 1);
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0)
		sysfatal("can't reattach to window: %r");
	selected = 0;
	layout();
	redraw();
}

/*
 * selecting text
 */

/* the byte of it nearest x */
int
byteat(Item *it, int x)
{
	Rune c;
	char *s;
	int w, n;

	x -= it->r.min.x;
	for(s = it->s; *s != 0; s += n){
		n = chartorune(&c, s);
		w = runestringnwidth(font, &c, 1);
		if(x < w/2)
			break;
		x -= w;
	}
	return s - it->s;
}

/* the place in the text nearest p */
Pos
posat(Point p)
{
	Item *it;
	Pos pos;
	int i;

	pos.i = 0;
	pos.n = 0;
	for(i = 0; i < nitem; i++){
		it = &items[i];
		if(p.y < it->r.min.y)
			break;
		pos.i = i;
		pos.n = byteat(it, p.x);
		if(p.y < it->r.max.y && p.x < it->r.max.x)
			break;
	}
	return pos;
}

/* the word or number at p */
void
selectword(Point p)
{
	char *s;

	if(nitem == 0)
		return;
	sel0 = sel1 = posat(p);
	s = items[sel0.i].s;
	while(sel0.n > 0 && s[sel0.n-1] != ' ')
		sel0.n--;
	while(s[sel1.n] != 0 && s[sel1.n] != ' ')
		sel1.n++;
	selected = sel0.n < sel1.n;
}

/* what is selected: a tab between items, a newline between lines */
void
snarf(void)
{
	int fd, i, n0, n1, last;

	if(!selected)
		return;
	fd = open("/dev/snarf", OWRITE|OTRUNC);
	if(fd < 0){
		snprint(message, sizeof message, "snarf: %r");
		return;
	}
	last = -1;
	for(i = 0; i < nitem; i++){
		if(!selpart(i, &n0, &n1))
			continue;
		if(last >= 0){
			if(items[last].r.min.y == items[i].r.min.y)
				write(fd, "\t", 1);
			else
				write(fd, "\n", 1);
		}
		write(fd, items[i].s+n0, n1-n0);
		last = i;
	}
	close(fd);
	selected = 0;
}

int
near(Point p, Point q)
{
	return abs(p.x-q.x) <= 3 && abs(p.y-q.y) <= 3;
}

/*
 * button 1 is down in the list: a sweep selects, a click on a row
 * opens or closes it, a double click selects a word
 */
void
press(void)
{
	static Point lastp;
	static ulong lastms;
	Point p;
	int *open;
	int i, had;

	had = selected;
	selected = 0;
	p = mouse.xy;
	redraw();
	sel0 = sel1 = posat(p);
	do{
		mouse = emouse();
		sel1 = posat(mouse.xy);
		if(!selected && near(mouse.xy, p))
			continue;
		selected = nitem > 0;
		redraw();
	}while(mouse.buttons == 1);
	if(selected){
		selected = before(sel0, sel1) || before(sel1, sel0);
		return;
	}
	i = lineat(p);
	if(i < 0 || mouse.buttons != 0)
		return;

	open = lines[i].open;
	if(mouse.msec-lastms < Dblms && near(p, lastp)){
		if(lines[i].sub == nil)
			*open ^= 1;		/* undo the first click */
		redraw();
		selectword(p);
		lastms = 0;
		return;
	}
	if(lines[i].sub == nil && !had)
		*open ^= 1;
	lastms = mouse.msec;
	lastp = p;
}

/*
 * acting on a line
 */

void
run(char *cmd)
{
	switch(rfork(RFPROC|RFFDG|RFNOTEG|RFNOWAIT)){
	case -1:
		snprint(message, sizeof message, "rfork: %r");
		break;
	case 0:
		execl("/bin/rc", "rc", "-c", cmd, nil);
		fprint(2, "%s: /bin/rc: %r\n", argv0);
		_exits("exec");
	}
}

/* button 3 is down on a line: act if it comes up there */
void
aim(void)
{
	int i;

	i = lineat(mouse.xy);
	do
		mouse = emouse();
	while(mouse.buttons == 4);
	if(i >= 0 && mouse.buttons == 0 && lineat(mouse.xy) == i)
		act(&lines[i]);
	verb = -1;
	esetcursor(nil);
}

void
pickverb(void)
{
	int i;

	i = emenuhit(3, &mouse, &menu);
	if(i < 0)
		return;
	if(verbs[i+1] == nil)
		exits(nil);
	verb = i;
	esetcursor(&sight);
}

/*
 * mouse and keys
 */

void
scrollbar(void)
{
	int n;

	n = (mouse.xy.y-scrollr.min.y)/lineht;
	if(n < 1)
		n = 1;
	if(mouse.buttons == 1)
		off -= n;
	else if(mouse.buttons == 4)
		off += n;
	else
		off = (vlong)nline*(mouse.xy.y-scrollr.min.y)/Dy(scrollr);
}

void
sortby(int by)
{
	order = by;
	arrange();
}

void
click(void)
{
	message[0] = 0;
	if(mouse.buttons == 2 && selected){
		if(emenuhit(2, &mouse, &editmenu) == 0)
			snarf();
		return;
	}
	if(mouse.buttons == 1 && verb < 0 && ptinrect(mouse.xy, listr)){
		press();
		return;
	}
	selected = 0;
	if(verb >= 0){
		if(mouse.buttons == 4)
			aim();
		else{
			verb = -1;
			esetcursor(nil);
		}
		return;
	}
	if(ptinrect(mouse.xy, scrollr)){
		scrollbar();
		return;
	}
	if(mouse.buttons == 4){
		pickverb();
		return;
	}
	if(mouse.buttons != 1 || !ptinrect(mouse.xy, headr))
		return;

	sortby(orderat(mouse.xy.x));
}

void
domouse(Mouse m)
{
	int was, last;

	was = mouse.buttons;
	last = lineat(mouse.xy);
	mouse = m;
	if(ptinrect(m.xy, listr))
		moved = nsec();
	if(m.buttons & 8){
		selected = 0;
		off -= 3;
	}else if(m.buttons & 16){
		selected = 0;
		off += 3;
	}else if(m.buttons != 0 && was == 0)
		click();
	else if(m.buttons == 2 && ptinrect(m.xy, scrollr))
		scrollbar();
	else if(verb < 0 || lineat(m.xy) == last)
		return;
	redraw();
}

void
type(int k)
{
	int n;

	message[0] = 0;
	selected = 0;
	n = strlen(filter);
	switch(k){
	case Kdel:
		exits(nil);
	case Kesc:
		if(verb >= 0){
			verb = -1;
			esetcursor(nil);
		}else
			filter[0] = 0;
		break;
	case Knack:
		filter[0] = 0;
		break;
	case Kbs:
		while(n > 0 && (filter[n-1]&0xC0) == 0x80)
			n--;
		if(n > 0)
			n--;
		filter[n] = 0;
		break;
	case Kup:
		off--;
		break;
	case Kdown:
		off++;
		break;
	case Kpgup:
		off -= visible();
		break;
	case Kpgdown:
		off += visible();
		break;
	case Khome:
		off = 0;
		break;
	case Kend:
		off = nline;
		break;
	default:
		if(k >= ' ' && (k&~0xFFF) != KF && n < Nfilter - UTFmax)
			snprint(filter+n, Nfilter-n, "%C", k);
		break;
	}
	redraw();
}

/* a report, or the end of a sample */
void
input(char *s)
{
	vlong now;
	long ms;

	if(s[0] == '!')
		sysfatal("%s", s+1);
	if(s[0] != '@'){
		reports = erealloc(reports, (nreport+1)*sizeof reports[0]);
		reports[nreport++] = estrdup(s);
		return;
	}

	if(selected)
		nmissed++;
	else{
		now = atoll(s+1);
		ms = (now - sampled) / 1000000;
		if(ms <= 0)
			ms = 1;
		sampled = now;
		sample(reports, nreport, ms);
		nmissed = 0;
		nsample++;
		if(!held())
			arrange();
		redraw();
	}
	while(nreport > 0)
		free(reports[--nreport]);
}

/*
 * On the way out libdraw stops its processes through /proc.
 * That has to be this machine's, not an imported one, where
 * the same numbers are other processes.
 */
void
ownproc(void)
{
	bind("#p", "/proc", MREPL);
}

/* show the window, called name, until it is left */
void
rowsmain(char *name)
{
	Event e;
	ulong rows;
	int fd;

	rfork(RFNAMEG);
	fd = startreader();
	if(initdraw(nil, nil, name) < 0)
		sysfatal("initdraw: %r");
	einit(Emouse|Ekeyboard);
	atexit(ownproc);		/* runs before libdraw's */
	rows = estart(0, fd, Reportlen);

	menu.item = verbs;
	layout();
	redraw();
	for(;;){
		switch(eread(Emouse|Ekeyboard|rows, &e)){
		case Emouse:
			domouse(e.mouse);
			break;
		case Ekeyboard:
			type(e.kbdc);
			break;
		default:
			if(e.n <= 0)
				sysfatal("the reader is gone");
			e.data[e.n] = 0;
			input((char*)e.data);
			break;
		}
	}
}
