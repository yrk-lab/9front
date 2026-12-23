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
#include "../wells/wells.h"

#define	MAXNUM	8	/* maximum number of numbers on data line */

typedef struct Graph	Graph;
typedef struct Machine	Machine;
typedef struct Req	Req;

enum {
	Gmsglen	= 16,
};

struct Graph
{
	Well;
	long		*data;
	uchar		*unreach;	/* for each of data: the host was unreachable */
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

void	rttval(Machine*, long*, long*, long*);
void	lostval(Machine*, long*, long*, long*);

Menu	menu2 = {menu2str, nil};
int		present[Nmenu2];
void		(*newvaluefn[Nmenu2])(Machine*, long*, long*, long*) = {
	rttval,
	lostval,
};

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

/*
 * a sample's column at x over the well: the line, the last value
 * to this one, the fill under it fading down
 */
void
drawdatum(Graph *g, int x, long prev, long v, long vmax)
{
	Point p, q;

	p = datapoint(g, x, v, vmax);
	q = datapoint(g, x, prev, vmax);
	if(p.y < q.y)
		drawcol(g, x, p.y, q.y+Dot);
	else
		drawcol(g, x, q.y, p.y+Dot);
	g->vmax = vmax;
}

/* an unreachable host: a line down the column, in the next colour */
void
drawmark(Graph *g, int x)
{
	int c;

	c = g->colindex;
	g->colindex = (c+1)%Ncolor;
	drawcol(g, x, g->r.min.y, g->r.max.y);
	g->colindex = c;
}

/* g's name and newest value: the round trip's time, the share lost */
void
glabel(Graph *g)
{
	char buf[32];
	ulong us;

	if(g->newvalue == rttval){
		us = g->mach->lastrtt;
		if(us >= 1000)
			snprint(buf, sizeof buf, "%lud.%ludms", us/1000, us%1000/100);
		else
			snprint(buf, sizeof buf, "%ludµs", us);
	}else
		snprint(buf, sizeof buf, "%ld%%", g->last);
	drawlab(g, g->name, buf);
}

void
redraw(Graph *g, int vmax)
{
	int i;

	/* the well whole, then the columns over it */
	wellclear(g);
	for(i=1; i<Dx(g->r); i++){
		drawdatum(g, g->r.max.x-i, g->data[i-1], g->data[i], vmax);
		if(g->unreach[i-1])
			drawmark(g, g->r.max.x-i);
	}
	drawdatum(g, g->r.min.x, g->data[i], g->data[i], vmax);
	glabel(g);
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
	int x, k;

	/* put back screen value sans message */
	if(g->overflow || *g->msg){
		clearmsg(g);
		g->overflow = 0;
	}

	memmove(g->data+1, g->data, (g->ndata-1)*sizeof(g->data[0]));
	g->data[0] = v;
	memmove(g->unreach+1, g->unreach, g->ndata-1);
	g->unreach[0] = mark != 0;
	g->last = v;
	if(g->mark){
		/* the name stays put: the whole graph again */
		redraw(g, vmax);
	}else{
		/* the middle one to the left; the corners' columns, cut, and the fading ones drawn again */
		wellshift(g);
		for(x=g->r.min.x-1; (x = wellnext(g, x)) < g->r.max.x; ){
			k = g->r.max.x - x;
			if(k >= g->ndata)
				k = g->ndata-1;
			clearcol(g, x);
			drawdatum(g, x, g->data[k-1], g->data[k], vmax);
			if(g->unreach[k-1])
				drawmark(g, x);
		}
		glabel(g);
	}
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


void
resize(void)
{
	int i, j, x, y, dx, dy, n, ondata, lw, w, gap, one;
	Graph *g;
	Rectangle area, machr, r;
	long v, vmax, mark;
	char buf[128];
	Image *win;

	win = wellsbegin();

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

	dx = (screen->r.max.x - x - lw)/nmach;
	picklook(dx, dy);
	gap = decor[look][0];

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
			wellset(g, split(machr, ngraph, j, 0), 0, j == ngraph-1);
			labcell(g, lw > 0, lw > 0 && i == 0? Rect(x, g->well.min.y, x+lw-1, g->well.max.y) : ZR);
			/* allocate data */
			ondata = g->ndata;
			g->ndata = Dx(g->r)+1;
			g->data = erealloc(g->data, g->ndata*sizeof(long));
			g->unreach = erealloc(g->unreach, g->ndata);
			if(g->ndata > ondata){
				memset(g->data+ondata, 0, (g->ndata-ondata)*sizeof(long));
				memset(g->unreach+ondata, 0, g->ndata-ondata);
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

	wellsend(win);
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
