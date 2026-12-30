#include <u.h>
#include <libc.h>
#include <ctype.h>
#include <draw.h>
#include <event.h>
#include <keyboard.h>
#include "wells/wells.h"

#define	MAXNUM	10	/* maximum number of numbers on data line */

typedef struct Graph	Graph;
typedef struct Machine	Machine;

struct Graph
{
	Well;
	int		*data;
	int		*video;		/* gpu's second line, or nil */
	int		ndata;
	char		*label;
	void		(*newvalue)(Machine*, uvlong*, uvlong*, int);
	void		(*update)(Graph*, uvlong, uvlong);
	Machine		*mach;
	int		overflow;
	Image		*overtmp;
	uvlong		hiwater;
	uvlong		last, lastmax;	/* the newest value, for its label */
	uvlong		fullmax;	/* its max as read, not rounded for the scale */
};

enum
{
	/* /dev/swap */
	Mem		= 0,
	Maxmem,
	Swap,
	Maxswap,
	Reclaim,
	Maxreclaim,
	Kern,
	Maxkern,
	Draw,
	Maxdraw,

	/* /dev/sysstats */
	Procno	= 0,
	Context,
	Interrupt,
	Syscall,
	Fault,
	TLBfault,
	TLBpurge,
	Load,
	Idle,
	InIntr,

	/* /net/ether0/stats */
	In		= 0,
	Link,
	Out,
	Err0,
	Overflows,
	Soverflows,
};

struct Machine
{
	char		*name;
	char		*shortname;

	int		pid;
	int		nproc;

	int		statsfd;
	int		swapfd;
	int		etherfd[10];
	int		batteryfd;
	int		tempfd;
	int		gpufd;

	uvlong		devswap[10];
	uvlong		devsysstat[10];
	uvlong		prevsysstat[10];
	uvlong		netetherstats[9];
	uvlong		prevetherstats[9];
	uvlong		batterystats[6];
	uvlong		temp[10];
	uvlong		gpu[3];		/* ns the GPU's render engine, blitter and video engine were busy */
	uvlong		prevgpu[3];

	/* big enough to hold /dev/sysstat even with many processors */
	char		buf[8*1024];
	char		*bufp;
	char		*ebufp;
};

enum
{
	Ysqueeze	= 2,	/* vertical squeezing of label text */
	Opwid		= 5,	/* strlen("add  ") or strlen("drop ") */
	Nlab		= 3,	/* max number of labels on y axis */
	Lablen		= 16,	/* max length of label */
	Lx		= 4,	/* label tick length */
};

int	labx;	/* the graphs' left, right of the label column */

enum Menu2
{
	Mbattery,
	Mcontext,
	Mether,
	Methererr,
	Metherin,
	Metherout,
	Metherovf,
	Mfault,
	Mgpu,
	Midle,
	Minintr,
	Mintr,
	Mload,
	Mmem,
	Mswap,
	Mreclaim,
	Mkern,
	Mdraw,
	Msyscall,
	Mtlbmiss,
	Mtlbpurge,
	Mtemp,
	Nmenu2,
};

char	*menu2str[Nmenu2+1] = {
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


void	contextval(Machine*, uvlong*, uvlong*, int),
	etherval(Machine*, uvlong*, uvlong*, int),
	ethererrval(Machine*, uvlong*, uvlong*, int),
	etherovfval(Machine*, uvlong*, uvlong*, int),
	etherinval(Machine*, uvlong*, uvlong*, int),
	etheroutval(Machine*, uvlong*, uvlong*, int),
	faultval(Machine*, uvlong*, uvlong*, int),
	gpuval(Machine*, uvlong*, uvlong*, int),
	intrval(Machine*, uvlong*, uvlong*, int),
	inintrval(Machine*, uvlong*, uvlong*, int),
	loadval(Machine*, uvlong*, uvlong*, int),
	idleval(Machine*, uvlong*, uvlong*, int),
	memval(Machine*, uvlong*, uvlong*, int),
	swapval(Machine*, uvlong*, uvlong*, int),
	reclaimval(Machine*, uvlong*, uvlong*, int),
	kernval(Machine*, uvlong*, uvlong*, int),
	drawval(Machine*, uvlong*, uvlong*, int),
	syscallval(Machine*, uvlong*, uvlong*, int),
	tlbmissval(Machine*, uvlong*, uvlong*, int),
	tlbpurgeval(Machine*, uvlong*, uvlong*, int),
	batteryval(Machine*, uvlong*, uvlong*, int),
	tempval(Machine*, uvlong*, uvlong*, int);
uvlong	gpuns(Machine*, int);

Menu	menu2 = {menu2str, nil};
int	present[Nmenu2];
void	(*newvaluefn[Nmenu2])(Machine*, uvlong*, uvlong*, int init) = {
	batteryval,
	contextval,
	etherval,
	ethererrval,
	etherinval,
	etheroutval,
	etherovfval,
	faultval,
	gpuval,
	idleval,
	inintrval,
	intrval,
	loadval,
	memval,
	swapval,
	reclaimval,
	kernval,
	drawval,
	syscallval,
	tlbmissval,
	tlbpurgeval,
	tempval,
};

Graph	*graph;
Machine	*mach;
char	*mysysname;
char	argchars[] = "8bcdeEfgiIkmlnprstwz";
int 	parity;	/* toggled to avoid patterns in textured background */
int	nmach;
int	ngraph;	/* totaly number is ngraph*nmach */
double	scale = 1.0;
int	logscale = 0;
int	ylabels = 0;
int	sleeptime = 1000;
int	batteryperiod = 10000;
int	tempperiod = 1000;
int	notitle;	/* the graphs in a row, no machine's name over them */
int	superpid = 0;

void
killall(void)
{
	postnote(PNGROUP, superpid, "kill");
}

void*
emalloc(ulong sz)
{
	void *v;
	if((v = malloc(sz)) == nil)
		sysfatal("malloc: %r");
	memset(v, 0, sz);
	return v;
}

void*
erealloc(void *v, ulong sz)
{
	if((v = realloc(v, sz)) == nil && sz != 0)
		sysfatal("realloc: %r");
	return v;
}

char*
estrdup(char *s)
{
	if((s = strdup(s)) == nil)
		sysfatal("strdup: %r");
	return s;
}

void
checkhung(void)
{
	static char *Etab[] = {
		"i/o on hungup channel",
		"tls error",
	};
	char err[ERRMAX];
	int i;

	rerrstr(err, sizeof(err));
	for(i = 0; i < nelem(Etab); i++)
		if(strncmp(err, Etab[i], strlen(Etab[i])) == 0)
			exits("restart");	/* let supervisor handle restart */
}

int
eopen(char *name, int mode)
{
	int fd;

	if((fd = open(name, mode)) < 0)
		checkhung();
	return fd;
}

int
loadbuf(Machine *m, int *fd)
{
	int n;

	if(*fd < 0)
		return 0;
	seek(*fd, 0, 0);
	n = read(*fd, m->buf, sizeof m->buf-1);
	if(n < 0){
		checkhung();
		return 0;
	}
	m->bufp = m->buf;
	m->ebufp = m->buf+n;
	m->buf[n] = 0;
	return 1;
}

void
label(Point p, int dy, char *text)
{
	char *s;
	Rune r[2];
	int w, maxw, maxy;

	p.x += Labspace;
	maxy = p.y+dy;
	maxw = 0;
	r[1] = '\0';
	for(s=text; *s; ){
		if(p.y+font->height-Ysqueeze > maxy)
			break;
		w = chartorune(r, s);
		s += w;
		w = runestringwidth(font, r);
		if(w > maxw)
			maxw = w;
		runestring(screen, p, display->theme[DText], ZP, font, r);
		p.y += font->height-Ysqueeze;
	}
}

Point
paritypt(int x)
{
	return Pt(x+parity, 0);
}

Point
datapoint(Graph *g, int x, uvlong v, uvlong vmax)
{
	Point p;
	double y;

	p.x = x;
	y = ((double)v)/(vmax*scale);
	if(logscale){
		/*
		 * Arrange scale to cover a factor of 1000.
		 * vmax corresponds to the 100 mark.
		 * 10*vmax is the top of the scale.
		 */
		if(y <= 0.)
			y = 0;
		else{
			y = log10(y);
			/* 1 now corresponds to the top; -2 to the bottom; rescale */
			y = (y+2.)/3.;
		}
	}
	if(y >= 1.)
		y = 1;
	if(y <= 0.)
		y = 0;
	p.y = g->r.max.y - Dy(g->r)*y - Dot;
	if(p.y < g->r.min.y)
		p.y = g->r.min.y;
	if(p.y > g->r.max.y-Dot)
		p.y = g->r.max.y-Dot;
	return p;
}

/*
 * a sample's column at x over the well: the line, value j to value
 * i, the fill under it fading down; the video engine's line over
 * it, only where it was busy
 */
void
drawdatum(Graph *g, int x, int j, int i, uvlong vmax)
{
	Point p, q;
	int c;

	p = datapoint(g, x, g->data[i], vmax);
	q = datapoint(g, x, g->data[j], vmax);
	if(p.y < q.y)
		drawcol(g, x, p.y, q.y+Dot);
	else
		drawcol(g, x, q.y, p.y+Dot);
	if(g->video == nil || g->video[i] == 0 && g->video[j] == 0)
		return;
	c = g->colindex == 4? 0 : 4;	/* blue, or on blue red */
	p = datapoint(g, x, g->video[i], vmax);
	q = datapoint(g, x, g->video[j], vmax);
	if(p.y < q.y)
		drawline(g, x, p.y, q.y+Dot, c);
	else
		drawline(g, x, q.y, p.y+Dot, c);
}

/* g's newest value in its own unit */
void
valstr(Graph *g, char *buf, int n)
{
	if(g->newvalue == tempval)
		snprint(buf, n, "%llud°C", g->last);
	else if(g->fullmax > 0)
		snprint(buf, n, "%llud%%", g->last*100/(g->hiwater > g->fullmax? g->hiwater : g->fullmax));
	else if(g->lastmax > 0)
		snprint(buf, n, "%llud%%", g->last*100/g->lastmax);
	else
		snprint(buf, n, "%llud", g->last);
}

/* g's name, without the menu's padding, and its value */
void
glabel(Graph *g)
{
	char buf[32], name[32], *e;

	snprint(name, sizeof name, "%s", g->label);
	for(e = name+strlen(name); e > name && e[-1] == ' '; e--)
		e[-1] = 0;
	valstr(g, buf, sizeof buf);
	drawlab(g, name, buf);
}


/* round vmax such that ylabel's have at most 3 non-zero digits */
uvlong
roundvmax(uvlong v)
{
	int e, o;

	e = ceil(log10(v)) - 2;
	if(e <= 0)
		return v + (v % 4);
	o = pow10(e);
	v /= o;
	v &= ~1;
	return v * o;
}


void
labelstrs(Graph *g, char strs[Nlab][Lablen], int *np)
{
	int j;
	uvlong v, vmax;

	g->newvalue(g->mach, &v, &vmax, 1);
	if(vmax == 0)
		vmax = 1;
	if(g->hiwater > vmax)
		vmax = g->hiwater;
	vmax = roundvmax(vmax);
	if(logscale){
		for(j=1; j<=2; j++)
			sprint(strs[j-1], "%g", scale*pow10(j)*(double)vmax/100.);
		*np = 2;
	}else{
		for(j=1; j<=3; j++)
			sprint(strs[j-1], "%g", scale*j*(double)vmax/4.0);
		*np = 3;
	}
}

int
labelwidth(void)
{
	int i, j, n, w, maxw;
	char strs[Nlab][Lablen];

	maxw = 0;
	for(i=0; i<ngraph; i++){
		/* choose value for rightmost graph */
		labelstrs(&graph[ngraph*(nmach-1)+i], strs, &n);
		for(j=0; j<n; j++){
			w = stringwidth(font, strs[j]);
			if(w > maxw)
				maxw = w;
		}
	}
	return maxw;
}

int
drawlabels(int maxx)
{
	int x, j, k, y, dy, dx, starty, startx, nlab, ly;
	int wid;
	Graph *g;
	char labs[Nlab][Lablen];
	Rectangle r;

	/* label left edge */
	x = screen->r.min.x;
	y = screen->r.min.y + Labspace+font->height+Labspace;
	dy = (screen->r.max.y - y)/ngraph;
	dx = Labspace+stringwidth(font, "0")+Labspace;
	startx = x+dx+1;
	starty = y;
	dx = (screen->r.max.x - startx)/nmach;

	if(dy <= Nlab * (font->height + 1))
		return maxx;

	/* if there's not enough room */
	if((wid = labelwidth()) >= dx-10)
		return maxx;

	maxx -= 1+Lx+wid;
	draw(screen, Rect(maxx, starty, maxx+1, screen->r.max.y), display->theme[DText], nil, ZP);
	y = starty;
	for(j=0; j<ngraph; j++, y+=dy){
		/* choose value for rightmost graph */
		g = &graph[ngraph*(nmach-1)+j];
		labelstrs(g, labs, &nlab);
		r = Rect(maxx+1, y, screen->r.max.x, y+dy-1);
		if(j == ngraph-1)
			r.max.y = screen->r.max.y;
		draw(screen, r, cols[g->colindex][0], nil, paritypt(r.min.x));
		for(k=0; k<nlab; k++){
			ly = y + (dy*(nlab-k)/(nlab+1));
			draw(screen, Rect(maxx+1, ly, maxx+1+Lx, ly+1), display->theme[DText], nil, ZP);
			ly -= font->height/2;
			string(screen, Pt(maxx+1+Lx, ly), display->theme[DText], ZP, font, labs[k]);
		}
	}
	return maxx;
}


void
redraw(Graph *g, uvlong vmax)
{
	int i;

	/* the well whole, then the columns over it */
	wellclear(g);
	for(i=1; i<Dx(g->r); i++)
		drawdatum(g, g->r.max.x-i, i-1, i, vmax);
	drawdatum(g, g->r.min.x, i, i, vmax);
	g->overflow = 0;
	glabel(g);
}

void
update1(Graph *g, uvlong v, uvlong vmax)
{
	char buf[48];
	int overflow, x, k;

	if(g->video != nil){
		memmove(g->video+1, g->video, (g->ndata-1)*sizeof(g->video[0]));
		g->video[0] = gpuns(g->mach, 2);
	}
	overflow = 0;
	if(v > g->hiwater){
		g->hiwater = v;
		if(v > vmax){
			overflow = 1;
			g->hiwater = v;
			if(ylabels)
				drawlabels(screen->r.max.x);
			redraw(g, g->hiwater);
		}
	}
	if(g->hiwater > vmax)
		vmax = g->hiwater;
	if(g->overflow && g->overtmp!=nil)
		draw(screen, g->overtmp->r, g->overtmp, nil, g->overtmp->r.min);
	memmove(g->data+1, g->data, (g->ndata-1)*sizeof(g->data[0]));
	g->data[0] = v;
	g->last = v;
	g->lastmax = vmax;
	if(g->mark){
		/* the name stays put: the whole graph again */
		redraw(g, vmax);
		return;
	}
	/* the middle one to the left; the corners' columns, cut, and the fading ones drawn again */
	wellshift(g);
	for(x=g->r.min.x-1; (x = wellnext(g, x)) < g->r.max.x; ){
		k = g->r.max.x - x;
		if(k >= g->ndata)
			k = g->ndata-1;
		clearcol(g, x);
		drawdatum(g, x, k-1, k, vmax);
	}
	g->overflow = 0;
	glabel(g);
	if(overflow && g->overtmp!=nil){
		g->overflow = 1;
		draw(g->overtmp, g->overtmp->r, screen, nil, g->overtmp->r.min);
		sprint(buf, "%llud", v);
		string(screen, g->overtmp->r.min, display->theme[DText], ZP, font, buf);
	}
}

/* read one line of text from buffer and process integers */
int
readnums(Machine *m, int n, uvlong *a, int spanlines)
{
	int i;
	char *p, *ep;

	if(spanlines)
		ep = m->ebufp;
	else
		for(ep=m->bufp; ep<m->ebufp; ep++)
			if(*ep == '\n')
				break;
	p = m->bufp;
	for(i=0; i<n && p<ep; i++){
		while(p<ep && (!isascii(*p) || !isdigit(*p)) && *p!='-')
			p++;
		if(p == ep)
			break;
		a[i] = strtoull(p, &p, 10);
	}
	if(ep < m->ebufp)
		ep++;
	m->bufp = ep;
	return i == n;
}

int
readswap(Machine *m, uvlong *a)
{
	static int xxx = 0;

	if(strstr(m->buf, "memory\n")){
		/* new /dev/swap - skip first 3 numbers */
		if(!readnums(m, 7, a, 1))
			return 0;

		a[Mem] = a[3];
		a[Maxmem] = a[4];
		a[Swap] = a[5];
		a[Maxswap] = a[6];

		a[Reclaim] = 0;
		a[Maxreclaim] = 0;
		if(m->bufp = strstr(m->buf, "reclaim")){
			while(m->bufp > m->buf && m->bufp[-1] != '\n')
				m->bufp--;
			a[Reclaim] = strtoull(m->bufp, &m->bufp, 10);
			while(*m->bufp++ == '/')
				a[Maxreclaim] = strtoull(m->bufp, &m->bufp, 10);
		}

		a[Kern] = 0;
		a[Maxkern] = 0;
		if(m->bufp = strstr(m->buf, "kernel malloc")){
			while(m->bufp > m->buf && m->bufp[-1] != '\n')
				m->bufp--;
			a[Kern] = strtoull(m->bufp, &m->bufp, 10);
			while(*m->bufp++ == '/')
				a[Maxkern] = strtoull(m->bufp, &m->bufp, 10);
		}

		a[Draw] = 0;
		a[Maxdraw] = 0;
		if(m->bufp = strstr(m->buf, "kernel draw")){
			while(m->bufp > m->buf && m->bufp[-1] != '\n')
				m->bufp--;
			a[Draw] = strtoull(m->bufp, &m->bufp, 10);
			while(*m->bufp++ == '/')
				a[Maxdraw] = strtoull(m->bufp, &m->bufp, 10);
		}

		return 1;
	}

	a[Reclaim] = 0;
	a[Maxreclaim] = 0;
	a[Kern] = 0;
	a[Maxkern] = 0;
	a[Draw] = 0;
	a[Maxdraw] = 0;

	return readnums(m, 4, a, 0);
}

char*
shortname(char *s)
{
	char *p, *e;

	p = estrdup(s);
	e = strchr(p, '.');
	if(e)
		*e = 0;
	return p;
}

int
ilog10(uvlong j)
{
	int i;

	for(i = 0; j >= 10; i++)
		j /= 10;
	return i;
}

/* vgactl's gpubusy line: ns each GPU engine was busy (render, blitter, video if it has one) */
void
readgpu(Machine *m)
{
	if(loadbuf(m, &m->gpufd))
		while(m->bufp < m->ebufp){
			if(strncmp(m->bufp, "gpubusy ", 8) == 0){
				readnums(m, 3, m->gpu, 0);
				return;
			}
			readnums(m, 0, m->gpu, 0);
		}
}

/* rimport [flag] mach tree mtpt: 0 if it mounted */
static int
rimp(char *flag, char *mach, char *tree, char *mtpt)
{
	Waitmsg *w;
	int pid, r;

	pid = fork();
	switch(pid){
	case -1:
		sysfatal("fork: %r");
	case 0:
		close(2), open("/dev/null", OWRITE);	/* >[2] /dev/null */
		if(flag != nil)
			execl("/bin/rimport", "rimport", flag, mach, tree, mtpt, nil);
		else
			execl("/bin/rimport", "rimport", mach, tree, mtpt, nil);
		sysfatal("exec: %r");
	}
	while((w = wait()) != nil){
		if(w->pid == pid)
			break;
		free(w);
	}
	r = w == nil || w->msg[0] != '\0';
	free(w);
	return r;
}

void
initmach(Machine *m)
{
	int n, i, j, fd;
	uvlong a[MAXNUM];
	char *p, buf[256], dev[256];
	Dir *d;
	static char *batteries[] = {
		"dev/battery",
		"mnt/pm/battery",
		"mnt/apm/battery",
		"shr/usb/battery",
	};
	static char *cputemps[] = {
		"dev/cputemp",
		"mnt/pm/cputemp",
	};
	p = strchr(m->name, '!');
	if(p)
		p++;
	else
		p = m->name;
	if(strcmp(p, mysysname) == 0)
		strcpy(buf, "/");
	else{
		rfork(RFNAMEG);

		snprint(buf, sizeof buf, "/n/%s/", p);
		if(rimp(nil, m->name, "/", buf))
			exits("restart");	/* supervisor restarts */
		/*
		 * the remote's namespace has only #c in its /dev: its
		 * arch's (cputemp) and screen's (vgactl) devices after it
		 */
		snprint(dev, sizeof dev, "/n/%s/dev", p);
		rimp("-a", m->name, "#P", dev);
		rimp("-a", m->name, "#v", dev);
	}
	if(chdir(buf) < 0){
		checkhung();
		sysfatal("chdir: %r");
	}

	m->swapfd = eopen("dev/swap", OREAD);
	if(loadbuf(m, &m->swapfd) && readswap(m, a))
		memmove(m->devswap, a, sizeof m->devswap);

	m->statsfd = eopen("dev/sysstat", OREAD);
	if(loadbuf(m, &m->statsfd)){
		for(n=0; readnums(m, nelem(m->devsysstat), a, 0); n++)
			;
		m->nproc = n;
	}else
		m->nproc = 1;

	/* find all the ethernets */
	n = 0;
	if((fd = eopen("net/", OREAD)) >= 0){
		for(d = nil; (i = dirread(fd, &d)) > 0; free(d)){
			for(j=0; j<i; j++){
				if(strncmp(d[j].name, "ether", 5))
					continue;
				snprint(buf, sizeof buf, "net/%s/stats", d[j].name);
				if((m->etherfd[n] = eopen(buf, OREAD)) < 0)
					continue;
				if(++n >= nelem(m->etherfd))
					break;
			}
			if(n >= nelem(m->etherfd))
				break;
		}
		if(i < 0)
			checkhung();
		close(fd);
	}
	while(n < nelem(m->etherfd))
		m->etherfd[n++] = -1;

	for(i=0; i < nelem(batteries); i++){
		if((m->batteryfd = eopen(batteries[i], OREAD)) < 0)
			continue;
		if(loadbuf(m, &m->batteryfd) && readnums(m, 3, a, 0)){
			if(!readnums(m, 3, a+3, 0))
				memset(a+3, 0, 3*sizeof(*a));
			memmove(m->batterystats, a, sizeof(m->batterystats));
		}
		break;
	}
	for(i=0; i < nelem(cputemps); i++){
		if((m->tempfd = eopen(cputemps[i], OREAD)) < 0)
			continue;
		if(loadbuf(m, &m->tempfd))
			for(n=0; n < nelem(m->temp) && readnums(m, 2, a, 0); n++)
				m->temp[n] = a[0];
		break;
	}
	if((m->gpufd = eopen("dev/vgactl", OREAD)) >= 0)
		readgpu(m);
}

int
needswap(int init)
{
	return init | present[Mmem] | present[Mswap] | present[Mreclaim] | present[Mkern] | present[Mdraw];
}


int
needstat(int init)
{
	return init | present[Mcontext]  | present[Mfault] | present[Mintr] | present[Mload] | present[Midle] |
		present[Minintr] | present[Msyscall] | present[Mtlbmiss] | present[Mtlbpurge];
}


int
needether(int init)
{
	return init | present[Mether] | present[Metherin] | present[Metherout] | present[Methererr] | present[Metherovf];
}

int
needbattery(int init)
{
	static uint step = 0;

	if(++step*sleeptime >= batteryperiod){
		step = 0;
		return init | present[Mbattery];
	}

	return 0;
}

int
needtemp(int init)
{
	static uint step = 0;

	if(++step*sleeptime >= tempperiod){
		step = 0;
		return init | present[Mtemp];
	}

	return 0;
}

void
vadd(uvlong *a, uvlong *b, int n)
{
	int i;

	for(i=0; i<n; i++)
		a[i] += b[i];
}

void
readmach(Machine *m, int init)
{
	uvlong a[nelem(m->devsysstat)];
	int n;

	if(needswap(init) && loadbuf(m, &m->swapfd) && readswap(m, a))
		memmove(m->devswap, a, sizeof m->devswap);
	if(needstat(init) && loadbuf(m, &m->statsfd)){
		memmove(m->prevsysstat, m->devsysstat, sizeof m->devsysstat);
		memset(m->devsysstat, 0, sizeof m->devsysstat);
		for(n=0; n<m->nproc && readnums(m, nelem(m->devsysstat), a, 0); n++)
			vadd(m->devsysstat, a, nelem(m->devsysstat));
		if(init) memmove(m->prevsysstat, m->devsysstat, sizeof m->devsysstat);
	}
	if(needether(init)){
		memmove(m->prevetherstats, m->netetherstats, sizeof m->netetherstats);
		memset(m->netetherstats, 0, sizeof(m->netetherstats));
		for(n=0; n<nelem(m->etherfd) && m->etherfd[n] >= 0; n++){
			if(loadbuf(m, &m->etherfd[n]) && readnums(m, nelem(m->netetherstats), a, 1))
				vadd(m->netetherstats, a, nelem(m->netetherstats));
		}
		if(init) memmove(m->prevetherstats, m->netetherstats, sizeof m->netetherstats);
	}
	if(needbattery(init)){
		if(loadbuf(m, &m->batteryfd) && readnums(m, 3, a, 0)){
			if(!readnums(m, 3, a+3, 0))
				memset(a+3, 0, 3*sizeof(*a));
			memmove(m->batterystats, a, sizeof(m->batterystats));
		}
	}
	if((init | present[Mgpu]) && m->gpufd >= 0){
		memmove(m->prevgpu, m->gpu, sizeof m->gpu);
		readgpu(m);
		if(init)
			memmove(m->prevgpu, m->gpu, sizeof m->gpu);
	}
	if(needtemp(init) && loadbuf(m, &m->tempfd))
		for(n=0; n < nelem(m->temp) && readnums(m, 2, a, 0); n++)
			 m->temp[n] = a[0];
}

void
updatemach(Machine *m)
{
	uvlong v, vmax;
	Graph *g, *e;

	for(g = &graph[ngraph*(m-mach)], e = g+ngraph; g < e; g++){
		if(g->mach != m)
			continue;
		g->newvalue(m, &v, &vmax, 0);
		if(vmax == 0)
			vmax = 1;
		g->fullmax = vmax;
		vmax = roundvmax(vmax);
		g->update(g, v, vmax);
	}
}

void
memval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devswap[Mem];
	*vmax = m->devswap[Maxmem];
}

void
swapval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devswap[Swap];
	*vmax = m->devswap[Maxswap];
}

void
reclaimval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devswap[Reclaim];
	*vmax = m->devswap[Maxreclaim];
}

void
kernval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devswap[Kern];
	*vmax = m->devswap[Maxkern];
}

void
drawval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devswap[Draw];
	*vmax = m->devswap[Maxdraw];
}

void
contextval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = (m->devsysstat[Context]-m->prevsysstat[Context])&0xffffffff;
	*vmax = sleeptime*m->nproc;
	if(init)
		*vmax = sleeptime;
}

/*
 * bug: need to factor in HZ
 */
void
intrval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = (m->devsysstat[Interrupt]-m->prevsysstat[Interrupt])&0xffffffff;
	*vmax = sleeptime*m->nproc*10;
	if(init)
		*vmax = sleeptime*10;
}

void
syscallval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = (m->devsysstat[Syscall]-m->prevsysstat[Syscall])&0xffffffff;
	*vmax = sleeptime*m->nproc;
	if(init)
		*vmax = sleeptime;
}

void
faultval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = (m->devsysstat[Fault]-m->prevsysstat[Fault])&0xffffffff;
	*vmax = sleeptime*m->nproc;
	if(init)
		*vmax = sleeptime;
}

void
tlbmissval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = (m->devsysstat[TLBfault]-m->prevsysstat[TLBfault])&0xffffffff;
	*vmax = (sleeptime/1000)*10*m->nproc;
	if(init)
		*vmax = (sleeptime/1000)*10;
}

void
tlbpurgeval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = (m->devsysstat[TLBpurge]-m->prevsysstat[TLBpurge])&0xffffffff;
	*vmax = (sleeptime/1000)*10*m->nproc;
	if(init)
		*vmax = (sleeptime/1000)*10;
}

void
loadval(Machine *m, uvlong *v, uvlong *vmax, int init)
{
	*v = m->devsysstat[Load];
	*vmax = 1000*m->nproc;
	if(init)
		*vmax = 1000;
}

void
idleval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devsysstat[Idle];
	if(m->nproc) *v /= m->nproc;
	*vmax = 100;
}

void
inintrval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->devsysstat[InIntr];
	if(m->nproc) *v /= m->nproc;
	*vmax = 100;
}

void
etherval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->netetherstats[In]-m->prevetherstats[In] + m->netetherstats[Out]-m->prevetherstats[Out];
	*vmax = sleeptime;
}

void
etherinval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->netetherstats[In]-m->prevetherstats[In];
	*vmax = sleeptime;
}

void
etheroutval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*v = m->netetherstats[Out]-m->prevetherstats[Out];
	*vmax = sleeptime;
}

void
ethererrval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	int i;

	*v = 0;
	for(i=Err0; i<nelem(m->netetherstats); i++)
		*v += m->netetherstats[i]-m->prevetherstats[i];
	*vmax = (sleeptime/1000)*10;
}

void
etherovfval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	int i;

	*v = 0;
	for(i=Overflows; i<=Soverflows; i++)
		*v += m->netetherstats[i]-m->prevetherstats[i];
	*vmax = (sleeptime/1000)*10;
}

void
batteryval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	*vmax=m->batterystats[2] + m->batterystats[5];
	*v = m->batterystats[1] + m->batterystats[4];
}

/* the ns GPU engine i was busy since the last sample; a count that went back gives 0 */
uvlong
gpuns(Machine *m, int i)
{
	uvlong v, max;

	if(m->gpu[i] <= m->prevgpu[i])
		return 0;
	v = m->gpu[i] - m->prevgpu[i];
	max = sleeptime*1000000ULL;
	return v < max? v : max;
}

/* the GPU's busy time, of the sample's */
void
gpuval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	uvlong b;

	/* the busier engine: they draw at once, so a sum could pass 100% */
	*v = gpuns(m, 0);
	b = gpuns(m, 1);
	if(b > *v)
		*v = b;
	*vmax = sleeptime*1000000ULL;
}

void
tempval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	ulong l;

	*vmax = 100;
	l = m->temp[0];
	if(l == ~0 || l == 0)
		*v = 0;
	else
		*v = l;
}

void
usage(void)
{
	fprint(2, "usage: stats [-O] [-S scale] [-LY] [-%s] [machine...]\n", argchars);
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
		g->newvalue = newvaluefn[n];
		g->update = update1;	/* no other update functions yet */
		g->mach = &mach[i];
		g->colindex = nadd%Ncolor;
	}
	present[n] = 1;
	nadd++;
}

void
dropgraph(int which)
{
	Graph *ograph;
	int i, j, n;

	if(which > nelem(menu2str))
		abort();
	/* convert n to index in graph table */
	n = -1;
	for(i=0; i<ngraph; i++)
		if(strcmp(menu2str[which]+Opwid, graph[i].label) == 0){
			n = i;
			break;
		}
	if(n < 0)
		sysfatal("internal error can't drop graph");
	ograph = graph;
	graph = emalloc(nmach*(ngraph-1)*sizeof(Graph));
	for(i=0; i<nmach; i++){
		for(j=0; j<n; j++)
			graph[i*(ngraph-1)+j] = ograph[i*ngraph+j];
		free(ograph[i*ngraph+j].data);
		free(ograph[i*ngraph+j].video);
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
	mach = erealloc(mach, (nmach+1)*sizeof(Machine));
	memset(mach+nmach, 0, sizeof(Machine));
	mach[nmach].name = estrdup(name);
	mach[nmach].shortname = shortname(name);
	nmach++;
}

int
drawtitle(Machine *m)
{
	int j, n, l, x, y, dx;
	char buf[128];

	if(notitle)
		return labx;
	/* one machine: its name over the label column too, whole, from the left */
	x = labx;
	if(nmach == 1)
		x = screen->r.min.x;
	y = screen->r.min.y+Labspace+font->height+Labspace;
	dx = (screen->r.max.x-x)/nmach;
	x += (m-mach)*dx;
	draw(screen, Rect(x, screen->r.min.y, x+dx, y-1), display->theme[DBack], nil, ZP);
	j = dx/stringwidth(font, "0");
	n = m->nproc;
	if(n>1 && j>=1+3+(l = ilog10(n))){	/* first char of name + (n) */
		j -= 3+l;
		if(j <= 0)
			j = 1;
		snprint(buf, sizeof buf, "%.*s(%d)", j, m->shortname, n);
	}else if(n > 0){
		snprint(buf, sizeof buf, "%.*s", j, m->shortname);
	}else{
		snprint(buf, sizeof buf, "%.*s ⌛", j, m->shortname);
	}
	string(screen, Pt(x+Labspace, screen->r.min.y + Labspace), display->theme[DText], ZP, font, buf);
	return x;
}

/* a graph's name without its padding: its width */
int
labwidth(char *l, int one)
{
	char name[32], *e;
	int w;

	snprint(name, sizeof name, "%s", l);
	for(e = name+strlen(name); e > name && e[-1] == ' '; e--)
		e[-1] = 0;
	/* the value beside it, or under it, as wide as 100°C at most */
	w = stringwidth(font, "100°C");
	if(one)
		return stringwidth(font, name)+4+w;
	if(stringwidth(font, name) > w)
		w = stringwidth(font, name);
	return w;
}

/*
 * without the label column, in wid by ht: is there room over each
 * graph for its name and value, as wellset and labcell will lay
 * them out?
 */
int
bandsfit(int wid, int ht)
{
	int i, dx, dy, gap, fw;

	picklook(wid/nmach, ht/ngraph);
	gap = decor[look][0];
	fw = decor[look][2];
	dx = (wid-gap)/nmach - gap - 2*decor[look][1];
	dy = (ht-gap)/ngraph - gap - 2*fw;
	if(look == Lplain)
		dy--;	/* the line between graphs */
	if(2*dy < 5*font->height)
		return 0;
	/* a value of 100%: labwidth's 100°C is for a column of any names */
	dx += stringwidth(font, "°C") - stringwidth(font, "%");
	for(i=0; i<ngraph; i++)
		if(labwidth(graph[i].label, 1) > dx-4)
			return 0;
	return 1;
}

void
resize(void)
{
	int i, j, x, y, dx, dy, ondata, maxx, lw, w, gap, row, one;
	Graph *g;
	Rectangle area, machr, r;
	uvlong v, vmax;
	Image *win;

	win = wellsbegin();

	/*
	 * the label column, each name and its value, while the graphs
	 * beside it stay at least square; it goes after the frames
	 */
	x = screen->r.min.x;
	y = screen->r.min.y + Labspace+font->height+Labspace;
	dy = (screen->r.max.y - y)/ngraph;
	/*
	 * long and low: the graphs side by side, each at least square,
	 * the machine's name left out for the graphs' own names
	 */
	row = ngraph > 1 && Dx(screen->r)/nmach/ngraph >= Dy(screen->r);
	notitle = row;
	if(row){
		y = screen->r.min.y;
		dy = screen->r.max.y - y;
	}
	/* too low for the value under the name: beside it */
	one = dy < 2*font->height+decor[Lwell][0];
	lw = 0;
	for(i=0; i<ngraph; i++)
		if((w = labwidth(graph[i].label, one)) > lw)
			lw = w;
	lw += 2*Labspace+2;
	if(row || (Dx(screen->r)-lw)/nmach < dy || dy < font->height+2)
		lw = 0;
	maxx = screen->r.max.x;
	if(ylabels)
		maxx = drawlabels(maxx);

	/*
	 * more machines than one: the column could carry only the first
	 * one's values, so each graph its own name and value in a band
	 * over it, if they all have room for one
	 */
	if(lw > 0 && nmach > 1 && bandsfit(maxx-x, screen->r.max.y-y))
		lw = 0;
	labx = x+lw;

	dx = (maxx - labx)/nmach;
	if(row)
		dx /= ngraph;
	picklook(dx, dy);
	gap = decor[look][0];

	/* machines' names over their graphs */
	for(i=0; i<nmach; i++)
		drawtitle(mach+i);

	area = Rect(labx, y, maxx, screen->r.max.y);
	area = insetrect(area, gap/2);
	for(i=0; i<nmach; i++){
		machr = split(area, nmach, i, 1);
		if(look == Lplain && i > 0)
			draw(screen, Rect(machr.min.x-1, machr.min.y, machr.min.x, machr.max.y), display->theme[DBorder], nil, ZP);
		for(j=0; j<ngraph; j++){
			g = &graph[i*ngraph+j];
			wellset(g, split(machr, ngraph, j, row), row, j == ngraph-1);
			if(look == Lplain && i == nmach-1)
				g->r.max.x = maxx;
			/* allocate data */
			ondata = g->ndata;
			g->ndata = Dx(g->r)+1;
			g->data = erealloc(g->data, g->ndata*sizeof(ulong));
			if(g->ndata > ondata)
				memset(g->data+ondata, 0, (g->ndata-ondata)*sizeof(ulong));
			if(g->newvalue == gpuval){
				g->video = erealloc(g->video, g->ndata*sizeof(g->video[0]));
				if(g->ndata > ondata)
					memset(g->video+ondata, 0, (g->ndata-ondata)*sizeof(g->video[0]));
			}
			labcell(g, lw > 0, lw > 0 && i == 0? Rect(x, g->well.min.y, labx-1, g->well.max.y) : ZR);
			wellframe(g);
			g->overflow = 0;
			r = g->r;
			r.max.y = r.min.y+font->height;
			r.max.x = r.min.x+stringwidth(font, "999999999999");
			if(g->overtmp == nil || !eqrect(g->overtmp->r, r)){
				freeimage(g->overtmp);
				g->overtmp = nil;
				if(r.max.x <= g->r.max.x && r.max.y <= g->r.max.y)
					g->overtmp = allocimage(display, r, screen->chan, 0, -1);
			}
			g->newvalue(g->mach, &v, &vmax, 0);
			if(vmax == 0)
				vmax = 1;
			if(g->hiwater > vmax)
				vmax = g->hiwater;
			vmax = roundvmax(vmax);
			redraw(g, vmax);
		}
	}

	wellsend(win);
}

int
machproc(Machine *m, int delay)
{
	int pid;

	m->nproc = 0;
	if((pid = rfork(RFPROC|RFMEM|RFFDG)) == 0){
		procsetname("%s", m->shortname);
		if(delay){
			lockdisplay(display);
			drawtitle(m);
			flushimage(display, 1);
			unlockdisplay(display);
			sleep(delay);
		}
		initmach(m);
		readmach(m, 1);
		lockdisplay(display);
		drawtitle(m);
		for(;;) {
			parity = pid++ & 1;
			updatemach(m);
			flushimage(display, 1);
			unlockdisplay(display);

			sleep(sleeptime);

			readmach(m, 0);
			lockdisplay(display);
		}
	}
	if(pid < 0)
		sysfatal("rfork: %r");
	return pid;
}

void
eresized(int new)
{
	lockdisplay(display);
	if(new && getwindow(display, Refnone) < 0)
		sysfatal("can't reattach to window: %r");
	resize();
	unlockdisplay(display);
}

void
main(int argc, char *argv[])
{
	Event e;
	Waitmsg *w;
	Machine *m;
	int i, j;
	double secs;
	char args[100];
	int nargs;

	quotefmtinstall();

	mysysname = getenv("sysname");
	if(mysysname == nil){
		fprint(2, "stats: can't find $sysname: %r\n");
		exits("sysname");
	}

	nargs = 0;
	ARGBEGIN{
	case 'T':
		secs = atof(EARGF(usage()));
		if(secs > 0)
			sleeptime = 1000*secs;
		break;
	case 'S':
		scale = atof(EARGF(usage()));
		if(scale <= 0)
			usage();
		break;
	case 'L':
		logscale++;
		break;
	case 'Y':
		ylabels++;
		break;
	case 'O':
		break;
	default:
		if(nargs>=sizeof args || strchr(argchars, ARGC())==nil)
			usage();
		args[nargs++] = ARGC();
	}ARGEND

	if(argc == 0){
		addmachine(mysysname);
	}else{
		for(i=0; i<argc; i++)
			addmachine(argv[i]);
	}

	for(i=0; i<nargs; i++)
	switch(args[i]){
	default:
		fprint(2, "stats: internal error: unknown arg %c\n", args[i]);
		usage();
	case 'b':
		addgraph(Mbattery);
		break;
	case 'c':
		addgraph(Mcontext);
		break;
	case 'e':
		addgraph(Mether);
		break;
	case 'E':
		addgraph(Metherin);
		addgraph(Metherout);
		break;
	case 'f':
		addgraph(Mfault);
		break;
	case 'g':
		addgraph(Mgpu);
		break;
	case 'i':
		addgraph(Mintr);
		break;
	case 'I':
		addgraph(Mload);
		addgraph(Midle);
		addgraph(Minintr);
		break;
	case 'l':
		addgraph(Mload);
		break;
	case 'm':
		addgraph(Mmem);
		break;
	case 'n':
		addgraph(Metherin);
		addgraph(Metherout);
		addgraph(Methererr);
		addgraph(Metherovf);
		break;
	case 'p':
		addgraph(Mtlbpurge);
		break;
	case 'r':
		addgraph(Mreclaim);
		break;
	case 's':
		addgraph(Msyscall);
		break;
	case 't':
		addgraph(Mtlbmiss);
		addgraph(Mtlbpurge);
		break;
	case 'w':
		addgraph(Mswap);
		break;
	case 'k':
		addgraph(Mkern);
		break;
	case 'd':
		addgraph(Mdraw);
		break;
	case 'z':
		addgraph(Mtemp);
		break;
	}

	if(ngraph == 0)
		addgraph(Mload);

	for(i=0; i<nmach; i++){
		for(j=0; j<ngraph; j++)
			graph[i*ngraph+j].mach = &mach[i];
	}

	if(initdraw(nil, nil, "stats") < 0)
		sysfatal("initdraw: %r");
	colinit();
	einit(Emouse|Ekeyboard);
	resize();
	unlockdisplay(display);

	switch(j = rfork(RFPROC|RFMEM|RFNOTEG)){
	case -1:
		sysfatal("fork: %r");
	case 0:
		procsetname("supervisor");
		for(m = mach; m < mach+nmach; m++)
			m->pid = machproc(m, 0);
		while((w = wait()) != nil){
			/* replace child labourer like it's the 1830s */
			for(m = mach; m < mach+nmach; m++)
				if(m->pid == w->pid){
					if(strstr(w->msg, "restart") != nil)
						m->pid = machproc(m, 5000);
					else
						m->pid = 0;
					break;
				}
			free(w);
		}
		sysfatal("no children left");
	}
	superpid = j;
	atexit(killall);

	for(;;)
		switch(eread(Emouse|Ekeyboard, &e)){
		case Emouse:
			if(e.mouse.buttons == 4){
				lockdisplay(display);
				for(i=0; i<Nmenu2; i++)
					if(present[i])
						memmove(menu2str[i], "drop ", Opwid);
					else
						memmove(menu2str[i], "add  ", Opwid);
				i = emenuhit(3, &e.mouse, &menu2);
				if(i >= 0){
					if(!present[i])
						addgraph(i);
					else if(ngraph > 1)
						dropgraph(i);
					resize();
				}
				unlockdisplay(display);
			}
			break;
		case Ekeyboard:
			if(e.kbdc==Kdel || e.kbdc=='q')
				exits(nil);
			break;
		}
}
