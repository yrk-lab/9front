#include <u.h>
#include <libc.h>
#include <draw.h>
#include <cursor.h>
#include <event.h>
#include <keyboard.h>
#include <bio.h>
#include "proof.h"

/* the keys, mouse and menus are those of page(1) */

extern	char	*track;

static	double	origmag;
static	Point	origoffset;

enum {
	Corigsize,
	Czoomin,
	Czoomout,
	Cfitwidth,
	Cfitheight,
	Cdummy1,
	Cnext,
	Cprev,
	Cdummy2,
	Cquit,
};

static struct {
	char	*m;
	Rune	k1;
	Rune	k2;
	Rune	k3;
} cmds[] = {
	[Corigsize]	"orig size",	'o', Kesc, 0,
	[Czoomin]	"zoom in",	'+', 0, 0,
	[Czoomout]	"zoom out",	'-', 0, 0,
	[Cfitwidth]	"fit width",	'f', 0, 0,
	[Cfitheight]	"fit height",	'h', 0, 0,
	[Cdummy1]	"",		0, 0, 0,
	[Cnext]		"next",		Kright, ' ', '\n',
	[Cprev]		"prev",		Kleft, Kbs, 0,
	[Cdummy2]	"",		0, 0, 0,
	[Cquit]		"quit",		'q', Kdel, Keof,
};

static char*
cmdmenugen(int i)
{
	if(i < 0 || i >= nelem(cmds))
		return nil;
	return cmds[i].m;
}

static	Menu	cmdmenu = { nil, cmdmenugen };
static	Menu	pagemenu = { nil, pagename };

void
mapscreen(void)
{
	if(initdraw(0, 0, "proof") < 0){
		fprint(2, "proof: initdraw failed: %r\n");
		exits("initdraw");
	}
	origmag = mag;
	origoffset = xyoffset;
	setmag(mag, ZP);
	einit(Ekeyboard|Emouse);
}

/* where the mouse is in its view, or the view's corner */
static Point
inview(Point p)
{
	int i;

	for(i = 0; i < nview; i++)
		if(ptinrect(p, view[i]))
			return subpt(p, view[i].min);
	return ZP;
}

static void
docmd(int i, Mouse *m)
{
	switch(i){
	case Corigsize:
		setmag(origmag, ZP);
		xyoffset = origoffset;
		redraw();
		break;
	case Czoomin:
		setmag(mag*1.1, inview(m->xy));
		redraw();
		break;
	case Czoomout:
		setmag(mag/1.1, inview(m->xy));
		redraw();
		break;
	case Cfitwidth:
		setmag(mag*viewsize().x/papersize().x, ZP);
		xyoffset = ZP;
		redraw();
		break;
	case Cfitheight:
		setmag(mag*viewsize().y/papersize().y, ZP);
		xyoffset = ZP;
		redraw();
		break;
	case Cnext:
		showpage(current+1);
		break;
	case Cprev:
		showpage(current-1);
		break;
	case Cquit:
		exits(0);
	}
}

/* a page number, or one of proof's own commands */
static void
typed(char *s)
{
	int n;

	switch(*s){
	case 'm':
		mag = atof(s+1);
		setmag(mag > 0? mag: DEFMAG, ZP);
		redraw();
		return;
	case 'x':
		movepage(Pt(atoi(s+1)*100, 0));
		return;
	case 'y':
		movepage(Pt(0, atoi(s+1)*100));
		return;
	case '/':	/* divide into n pieces */
		n = atoi(s+1);
		if(n < 1)
			n = 1;
		if(n > MAXVIEW)
			n = MAXVIEW;
		nview = n;
		redraw();
		return;
	case 'd':
		dbg = 1 - dbg;
		return;
	case 'p':
		if(*++s == '\0'){
			redraw();
			return;
		}
	}
	if('0' <= *s && *s <= '9')
		gotopage(atoi(s));
}

/* move down by y, on to the next or previous page at the ends */
static void
scroll(int y)
{
	int h, v;

	h = papersize().y;
	v = viewsize().y;
	if(y < 0 && xyoffset.y >= 0){
		if(current > 0){
			if(xyoffset.y+h > v)
				xyoffset.y = v-h;
			showpage(current-1);
		}
	}else if(y > 0 && xyoffset.y+h <= v){
		if(current < npages-1){
			if(xyoffset.y < 0)
				xyoffset.y = 0;
			showpage(current+1);
		}
	}else
		movepage(Pt(0, -y));
}

/* d, but not past the page's end at 0 or at size n in a view of v */
static int
within(int d, int pos, int n, int v)
{
	int left;

	left = d > 0? -pos: pos+n-v;
	if(left <= 0)
		return 0;
	if(abs(d) <= left)
		return d;
	return d > 0? left: -left;
}

/*
 * The page goes with two fingers, as far as its ends; pulled on past
 * one by a sixth of the window it is turned, once for each gesture.
 */
static void
follow(Gesture *g)
{
	static Point at;
	static int past;
	static int turned;
	Point d, t, n, v;

	if(g->n != 2)
		return;
	if(g->phase == 'b'){
		at = ZP;
		past = 0;
		turned = 0;
	}
	d = subpt(g->d, at);
	at = g->d;
	if(turned)
		return;
	n = papersize();
	v = viewsize();
	t.x = within(d.x, xyoffset.x, n.x, v.x);
	t.y = within(d.y, xyoffset.y, n.y, v.y);
	movepage(t);
	if(t.y != 0)
		past = 0;
	else if(g->phase == 'm')	/* and not by momentum */
		past += d.y;
	if(abs(past) > v.y/6){
		turned = 1;
		scroll(-past);
	}
}

static void
mouse(Mouse *m)
{
	Point o;
	int i;

	o = m->xy;
	if(m->buttons & 1){
		for(;;){
			*m = emouse();
			if((m->buttons & 1) == 0)
				break;
			movepage(subpt(m->xy, o));
			o = m->xy;
		}
	}else if(m->buttons & 2){
		i = emenuhit(2, m, &cmdmenu);
		m->xy = o;
		docmd(i, m);
	}else if(m->buttons & 4){
		pagemenu.lasthit = current;
		showpage(emenuhit(3, m, &pagemenu));
	}else if(m->buttons & 8)
		scroll(-inview(o).y);
	else if(m->buttons & 16)
		scroll(inview(o).y);
}

static void
key(Rune k, Mouse *m)
{
	char buf[64];
	int i;

	switch(k){
	case Kup:
		scroll(-viewsize().y/3);
		return;
	case Kpgup:
		scroll(-viewsize().y/2);
		return;
	case Kdown:
		scroll(viewsize().y/3);
		return;
	case Kpgdown:
		scroll(viewsize().y/2);
		return;
	}
	for(i = 0; i < nelem(cmds); i++)
		if(k == cmds[i].k1 || k == cmds[i].k2 || k == cmds[i].k3){
			docmd(i, m);
			return;
		}
	if(k < 0x20 || (k & 0xFF00) == KF || (k & 0xFF00) == Spec)
		return;
	snprint(buf, sizeof buf, "%C", k);
	if(eenter("Go to", buf, sizeof buf, m) > 0)
		typed(buf);
}

static ulong
tracktime(void)
{
	Dir *d;
	ulong t;

	if((d = dirstat(track)) == nil)
		return 0;
	t = d->mtime;
	free(d);
	return t;
}

void
interact(void)
{
	enum { Egesture = 8 };
	Event e;
	Mouse m;
	ulong k, timer, t0;

	egesture(Egesture);
	timer = 0;
	t0 = 0;
	if(track){
		timer = etimer(0, 5000);
		t0 = tracktime();
	}
	memset(&m, 0, sizeof m);
	showpage(0);
	for(;;){
		k = event(&e);
		switch(k){
		case Emouse:
			m = e.mouse;
			mouse(&m);
			break;
		case Ekeyboard:
			key(e.kbdc, &m);
			break;
		case Egesture:
			follow(e.v);
			break;
		default:
			if(k == timer && tracktime() > t0)
				exits(0);
		}
	}
}
