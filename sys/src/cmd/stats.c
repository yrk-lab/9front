#include <u.h>
#include <libc.h>
#include <ctype.h>
#include <draw.h>
#include <event.h>
#include <keyboard.h>

#define	MAXNUM	10	/* maximum number of numbers on data line */

typedef struct Graph	Graph;
typedef struct Machine	Machine;

struct Graph
{
	int		colindex;
	Rectangle	r;
	int		*data;
	int		ndata;
	char		*label;
	void		(*newvalue)(Machine*, uvlong*, uvlong*, int);
	void		(*update)(Graph*, uvlong, uvlong);
	Machine		*mach;
	int		overflow;
	Image		*overtmp;
	uvlong		hiwater;
	Rectangle	well;		/* its frame round r, or r */
	Rectangle	lab;		/* its name and value left of it, or empty */
	Image		*fade;		/* the fill, a column of r's height */
	int		fadeht;		/* the height fade was made for */
	int		fadegen;	/* and the theme */
	int		ir;		/* r's corners' radius */
	int		*inset;		/* rows cut off a corner's columns, ir of them */
	int		mark;		/* its name a watermark in r */
	int		band;		/* lab a band over r in the well, not a column */
	uvlong		last, lastmax;	/* the newest value, for its label */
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
	uvlong		gpu[2];		/* ns the GPU's render engine and blitter were busy */
	uvlong		prevgpu[2];

	/* big enough to hold /dev/sysstat even with many processors */
	char		buf[8*1024];
	char		*bufp;
	char		*ebufp;
};

enum
{
	Ncolor		= 6,
	Ysqueeze	= 2,	/* vertical squeezing of label text */
	Labspace	= 2,	/* room around label */
	Dot		= 2,	/* height of dot */
	Opwid		= 5,	/* strlen("add  ") or strlen("drop ") */
	Nlab		= 3,	/* max number of labels on y axis */
	Lablen		= 16,	/* max length of label */
	Lx		= 4,	/* label tick length */
};

/*
 * the look: each graph in a well, a frame round as the window
 * system's chips; smaller, the frame thinner and squarer, then gone
 * for a line between graphs.  decor[l] is a look's gap round a well,
 * its corners' radius and its frame's width.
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

Image	*cols[Ncolor][3];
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
mkcol(int i, int c0, int c1, int c2)
{
	cols[i][0] = thememix(display, pale(c0), DBack, DTint);
	cols[i][1] = thememix(display, c1, DBack, DBlend);
	cols[i][2] = thememix(display, c2, DBack, DBlend);
	hue[i][0] = c1;
	hue[i][1] = pale(c0);
	hueline[i] = nil;	/* made by looks() from c1 and c2 */
	hue[i][0] |= 0xFF;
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

ulong	tcol[Nthemerole];	/* the theme's colours as last read, 0 not yet */
int	themegen;		/* counts the theme's changes */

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
	/* the frame's outline, top DOutline to bottom DOutlinelo, made per height in wellframe */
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
 * a sample's column at x: the well, the quarter lines, the fill
 * from the bottom up to the value fading down, its top the line
 */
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
 * a sample's column at x over the well: stats' line, the last value
 * to this one, the fill under it fading down
 */
void
drawdatum(Graph *g, int x, uvlong prev, uvlong v, uvlong vmax)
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
}

/*
 * the font g's watermark fits in, padding round it: the font, a
 * smaller one, or nil, the name then left out, never cut
 */
Font*
markfont(Graph *g, char *name)
{
	static Font *small;
	static int tried;
	char *s, *e, buf[128];

	if(stringwidth(font, name)+8 <= Dx(g->r) && font->height+2 <= Dy(g->r))
		return font;
	if(!tried){
		tried = 1;
		/* the font's name with its size halved: .../12a/... or ...12.font */
		snprint(buf, sizeof buf, "%s", font->name);
		for(s = buf+strlen(buf); s > buf && !isdigit(s[-1]); s--)
			;
		for(e = s; s > buf && isdigit(s[-1]); s--)
			;
		if(s < e && atoi(s) >= 12){
			snprint(buf+(s-buf), sizeof buf-(s-buf), "%d%s", atoi(s)*2/3, font->name+(e-buf));
			small = openfont(display, buf);
		}
	}
	if(small != nil && stringwidth(small, name)+8 <= Dx(g->r) && small->height+2 <= Dy(g->r))
		return small;
	return nil;
}

/* the bold of the font, if fontsrv has it */
Font*
boldfont(void)
{
	static Font *f;
	static int tried;
	char *s, *p;

	if(tried)
		return f != nil? f : font;
	tried = 1;
	if(font->name != nil && (p = strstr(font->name, "/GoRegular/")) != nil){
		s = smprint("%.*s/GoBold/%s", (int)(p-font->name), font->name, p+11);
		if(s != nil)
			f = openfont(display, s);
		free(s);
	}
	return f != nil? f : font;
}

/* g's newest value in its own unit */
void
valstr(Graph *g, char *buf, int n)
{
	if(g->newvalue == tempval)
		snprint(buf, n, "%llud°C", g->last);
	else if(g->lastmax > 0)
		snprint(buf, n, "%llud%%", g->last*100/g->lastmax);
	else
		snprint(buf, n, "%llud", g->last);
}

/*
 * a name and a value in r: the value under the name if there is
 * room, else beside it at r's right, if it fits
 */
void
nameval(Rectangle r, Font *nf, char *name, char *val)
{
	int x;

	string(screen, r.min, display->theme[DText], ZP, nf, name);
	if(Dy(r) >= 2*font->height){
		string(screen, Pt(r.min.x, r.min.y+font->height), display->theme[DTextdim], ZP, font, val);
		return;
	}
	x = r.max.x-stringwidth(font, val);
	if(x >= r.min.x+stringwidth(nf, name)+4)
		string(screen, Pt(x, r.min.y), display->theme[DTextdim], ZP, font, val);
}

/*
 * g's name and value in the label column or in a band over the
 * graph; or the name alone in the well
 */
void
drawlab(Graph *g)
{
	char buf[32], name[32], *e;
	Rectangle r;
	Point p;
	Font *f;

	snprint(name, sizeof name, "%s", g->label);
	for(e = name+strlen(name); e > name && e[-1] == ' '; e--)
		e[-1] = 0;
	if(g->mark){
		f = markfont(g, name);
		if(f == nil)
			return;
		p.x = (g->r.min.x+g->r.max.x-stringwidth(f, name))/2;
		p.y = (g->r.min.y+g->r.max.y-f->height)/2;
		string(screen, p, faint, ZP, f, name);
		return;
	}
	r = g->lab;
	if(Dx(r) <= 0)
		return;
	valstr(g, buf, sizeof buf);
	if(g->band){
		draw(screen, r, wellbg, nil, ZP);
		nameval(Rect(r.min.x+2, r.min.y+2, r.max.x-2, r.min.y+2+font->height), boldfont(), name, buf);
		return;
	}
	draw(screen, r, display->theme[DBack], nil, ZP);
	nameval(Rect(r.min.x+Labspace, r.min.y, r.max.x-Labspace, r.max.y), font, name, buf);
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

	if(!dy>Nlab*(font->height+1))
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
	int i, c;

	c = g->colindex;
	USED(c);
	/* the well whole, then the columns over it */
	rfill(screen, g->r, g->ir, wellbg, ZP);
	if(Dy(g->r) >= 16)
		for(i=1; i<4; i++){
			c = g->r.max.y - Dy(g->r)*i/4;
			draw(screen, Rect(g->r.min.x+g->ir, c, g->r.max.x-g->ir, c+1), grid, nil, ZP);
		}
	for(i=1; i<Dx(g->r); i++)
		drawdatum(g, g->r.max.x-i, g->data[i-1], g->data[i], vmax);
	drawdatum(g, g->r.min.x, g->data[i], g->data[i], vmax);
	g->overflow = 0;
	drawlab(g);
}

void
update1(Graph *g, uvlong v, uvlong vmax)
{
	char buf[48];
	int overflow, x, k;
	Rectangle r;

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
	g->overflow = 0;
	drawlab(g);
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

/* vgactl's gpubusy line: ns each GPU engine drew (render, blitter) */
void
readgpu(Machine *m)
{
	if(loadbuf(m, &m->gpufd))
		while(m->bufp < m->ebufp){
			if(strncmp(m->bufp, "gpubusy ", 8) == 0){
				readnums(m, 2, m->gpu, 0);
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

/* the GPU's busy time, of the sample's */
void
gpuval(Machine *m, uvlong *v, uvlong *vmax, int)
{
	uvlong b;

	/*
	 * the busier engine: they draw at once, so a sum could pass 100%;
	 * a count that went back gives 0, not a wrapped huge value
	 */
	*v = 0;
	if(m->gpu[0] > m->prevgpu[0])
		*v = m->gpu[0] - m->prevgpu[0];
	b = 0;
	if(m->gpu[1] > m->prevgpu[1])
		b = m->gpu[1] - m->prevgpu[1];
	if(b > *v)
		*v = b;
	*vmax = sleeptime*1000000ULL;
	if(*v > *vmax)
		*v = *vmax;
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
		return;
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
 * where g's name and value go, the same in a row or a column: in
 * the label column, at lab, if there is one (col); else in a band
 * over the graph, if it is high enough; else the name alone in the
 * well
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
	int i, j, k, x, y, dx, dy, ondata, maxx, lw, w, gap, rad, fw, row, one;
	Graph *g;
	Rectangle area, machr, slot, r;
	uvlong v, vmax;
	Image *win, *off;

	looks();
	/*
	 * drawn off the screen and put up at once: the window system
	 * may show the window at any time, and the wells' frames are
	 * filled dark before their insides light
	 */
	win = screen;
	off = allocimage(display, screen->r, screen->chan, 0, DNofill);
	if(off != nil)
		screen = off;
	draw(screen, screen->r, display->theme[DBack], nil, ZP);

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
	labx = x+lw;

	maxx = screen->r.max.x;
	if(ylabels)
		maxx = drawlabels(maxx);

	/* the look the graphs' size allows: frames no more than a quarter */
	dx = (maxx - labx)/nmach;
	if(row)
		dx /= ngraph;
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
			slot = split(machr, ngraph, j, row);
			if(look == Lplain){
				/* a line between plain graphs */
				g->well = slot;
				if(j < ngraph-1 && row)
					g->well.max.x--;
				else if(j < ngraph-1)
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
			if(look == Lplain && i == nmach-1)
				g->r.max.x = maxx;
			/* allocate data */
			ondata = g->ndata;
			g->ndata = Dx(g->r)+1;
			g->data = erealloc(g->data, g->ndata*sizeof(ulong));
			if(g->ndata > ondata)
				memset(g->data+ondata, 0, (g->ndata-ondata)*sizeof(ulong));
			labcell(g, lw > 0, lw > 0 && i == 0? Rect(x, g->well.min.y, labx-1, g->well.max.y) : ZR);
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

	if(off != nil){
		screen = win;
		draw(screen, screen->r, off, nil, screen->r.min);
		freeimage(off);
	}
	flushimage(display, 1);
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
