#include <u.h>
#include <libc.h>
#include <ctype.h>
#include <auth.h>
#include <fcall.h>
#include <draw.h>
#include <event.h>
#include <keyboard.h>
#include <ip.h>
#include "icmp.h"

#define	MAXNUM	8	/* maximum number of numbers on data line */

typedef struct Graph	Graph;
typedef struct Machine	Machine;
typedef struct Req	Req;

enum {
	Gmsglen	= 16,
};

struct Graph
{
	int		colindex;
	Rectangle	r;
	long		*data;
	int		ndata;
	char		*label;
	char		*name;		/* as shown */
	void		(*newvalue)(Machine*, long*, long*, long*);
	void		(*update)(Graph*, long, long, long);
	Machine		*mach;
	int		overflow;
	Image		*overtmp;
	int		overtmplen;
	char		msg[Gmsglen];
	int		cursor;
	int		vmax;
	Rectangle	well;		/* its frame round r, or r */
	Rectangle	lab;		/* its name and value left of it, or empty */
	Image		*fade;		/* the fill, a column of r's height */
	int		fadeht;		/* the height fade was made for */
	int		fadegen;	/* and the theme */
	int		ir;		/* r's corners' radius */
	int		*inset;		/* rows cut off a corner's columns, ir of them */
	int		mark;		/* its name a watermark in r */
	int		band;		/* lab a band over r in the well, not a column */
	long		last;		/* the newest value, for its label */
};

enum
{
	MSGLEN		= 64,

	Rttmax		= 50,
};

struct Req
{
	int	seq;	/* sequence number */
	vlong	time;	/* time sent */
	Req	*next;
};

struct Machine
{
	Lock;
	char	*name;
	int	version;
	int	pingfd;
	int	nproc;

	int	rttmsgs;
	ulong	rttsum;
	ulong	lastrtt;

	int	lostmsgs;
	int	rcvdmsgs;
	ulong	lostavg;
	int	unreachable;

	ushort	seq;
	Req	*list;
};

enum
{
	Ncolor		= 6,
	Labspace	= 2,	/* room around label */
	Dot		= 2,	/* height of dot */
	Opwid		= 5,	/* strlen("add  ") or strlen("drop ") */
	NPROC		= 128,
	NMACH		= 32,
};

enum Menu2
{
	Mrtt,
	Mlost,
	Nmenu2,
};

char	*menu2str[Nmenu2+1] = {
	"add  sec rtt",
	"add  % lost ",
	nil,
};
char	*graphname[Nmenu2] = {
	"rtt",
	"lost",
};

/*
 * the look, as stats(8)'s: each graph in a well, a frame round as the
 * window system's chips; smaller, the frame thinner and squarer, then
 * gone for a line between graphs.  decor[l] is a look's gap round a
 * well, its corners' radius and its frame's width.
 */
enum
{
	Lwell,		/* frame, outline, wide gaps */
	Lthin,		/* a line round it, narrow gaps */
	Lplain,		/* a line under it */
	Nlook,
};
int	decor[Nlook][3] = {
	[Lwell]	{ 6, 5, 2 },
	[Lthin]	{ 2, 2, 1 },
	[Lplain]	{ 0, 0, 0 },
};
int	look;
int	dark;
int	labx;	/* the graphs' left, right of the label column */
Image	*wellbg, *grid, *outline, *hueline[6], *faint;
ulong	hue[6][2];	/* each colour's fill: dark, light */
ulong	tcol[Nthemerole];	/* the theme's colours as last read, 0 not yet */
int	themegen;		/* counts the theme's changes */


void	rttval(Machine*, long*, long*, long*);
void	lostval(Machine*, long*, long*, long*);

Menu	menu2 = {menu2str, nil};
int		present[Nmenu2];
void		(*newvaluefn[Nmenu2])(Machine*, long*, long*, long*) = {
	rttval,
	lostval,
};

Image		*cols[Ncolor][3];
Graph		*graph;
Machine		mach[NMACH];
int		pids[NPROC];
int		npid;
int		nmach;
int		ngraph;	/* totaly number is ngraph*nmach */
long		starttime;
int		pinginterval;

void	dropgraph(int);
void	addgraph(int);
void	startproc(void (*)(void*), void*);
void	resize(void);
long	rttscale(long);
int	which2index(int);
int	index2which(int);

void
killall(char *s)
{
	int i, pid;

	pid = getpid();
	for(i=0; i<NPROC; i++)
		if(pids[i] && pids[i]!=pid)
			postnote(PNPROC, pids[i], "kill");
	exits(s);
}

void*
emalloc(ulong sz)
{
	void *v;
	v = malloc(sz);
	if(v == nil) {
		fprint(2, "%s: out of memory allocating %ld: %r\n", argv0, sz);
		killall("mem");
	}
	memset(v, 0, sz);
	return v;
}

void*
erealloc(void *v, ulong sz)
{
	v = realloc(v, sz);
	if(v == nil) {
		fprint(2, "%s: out of memory reallocating %ld: %r\n", argv0, sz);
		killall("mem");
	}
	return v;
}

char*
estrdup(char *s)
{
	char *t;
	if((t = strdup(s)) == nil) {
		fprint(2, "%s: out of memory in strdup(%.10s): %r\n", argv0, s);
		killall("mem");
	}
	return t;
}

/* a quarter of c over white, as allocimagemix(c, DWhite) */
ulong
pale(ulong c)
{
	ulong v;
	int s, x;

	v = 0xFF;
	for(s=8; s<32; s+=8){
		x = c>>s & 0xFF;
		v |= (ulong)((x*0x3F + 0xFF*(0xFF-0x3F))/0xFF) << s;
	}
	return v;
}

/* the colours follow the theme: fills tinted into its background, lines blended */
void
mkcol(int i, ulong c0, ulong c1, ulong c2)
{
	cols[i][0] = thememix(display, pale(c0), DBack, DTint);
	cols[i][1] = thememix(display, c1, DBack, DBlend);
	cols[i][2] = thememix(display, c2, DBack, DBlend);
	hue[i][0] = c1 | 0xFF;
	hue[i][1] = pale(c0);
}

void
colinit(void)
{
	/* Peach */
	mkcol(0, 0xFFAAAAFF, 0xFFAAAAFF, 0xBB5D5DFF);
	/* Aqua */
	mkcol(1, DPalebluegreen, DPalegreygreen, DPurpleblue);
	/* Yellow */
	mkcol(2, DPaleyellow, DDarkyellow, DYellowgreen);
	/* Green */
	mkcol(3, DPalegreen, DMedgreen, DDarkgreen);
	/* Blue */
	mkcol(4, 0x00AAFFFF, 0x00AAFFFF, 0x0088CCFF);
	/* Grey */
	cols[5][0] = thememix(display, 0xEEEEEEFF, DBack, DTint);
	cols[5][1] = thememix(display, 0xCCCCCCFF, DBack, DBlend);
	cols[5][2] = thememix(display, 0x888888FF, DBack, DBlend);
	hue[5][0] = 0xCCCCCCFF;
	hue[5][1] = 0xEEEEEEFF;
}

/* a role's colour, RGBA, from its image */
ulong
themeread(int r)
{
	uchar b[4];
	Image *i;

	i = display->theme[r];
	if(unloadimage(i, Rect(i->r.min.x, i->r.min.y, i->r.min.x+1, i->r.min.y+1), b, sizeof b) < 0)
		return 0x000000FF;
	if(i->chan == GREY8)
		return b[0]<<24 | b[0]<<16 | b[0]<<8 | 0xFF;
	return b[2]<<24 | b[1]<<16 | b[0]<<8 | 0xFF;
}

ulong
themecol(int r)
{
	if(tcol[r] == 0)
		tcol[r] = themeread(r);
	return tcol[r];
}

/* k/255 of the way from a to b */
ulong
mixc(ulong a, ulong b, int k)
{
	ulong c;
	int s, x, y;

	c = 0xFF;
	for(s=8; s<32; s+=8){
		x = a>>s & 0xFF;
		y = b>>s & 0xFF;
		c |= (ulong)(x + (y-x)*k/255) << s;
	}
	return c;
}

/* colour c at alpha a, premultiplied, as one pixel */
Image*
alphacol(ulong c, int a)
{
	return allocimage(display, Rect(0, 0, 1, 1), RGBA32, 1,
		((c>>24)*a/255)<<24 | ((c>>16 & 0xFF)*a/255)<<16 | ((c>>8 & 0xFF)*a/255)<<8 | a);
}

/* the theme's images for the looks: wells, grid, lines */
void
looks(void)
{
	ulong back, c;
	int i, k;
	static ulong dk[6] = { 0xBB5D5DFF, DPurpleblue, DYellowgreen, DDarkgreen, 0x0088CCFF, 0x888888FF };

	/* the same theme as before: nothing to make */
	if(wellbg != nil && themeread(DBack) == tcol[DBack] && themeread(DText) == tcol[DText])
		return;
	memset(tcol, 0, sizeof tcol);
	themegen++;
	back = themecol(DBack);
	dark = (back>>24) + (back>>16 & 0xFF) + (back>>8 & 0xFF) < 3*0x80;
	freeimage(wellbg);
	freeimage(grid);
	freeimage(faint);
	if(dark){
		wellbg = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, mixc(back, 0x000000FF, 0x40));
		grid = alphacol(themecol(DOutlinelo), 0x1C);
	}else{
		wellbg = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, mixc(back, themecol(DBackalt), 0x50));
		grid = alphacol(themecol(DBorder), 0x0A);
	}
	faint = alphacol(themecol(DTextdim), 0x60);
	k = themecol(DBlend)>>24;
	for(i=0; i<6; i++){
		freeimage(hueline[i]);
		if(dark)
			c = mixc(themecol(DText), hue[i][0], k);
		else
			c = mixc(back, dk[i], k);
		hueline[i] = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, c);
	}
}

/* a column ht high of colour c fading from alpha a0 at the top to a1 */
Image*
mkfade(ulong c, int ht, int a0, int a1)
{
	uchar *buf;
	Image *i;
	int y, a;

	if(ht <= 0)
		return nil;
	i = allocimage(display, Rect(0, 0, 1, ht), RGBA32, 0, DTransparent);
	if(i == nil)
		return nil;
	buf = emalloc(4*ht);
	for(y=0; y<ht; y++){
		a = a0 + (a1-a0)*y/(ht>1? ht-1 : 1);
		buf[4*y] = a;	/* RGBA32: a, b, g, r */
		buf[4*y+1] = (c>>8 & 0xFF)*a/255;
		buf[4*y+2] = (c>>16 & 0xFF)*a/255;
		buf[4*y+3] = (c>>24)*a/255;
	}
	loadimage(i, i->r, buf, 4*ht);
	free(buf);
	return i;
}

/* r filled with src, its corners round by rad */
void
rfill(Image *dst, Rectangle r, int rad, Image *src, Point sp)
{
	if(rad <= 0 || Dx(r) < 2*rad+1 || Dy(r) < 2*rad+1){
		draw(dst, r, src, nil, sp);
		return;
	}
	draw(dst, Rect(r.min.x+rad, r.min.y, r.max.x-rad, r.max.y), src, nil, addpt(sp, Pt(rad, 0)));
	draw(dst, Rect(r.min.x, r.min.y+rad, r.max.x, r.max.y-rad), src, nil, addpt(sp, Pt(0, rad)));
	fillellipse(dst, Pt(r.min.x+rad, r.min.y+rad), rad, rad, src, addpt(sp, Pt(rad, rad)));
	fillellipse(dst, Pt(r.max.x-1-rad, r.min.y+rad), rad, rad, src, addpt(sp, Pt(Dx(r)-1-rad, rad)));
	fillellipse(dst, Pt(r.min.x+rad, r.max.y-1-rad), rad, rad, src, addpt(sp, Pt(rad, Dy(r)-1-rad)));
	fillellipse(dst, Pt(r.max.x-1-rad, r.max.y-1-rad), rad, rad, src, addpt(sp, Pt(Dx(r)-1-rad, Dy(r)-1-rad)));
}

/* g's well: the frame in its look, the inside the well's colour */
void
wellframe(Graph *g)
{
	static int oht, ogen;
	Rectangle w;
	Image *o, *f;
	int rad;

	w = g->well;
	rad = decor[look][1];
	switch(look){
	case Lwell:
		rfill(screen, w, rad, display->theme[DBorder], ZP);
		w = insetrect(w, 1);
		/* the outline from DOutline at the top to DOutlinelo */
		if(oht != Dy(w) || ogen != themegen){
			freeimage(outline);
			outline = allocimage(display, Rect(0, 0, 1, Dy(w)), screen->chan, 1, themecol(DOutlinelo));
			f = mkfade(themecol(DOutline), Dy(w), 0xFF, 0);
			if(outline != nil && f != nil)
				draw(outline, outline->r, f, nil, ZP);
			freeimage(f);
			oht = Dy(w);
			ogen = themegen;
		}
		o = outline;
		rfill(screen, w, rad-1, o != nil? o : display->theme[DOutline], ZP);
		rfill(screen, insetrect(w, 1), rad-2, wellbg, ZP);
		break;
	case Lthin:
		rfill(screen, w, rad, display->theme[DBorder], ZP);
		rfill(screen, insetrect(w, 1), rad-1, wellbg, ZP);
		break;
	case Lplain:
		draw(screen, w, wellbg, nil, ZP);
		draw(screen, Rect(w.min.x, w.max.y, w.max.x, w.max.y+1), display->theme[DBorder], nil, ZP);
		break;
	}
}

Point
datapoint(Graph *g, int x, long v, long vmax)
{
	Point p;

	p.x = x;
	if(vmax <= 0)
		vmax = 1;
	p.y = g->r.max.y - Dy(g->r)*v/vmax - Dot;
	if(p.y < g->r.min.y)
		p.y = g->r.min.y;
	if(p.y > g->r.max.y-Dot)
		p.y = g->r.max.y-Dot;
	return p;
}

/* the rows of column x inside g's well, its round corners cut off */
void
colspan(Graph *g, int x, int *top, int *bot)
{
	int k, n;

	n = 0;
	k = x - g->r.min.x;
	if(k > g->r.max.x-1-x)
		k = g->r.max.x-1-x;
	if(k < g->ir && g->inset != nil)
		n = g->inset[k];
	*top = g->r.min.y + n;
	*bot = g->r.max.y - n;
}

/* the well and its quarter lines in column x, inside the corners */
void
clearcol(Graph *g, int x)
{
	int i, y, top, bot;

	colspan(g, x, &top, &bot);
	draw(screen, Rect(x, top, x+1, bot), wellbg, nil, ZP);
	if(Dy(g->r) >= 16)
		for(i=1; i<4; i++){
			y = g->r.max.y - Dy(g->r)*i/4;
			if(y >= top && y < bot)
				draw(screen, Rect(x, y, x+1, y+1), grid, nil, ZP);
		}
}

/*
 * a sample's column at x over the well: the line, the last value
 * to this one, the fill under it fading down
 */
void
drawdatum(Graph *g, int x, long prev, long v, long vmax)
{
	int c, y0, y1, top, bot;
	Point p, q;

	c = g->colindex;
	p = datapoint(g, x, v, vmax);
	q = datapoint(g, x, prev, vmax);
	colspan(g, x, &top, &bot);
	y0 = p.y < q.y? p.y : q.y;
	y1 = (p.y < q.y? q.y : p.y) + Dot;
	if(y0 < top)
		y0 = top;
	if(y1 > bot)
		y1 = bot;
	if(g->fade != nil && y1 < bot)
		draw(screen, Rect(x, y1, x+1, bot), g->fade, nil, Pt(0, y1-g->r.min.y));
	if(y0 < y1)
		draw(screen, Rect(x, y0, x+1, y1), hueline[c] != nil? hueline[c] : cols[c][2], nil, ZP);
	g->vmax = vmax;
}

/* an unreachable host: a line down the column, the next colour's */
void
drawmark(Graph *g, int x)
{
	int c, top, bot;

	c = (g->colindex+1)%Ncolor;
	colspan(g, x, &top, &bot);
	draw(screen, Rect(x, top, x+1, bot), hueline[c] != nil? hueline[c] : cols[c][2], nil, ZP);
}

/* g's newest value in its own unit: the round trip's time, the share lost */
void
valstr(Graph *g, char *buf, int n)
{
	ulong us;

	if(g->newvalue == rttval){
		us = g->mach->lastrtt;
		if(us >= 1000)
			snprint(buf, n, "%lud.%ludms", us/1000, us%1000/100);
		else
			snprint(buf, n, "%ludµs", us);
	}else
		snprint(buf, n, "%ld%%", g->last);
}

/*
 * a name and a value in r: the value under the name if there is
 * room, else beside it at r's right, if it fits
 */
void
nameval(Rectangle r, char *name, char *val)
{
	int x;

	string(screen, r.min, display->theme[DText], ZP, font, name);
	if(Dy(r) >= 2*font->height){
		string(screen, Pt(r.min.x, r.min.y+font->height), display->theme[DTextdim], ZP, font, val);
		return;
	}
	x = r.max.x-stringwidth(font, val);
	if(x >= r.min.x+stringwidth(font, name)+4)
		string(screen, Pt(x, r.min.y), display->theme[DTextdim], ZP, font, val);
}

/*
 * g's name and value in the label column or in a band over the
 * graph; or the name alone in the well, faint
 */
void
drawlab(Graph *g)
{
	char buf[32];
	Rectangle r;
	Point p;

	if(g->mark){
		if(stringwidth(font, g->name)+8 > Dx(g->r) || font->height+2 > Dy(g->r))
			return;
		p.x = (g->r.min.x+g->r.max.x-stringwidth(font, g->name))/2;
		p.y = (g->r.min.y+g->r.max.y-font->height)/2;
		string(screen, p, faint, ZP, font, g->name);
		return;
	}
	r = g->lab;
	if(Dx(r) <= 0)
		return;
	valstr(g, buf, sizeof buf);
	if(g->band){
		draw(screen, r, wellbg, nil, ZP);
		nameval(Rect(r.min.x+2, r.min.y+2, r.max.x-2, r.min.y+2+font->height), g->name, buf);
		return;
	}
	draw(screen, r, display->theme[DBack], nil, ZP);
	nameval(Rect(r.min.x+Labspace, r.min.y, r.max.x-Labspace, r.max.y), g->name, buf);
}

void
redraw(Graph *g, int vmax)
{
	int i, y;

	/* the well whole, then the columns over it */
	rfill(screen, g->r, g->ir, wellbg, ZP);
	if(Dy(g->r) >= 16)
		for(i=1; i<4; i++){
			y = g->r.max.y - Dy(g->r)*i/4;
			draw(screen, Rect(g->r.min.x+g->ir, y, g->r.max.x-g->ir, y+1), grid, nil, ZP);
		}
	for(i=1; i<Dx(g->r); i++)
		drawdatum(g, g->r.max.x-i, g->data[i-1], g->data[i], vmax);
	drawdatum(g, g->r.min.x, g->data[i], g->data[i], vmax);
	drawlab(g);
}

void
clearmsg(Graph *g)
{
	if(g->overtmp != nil)
		draw(screen, g->overtmp->r, g->overtmp, nil, g->overtmp->r.min);
	g->overflow = 0;
}

void
drawmsg(Graph *g, char *msg)
{
	if(g->overtmp == nil)
		return;

	/* save previous contents of screen */
	draw(g->overtmp, g->overtmp->r, screen, nil, g->overtmp->r.min);

	/* draw message */
	if(strlen(msg) > g->overtmplen)
		msg[g->overtmplen] = 0;
	string(screen, g->overtmp->r.min, display->theme[DText], ZP, font, msg);
}

void
clearcursor(Graph *g)
{
	int x;
	long prev;

	if(g->overtmp == nil)
		return;

	if(g->cursor > 0 && g->cursor < g->ndata){
		x = g->r.max.x - g->cursor;
		prev = 0;
		if(g->cursor > 0)
			prev = g->data[g->cursor-1];
		clearcol(g, x);
		drawdatum(g, x, prev, g->data[g->cursor], g->vmax);
		g->cursor = -1;
	}
}

void
drawcursor(Graph *g, int x)
{
	if(g->overtmp == nil)
		return;

	draw(screen, Rect(x, g->r.min.y, x+1, g->r.max.y), display->theme[DTextdim], nil, ZP);
}

void
update1(Graph *g, long v, long vmax, long mark)
{
	char buf[Gmsglen];
	Rectangle r;
	int x, k;

	/* put back screen value sans message */
	if(g->overflow || *g->msg){
		clearmsg(g);
		g->overflow = 0;
	}

	memmove(g->data+1, g->data, (g->ndata-1)*sizeof(g->data[0]));
	g->data[0] = v;
	g->last = v;
	if(g->mark){
		/* the name stays put: the whole graph again */
		redraw(g, vmax);
	}else{
		/* the middle one to the left; the columns in the corners drawn again, cut */
		r = Rect(g->r.min.x+g->ir, g->r.min.y, g->r.max.x-g->ir-1, g->r.max.y);
		if(Dx(r) > 0)
			draw(screen, r, screen, nil, Pt(r.min.x+1, r.min.y));
		for(x=g->r.min.x; x<g->r.max.x; x++){
			if(x == g->r.min.x+g->ir && x < g->r.max.x-g->ir-1)
				x = g->r.max.x-g->ir-1;
			k = g->r.max.x - x;
			if(k >= g->ndata)
				k = g->ndata-1;
			clearcol(g, x);
			drawdatum(g, x, g->data[k-1], g->data[k], vmax);
		}
		drawlab(g);
	}
	if(mark)
		drawmark(g, g->r.max.x-1);
	if(v>vmax){
		g->overflow = 1;
		sprint(buf, "%ld", v);
		drawmsg(g, buf);
	} else if(*g->msg)
		drawmsg(g, g->msg);

	if(g->cursor >= 0){
		g->cursor++;
		if(g->cursor >= g->ndata){
			g->cursor = -1;
			if(*g->msg){
				clearmsg(g);
				*g->msg = 0;
			}
		}
	}

}

void
pinglost(Machine *m, Req*)
{
	m->lostmsgs++;
}

void
pingreply(Machine *m, Req *r)
{
	ulong x;

	x = r->time/1000LL;
	m->rttsum += x;
	m->rcvdmsgs++;
	m->rttmsgs++;
}


void
pingclean(Machine *m, ushort seq, vlong now)
{
	Req **l, *r;
	vlong x, y;

	y = 10LL*1000000000LL;
	for(l = &m->list; *l; ){
		r = *l;
		x = now - r->time;
		if(x > y || r->seq == seq){
			*l = r->next;
			r->time = x;
			if(r->seq != seq)
				pinglost(m, r);
			else
				pingreply(m, r);
			free(r);
		} else
			l = &(r->next);
	}
}

void
pingsend(Machine *m)
{
	int i;
	uchar buf[128];
	char err[ERRMAX];
	Icmphdr *ip;
	Req *r;

	ip = (Icmphdr *)(buf + (m->version==4? IPV4HDR_LEN: IPV6HDR_LEN));
	memset(buf, 0, sizeof buf);
	r = malloc(sizeof *r);
	if(r == nil)
		return;

	for(i = ip->data-buf; i < MSGLEN; i++)
		buf[i] = i;
	ip->type = m->version==4? EchoRequest: EchoRequestV6;
	ip->code = 0;
	ip->seq[0] = m->seq;
	ip->seq[1] = m->seq>>8;
	r->seq = m->seq;
	r->time = nsec();
	lock(m);
	pingclean(m, -1, r->time);
	r->next = m->list;
	m->list = r;
	unlock(m);
	if(write(m->pingfd, buf, MSGLEN) < MSGLEN){
		errstr(err, sizeof err);
		if(strstr(err, "unreach")||strstr(err, "exceed"))
			m->unreachable++;
	}
	m->seq++;
}

void
pingrcv(void *arg)
{
	int i, n;
	uchar buf[512];
	ushort x;
	Icmphdr *ip;
	Machine *m = arg;

	ip = (Icmphdr *)(buf + (m->version==4? IPV4HDR_LEN: IPV6HDR_LEN));
	for(;;){
		n = read(m->pingfd, buf, sizeof(buf));
		if(n <= 0)
			break;
		if(n < MSGLEN)
			continue;
		for(i = ip->data-buf; i < MSGLEN; i++)
			if(buf[i] != (i&0xff))
				break;
		if(i != MSGLEN)
			continue;
		x = (ip->seq[1]<<8) | ip->seq[0];
		if(ip->type != (m->version==4? EchoReply: EchoReplyV6) || ip->code != 0)
			continue;
		lock(m);
		pingclean(m, x, nsec());
		unlock(m);
	}
}

void
initmach(Machine *m, char *name)
{
	int cfd = -1;
	char *p;

	srand(time(0));
	p = strchr(name, '!');
	if(p){
		p++;
		m->name = estrdup(p+1);
	}else
		p = name;
	m->name = estrdup(p);
	m->nproc = 1;

	m->version = 4;
	if(strstr(name, "icmpv6!") != nil)
		m->version = 6;
again:
	m->pingfd = dial(netmkaddr(m->name, m->version==4? "icmp": "icmpv6", "1"), nil, nil, &cfd);
	if(m->pingfd < 0){
		if(m->version == 4){
			m->version = 6;
			goto again;
		}
		sysfatal("dialing %s: %r", m->name);
	}
	write(cfd, "ignoreadvice", 12);
	close(cfd);
	startproc(pingrcv, m);
}

long
rttscale(long x)
{
	if(x == 0)
		return 0;
	x = 10.0*log10(x) - 20.0;
	if(x < 0)
		x = 0;
	return x;
}

double
rttunscale(long x)
{
	double dx;

	x += 20;
	dx = x;
	return pow(10.0, dx/10.0);
}

void
rttval(Machine *m, long *v, long *vmax, long *mark)
{
	ulong x;

	if(m->rttmsgs == 0){
		x = m->lastrtt;
	} else {
		x = m->rttsum/m->rttmsgs;
		m->rttsum = m->rttmsgs = 0;
		m->lastrtt = x;
	}

	*v = rttscale(x);
	*vmax = Rttmax;
	*mark = 0;
}

void
lostval(Machine *m, long *v, long *vmax, long *mark)
{
	ulong x;

	if(m->rcvdmsgs+m->lostmsgs > 0)
		x = (m->lostavg>>1) + (((m->lostmsgs*100)/(m->lostmsgs + m->rcvdmsgs))>>1);
	else
		x = m->lostavg;
	m->lostavg = x;
	m->lostmsgs = m->rcvdmsgs = 0;

	if(m->unreachable){
		m->unreachable = 0;
		*mark = 100;
	} else
		*mark = 0;

	*v = x;
	*vmax = 100;
}

void
usage(void)
{
	fprint(2, "usage: %s machine [machine...]\n", argv0);
	exits("usage");
}

void
addgraph(int n)
{
	Graph *g, *ograph;
	int i, j;
	static int nadd;

	if(n > nelem(menu2str))
		abort();
	/* avoid two adjacent graphs of same color */
	if(ngraph>0 && graph[ngraph-1].colindex==nadd%Ncolor)
		nadd++;
	ograph = graph;
	graph = emalloc(nmach*(ngraph+1)*sizeof(Graph));
	for(i=0; i<nmach; i++)
		for(j=0; j<ngraph; j++)
			graph[i*(ngraph+1)+j] = ograph[i*ngraph+j];
	free(ograph);
	ngraph++;
	for(i=0; i<nmach; i++){
		g = &graph[i*ngraph+(ngraph-1)];
		memset(g, 0, sizeof(Graph));
		g->label = menu2str[n]+Opwid;
		g->name = graphname[n];
		g->newvalue = newvaluefn[n];
		g->update = update1;	/* no other update functions yet */
		g->mach = &mach[i];
		g->colindex = nadd%Ncolor;
	}
	present[n] = 1;
	nadd++;
}

int
which2index(int which)
{
	int i, n;

	n = -1;
	for(i=0; i<ngraph; i++){
		if(strcmp(menu2str[which]+Opwid, graph[i].label) == 0){
			n = i;
			break;
		}
	}
	if(n < 0){
		fprint(2, "%s: internal error can't drop graph\n", argv0);
		killall("error");
	}
	return n;
}

int
index2which(int index)
{
	int i, n;

	n = -1;
	for(i=0; i<Nmenu2; i++){
		if(strcmp(menu2str[i]+Opwid, graph[index].label) == 0){
			n = i;
			break;
		}
	}
	if(n < 0){
		fprint(2, "%s: internal error can't identify graph\n", argv0);
		killall("error");
	}
	return n;
}

void
dropgraph(int which)
{
	Graph *ograph;
	int i, j, n;

	if(which > nelem(menu2str))
		abort();
	/* convert n to index in graph table */
	n = which2index(which);
	ograph = graph;
	graph = emalloc(nmach*(ngraph-1)*sizeof(Graph));
	for(i=0; i<nmach; i++){
		for(j=0; j<n; j++)
			graph[i*(ngraph-1)+j] = ograph[i*ngraph+j];
		free(ograph[i*ngraph+j].data);
		freeimage(ograph[i*ngraph+j].overtmp);
		freeimage(ograph[i*ngraph+j].fade);
		free(ograph[i*ngraph+j].inset);
		for(j++; j<ngraph; j++)
			graph[i*(ngraph-1)+j-1] = ograph[i*ngraph+j];
	}
	free(ograph);
	ngraph--;
	present[which] = 0;
}

void
addmachine(char *name)
{
	if(ngraph > 0){
		fprint(2, "%s: internal error: ngraph>0 in addmachine()\n", argv0);
		usage();
	}
	if(nmach == NMACH)
		sysfatal("too many machines");
	initmach(&mach[nmach++], name);
}


/* the j-th of n equal parts of r, across (side by side) or down; the last takes what is left */
Rectangle
split(Rectangle r, int n, int j, int across)
{
	int w;

	if(across){
		w = Dx(r)/n;
		return Rect(r.min.x+j*w, r.min.y, j == n-1? r.max.x : r.min.x+(j+1)*w, r.max.y);
	}
	w = Dy(r)/n;
	return Rect(r.min.x, r.min.y+j*w, r.max.x, j == n-1? r.max.y : r.min.y+(j+1)*w);
}

/*
 * where g's name and value go: in the label column, at lab, if
 * there is one (col); else in a band over the graph, if it is high
 * enough; else the name alone in the well
 */
void
labcell(Graph *g, int col, Rectangle lab)
{
	g->lab = lab;
	g->band = 0;
	g->mark = 0;
	if(col)
		return;
	if(2*Dy(g->r) >= 5*font->height){
		g->lab = Rect(g->r.min.x+g->ir, g->r.min.y, g->r.max.x-g->ir, g->r.min.y+font->height+4);
		g->r.min.y = g->lab.max.y;
		g->band = 1;
	}else
		g->mark = 1;
}

void
resize(void)
{
	int i, j, k, x, y, dx, dy, n, ondata, lw, w, gap, rad, fw, one;
	Graph *g;
	Rectangle area, machr, slot, r;
	long v, vmax, mark;
	char buf[128];
	Image *win, *off;

	looks();
	/* drawn off the screen and put up at once, as stats does */
	win = screen;
	off = allocimage(display, screen->r, screen->chan, 0, DNofill);
	if(off != nil)
		screen = off;
	draw(screen, screen->r, display->theme[DBack], nil, ZP);

	x = screen->r.min.x;
	y = screen->r.min.y + Labspace+font->height+Labspace;
	dy = (screen->r.max.y - y)/ngraph;

	/* the label column, each name and its value, while the graphs stay at least square */
	one = dy < 2*font->height+decor[Lwell][0];
	w = stringwidth(font, "999.9ms");
	lw = 0;
	for(i=0; i<ngraph; i++){
		n = stringwidth(font, graph[i].name);
		if(one)
			n += 4+w;
		else if(n < w)
			n = w;
		if(n > lw)
			lw = n;
	}
	lw += 2*Labspace+2;
	if((Dx(screen->r)-lw)/nmach < dy || dy < font->height+2)
		lw = 0;

	/* the look the graphs' size allows: frames no more than a quarter */
	dx = (screen->r.max.x - x - lw)/nmach;
	for(look=Lwell; look<Lplain; look++){
		gap = decor[look][0];
		rad = decor[look][1];
		fw = decor[look][2];
		if(4*(gap+2*rad) <= dx && 4*(gap+2*fw) <= dy)
			break;
	}
	gap = decor[look][0];
	rad = decor[look][1];
	fw = decor[look][2];

	/* the machines' names over their graphs */
	area = insetrect(Rect(x+lw, y, screen->r.max.x, screen->r.max.y), gap/2);
	for(i=0; i<nmach; i++){
		machr = split(area, nmach, i, 1);
		j = Dx(machr)/stringwidth(font, "0");
		snprint(buf, sizeof buf, "%.*s", j, mach[i].name);
		string(screen, Pt(machr.min.x+gap/2+Labspace, screen->r.min.y+Labspace), display->theme[DText], ZP, font, buf);
	}

	for(i=0; i<nmach; i++){
		machr = split(area, nmach, i, 1);
		if(look == Lplain && i > 0)
			draw(screen, Rect(machr.min.x-1, machr.min.y, machr.min.x, machr.max.y), display->theme[DBorder], nil, ZP);
		for(j=0; j<ngraph; j++){
			g = &graph[i*ngraph+j];
			slot = split(machr, ngraph, j, 0);
			if(look == Lplain){
				/* a line between plain graphs */
				g->well = slot;
				if(j < ngraph-1)
					g->well.max.y--;
				g->r = g->well;
			}else{
				g->well = insetrect(slot, gap/2);
				g->r = insetrect(g->well, fw);
			}
			/* the graph to the well's sides, its corners cut round */
			g->ir = look == Lplain? 0 : rad-fw;
			free(g->inset);
			g->inset = nil;
			if(g->ir > 0){
				g->inset = emalloc(g->ir*sizeof(int));
				for(k=0; k<g->ir; k++)
					g->inset[k] = g->ir - (int)sqrt(g->ir*g->ir - (g->ir-k)*(g->ir-k));
			}
			labcell(g, lw > 0, lw > 0 && i == 0? Rect(x, g->well.min.y, x+lw-1, g->well.max.y) : ZR);
			/* allocate data */
			ondata = g->ndata;
			g->ndata = Dx(g->r)+1;
			g->data = erealloc(g->data, g->ndata*sizeof(long));
			if(g->ndata > ondata)
				memset(g->data+ondata, 0, (g->ndata-ondata)*sizeof(long));
			if(g->fade == nil || g->fadeht != Dy(g->r) || g->fadegen != themegen){
				freeimage(g->fade);
				if(dark)
					g->fade = mkfade(hue[g->colindex][0], Dy(g->r), 0xBF, 0x0F);
				else
					g->fade = mkfade(hue[g->colindex][1], Dy(g->r), 0xF2, 0x40);
				g->fadeht = Dy(g->r);
				g->fadegen = themegen;
			}
			wellframe(g);
			g->overflow = 0;
			*g->msg = 0;
			freeimage(g->overtmp);
			g->overtmp = nil;
			g->overtmplen = 0;
			r = g->r;
			r.max.y = r.min.y+font->height;
			n = (g->r.max.x - r.min.x)/stringwidth(font, "9");
			if(n > 4){
				if(n > Gmsglen)
					n = Gmsglen;
				r.max.x = r.min.x+stringwidth(font, "9")*n;
				g->overtmplen = n;
				g->overtmp = allocimage(display, r, screen->chan, 0, -1);
			}
			g->newvalue(g->mach, &v, &vmax, &mark);
			redraw(g, vmax);
		}
	}

	if(off != nil){
		screen = win;
		draw(screen, screen->r, off, nil, screen->r.min);
		freeimage(off);
	}
	flushimage(display, 1);
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0) {
		fprint(2, "%s: can't reattach to window\n", argv0);
		killall("reattach");
	}
	resize();
}

void
dobutton2(Mouse *m)
{
	int i;

	for(i=0; i<Nmenu2; i++)
		if(present[i])
			memmove(menu2str[i], "drop ", Opwid);
		else
			memmove(menu2str[i], "add  ", Opwid);
	i = emenuhit(3, m, &menu2);
	if(i >= 0){
		if(!present[i])
			addgraph(i);
		else if(ngraph > 1)
			dropgraph(i);
		resize();
	}
}

void
dobutton1(Mouse *m)
{
	int i, n, dx, dt;
	Graph *g;
	char *e;
	double f;

	for(i = 0; i < ngraph*nmach; i++){
		if(ptinrect(m->xy, graph[i].r))
			break;
	}
	if(i == ngraph*nmach)
		return;

	g = &graph[i];
	if(g->overtmp == nil)
		return;

	/* clear any previous message and cursor */
	if(g->overflow || *g->msg){
		clearmsg(g);
		*g->msg = 0;
		clearcursor(g);
	}

	dx = g->r.max.x - m->xy.x;
	g->cursor = dx;
	dt = dx*pinginterval;
	e = &g->msg[sizeof(g->msg)];
	seprint(g->msg, e, "%s", ctime(starttime-dt/1000)+11);
	g->msg[8] = 0;
	n = 8;

	switch(index2which(i)){
	case Mrtt:
		f = rttunscale(g->data[dx]);
		seprint(g->msg+n, e, " %3.3g", f/1000000);
		break;
	case Mlost:
		seprint(g->msg+n, e, " %ld%%", g->data[dx]);
		break;
	}

	drawmsg(g, g->msg);
	drawcursor(g, m->xy.x);
}

void
startproc(void (*f)(void*), void *arg)
{
	int pid;

	switch(pid = rfork(RFPROC|RFMEM|RFNOWAIT)){
	case -1:
		fprint(2, "%s: fork failed: %r\n", argv0);
		killall("fork failed");
	case 0:
		f(arg);
		killall("process died");
		exits(nil);
	}
	pids[npid++] = pid;
}

void
main(int argc, char *argv[])
{
	Event e;
	int i, j, Etimer;
	long v, vmax, mark;
	char flags[10], *f, *p;

	fmtinstall('V', eipfmt);

	f = flags;
	pinginterval = 5000;		/* 5 seconds */
	ARGBEGIN{
	case 'i':
		p = ARGF();
		if(p == nil)
			usage();
		pinginterval = atoi(p);
		break;
	default:
		if(f - flags >= sizeof(flags)-1)
			usage();
		*f++ = ARGC();
		break;
	}ARGEND
	*f = 0;

	pids[npid++] = getpid();

	for(i=0; i<argc; i++)
		addmachine(argv[i]);

	for(f = flags; *f; f++)
		switch(*f){
		case 'l':
			addgraph(Mlost);
			break;
		case 'r':
			addgraph(Mrtt);
			break;
		}

	if(nmach == 0)
		usage();

	if(ngraph == 0)
		addgraph(Mrtt);

	for(i=0; i<nmach; i++)
		for(j=0; j<ngraph; j++)
			graph[i*ngraph+j].mach = &mach[i];

	if(initdraw(nil, nil, argv0) < 0){
		fprint(2, "%s: initdraw failed: %r\n", argv0);
		exits("initdraw");
	}
	colinit();
	einit(Emouse|Ekeyboard);
	Etimer = etimer(0, pinginterval/nmach);
	resize();

	starttime = time(0);
	j = 0;

	for(;;)
		switch(eread(Emouse|Ekeyboard|Etimer, &e)){
		case Emouse:
			if(e.mouse.buttons == 4)
				dobutton2(&e.mouse);
			else if(e.mouse.buttons == 1)
				dobutton1(&e.mouse);
			break;
		case Ekeyboard:
			if(e.kbdc==Kdel || e.kbdc=='q')
				killall(nil);
			break;
		default: /* Etimer */
			if(j == nmach){
				j = 0;
				for(i=0; i<nmach*ngraph; i++){
					graph[i].newvalue(graph[i].mach, &v, &vmax, &mark);
					graph[i].update(&graph[i], v, vmax, mark);
				}
				starttime = time(0);
			}
			flushimage(display, 1);
			pingsend(&mach[j%nmach]);
			j++;
		}
}
