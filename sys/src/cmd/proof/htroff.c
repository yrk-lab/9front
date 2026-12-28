#include	<u.h>
#include	<libc.h>
#include	<draw.h>
#include	<cursor.h>
#include	<event.h>
#include	<bio.h>
#include	"proof.h"

int	res = 720;
int	hpos;
int	vpos;
double	DIV = 1;
double	ppi;
double	mag = DEFMAG;

Point offset;
Point xyoffset;

Rectangle	view[MAXVIEW];
int	nview = 1;

typedef struct Page Page;
struct Page
{
	int	num;
	long	start;	/* of its input, after the number */
	long	end;
};

Page	*pages;
int	npages;
int	current;	/* the page in the last view */

int	curfont, cursize;

static char	*input;
static char	*inp;	/* next character of the page */
static char	*ine;	/* its end */

static void	drawpage(int);
static void	view_setup(int);
static void	clearview(Rectangle);
static void	spline(Image *, int, Point *);
static void	wiggly(int);
static void	devcntrl(void);
static void	eatline(void);
static int	getn(void);
static void	getstr(char *);
static void	getline(char *, int);

#define Do screen->r.min
#define Dc screen->r.max

static int
getc(void)
{
	if(inp == ine)
		return Beof;
	return (uchar)*inp++;
}

static void
ungetc(void)
{
	inp--;
}

static int
getrune(void)
{
	Rune r;

	if(inp == ine)
		return Beof;
	inp += chartorune(&r, inp);
	return r;
}

/*
 * Read all of the input and find its pages, each of which sets all it
 * needs but the resolution.  A page has troff's number, or the next
 * after the last if that isn't higher, as when several documents
 * follow one another, each from page 1.
 */
void
readinput(int fd)
{
	long n, len, size;
	int num;
	char *p, *e;
	Page *g;

	len = 0;
	size = 0;
	do{
		if(size-len < IOUNIT){
			size = 2*size + 2*IOUNIT;
			input = realloc(input, size);
			if(input == nil)
				sysfatal("out of memory");
		}
		n = read(fd, input+len, size-len-2);
		if(n < 0)
			sysfatal("read: %r");
		len += n;
	}while(n > 0);
	input[len++] = '\n';
	input[len] = '\0';

	g = nil;
	for(p = input; p < input+len; p = e+1){
		e = memchr(p, '\n', input+len-p);
		if(*p == 'p'){
			if(g != nil && g->end == 0)
				g->end = p-input;
			num = atoi(p+1);
			if(g != nil && num <= g->num)
				num = g->num+1;
			if(npages%64 == 0){
				pages = realloc(pages, (npages+64)*sizeof(Page));
				if(pages == nil)
					sysfatal("out of memory");
			}
			g = &pages[npages++];
			g->num = num;
			g->start = e-input;
			g->end = 0;
		}else if(strncmp(p, "x T", 3) == 0){	/* another document */
			if(g != nil && g->end == 0)
				g->end = p-input;
		}else if(strncmp(p, "x res ", 6) == 0)
			res = atoi(p+6);
		else if(strncmp(p, "x X InlinePicture ", 18) == 0)
			e += inlinepicture(p, e+1, input+len-(e+1));
	}
	if(g != nil && g->end == 0)
		g->end = len;
}

static void
view_setup(int n)
{
	int i, j, v, dx, dy, r, c;

	switch (n) {
	case 1: r = 1; c = 1; break;
	case 2: r = 1; c = 2; break;
	case 3: r = 1; c = 3; break;
	case 4: r = 2; c = 2; break;
	case 5: case 6: r = 2; c = 3; break;
	case 7: case 8: case 9: r = 3; c = 3; break;
	default: r = (n+2)/3; c = 3; break; /* finking out */
	}
	dx = (Dc.x - Do.x) / c;
	dy = (Dc.y - Do.y) / r;
	v = 0;
	for (i = 0; i < r && v < n; i++)
		for (j = 0; j < c && v < n; j++) {
			view[v] = screen->r;
			view[v].min.x = Do.x + j * dx;
			view[v].max.x = Do.x + (j+1) * dx;
			view[v].min.y = Do.y + i * dy;
			view[v].max.y = Do.y + (i+1) * dy;
			v++;
		}
}

/* blank, but for the outline of the paper: letter size, as page(1) has it */
static void
clearview(Rectangle r)
{
	static Image *grey;
	Rectangle paper;

	if(grey == nil && (grey = allocimage(display, Rect(0,0,1,1), screen->chan, 1, 0x999999FF)) == nil)
		drawerror(display, "can't allocate image");
	draw(screen, r, display->white, nil, r.min);
	paper = rectaddpt(Rpt(ZP, papersize()), addpt(offset, xyoffset));
	border(screen, paper, 1, grey, ZP);
}

Point
scale(Point p)
{
	p.x = p.x/DIV;
	p.y = p.y/DIV;
	return addpt(xyoffset, addpt(offset,p));
}

/* draw what view i has in r */
static void
drawview(int i, Rectangle r)
{
	int page;

	if(Dx(r) <= 0 || Dy(r) <= 0)
		return;
	replclipr(screen, 0, r);
	offset = view[i].min;
	page = current - (nview-1) + i;
	if(page < 0)
		draw(screen, r, display->white, nil, ZP);
	else{
		clearview(r);
		drawpage(page);
	}
	replclipr(screen, 0, screen->r);
}

void
redraw(void)
{
	int i;

	view_setup(nview);
	if(nview > 1)
		draw(screen, screen->r, display->white, nil, ZP);
	for(i = 0; i < nview; i++)
		drawview(i, view[i]);
	flushimage(display, 1);
}

void
showpage(int n)
{
	if(n < 0 || n >= npages)
		return;
	current = n;
	redraw();
}

/* the page numbered n, or the end nearer to it */
void
gotopage(int n)
{
	int i;

	for(i = 0; i < npages-1; i++)
		if(pages[i].num >= n)
			break;
	showpage(i);
}

/* for a menu of the pages */
char*
pagename(int i)
{
	static char buf[16];

	if(i < 0 || i >= npages)
		return nil;
	snprint(buf, sizeof buf, "%d", pages[i].num);
	return buf;
}

/* the size of the paper and of a view */
Point
papersize(void)
{
	return Pt(8.5*ppi, 11*ppi);
}

Point
viewsize(void)
{
	return subpt(view[0].max, view[0].min);
}

/*
 * set the magnification, keeping what is at p, a point in a view;
 * at 1 an inch of paper is an inch of the screen
 */
void
setmag(double m, Point p)
{
	double old;

	if(m < MINMAG)
		m = MINMAG;
	if(m > MAXMAG)
		m = MAXMAG;
	mag = m;
	old = ppi;
	ppi = mag * display->dpi;
	DIV = res/ppi;
	if(old == ppi)
		return;
	if(old != 0){
		xyoffset.x = p.x + (xyoffset.x - p.x)*ppi/old;
		xyoffset.y = p.y + (xyoffset.y - p.y)*ppi/old;
	}
	allfree();	/* zap fonts */
	freepictures();
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0)
		drawerror(display, "can't reattach to window");
	setmag(mag, ZP);	/* the monitor may be another */
	redraw();
}

/* move the pages by d: copy what stays in view and draw the rest */
void
movepage(Point d)
{
	int i;
	Rectangle v, r;

	if(eqpt(d, ZP))
		return;
	xyoffset = addpt(xyoffset, d);
	for(i = 0; i < nview; i++){
		v = view[i];
		r = rectaddpt(v, d);
		if(rectclip(&r, v))
			draw(screen, r, screen, nil, subpt(r.min, d));
		else
			r = Rpt(v.min, v.min);
		drawview(i, Rect(v.min.x, v.min.y, v.max.x, r.min.y));
		drawview(i, Rect(v.min.x, r.max.y, v.max.x, v.max.y));
		drawview(i, Rect(v.min.x, r.min.y, r.min.x, r.max.y));
		drawview(i, Rect(r.max.x, r.min.y, v.max.x, r.max.y));
	}
	flushimage(display, 1);
}

static void
drawpage(int page)
{
	int c, i, a, alpha, phi;
	int m, n;
	Rune r[32], t;
	Point p,q,qq;

	inp = input + pages[page].start;
	ine = input + pages[page].end;
	hpos = vpos = 0;
	for(;;)
	{
		c = getc();
		switch (c)
		{
		case Beof:	/* end of the page */
			return;
		case '\n':	/* when input is text */
		case ' ':
		case 0:		/* occasional noise creeps in */
			break;
		case '0': case '1': case '2': case '3': case '4':
		case '5': case '6': case '7': case '8': case '9':
			/* two motion digits plus a character */
			hpos += (c-'0')*10 + getc()-'0';

		/* FALLS THROUGH */
		case 'c':	/* single ascii character */
			r[0] = getrune();
			r[1] = 0;
			dochar(r);
			break;

		case 'C':
			for(i=0; ; i++){
				t = getrune();
				if(isspace(t))
					break;
				r[i] = t;
			}
			r[i] = 0;
			dochar(r);
			break;

		case 'N':
			r[0] = getn();
			r[1] = 0;
			dochar(r);
			break;

		case 'D':	/* draw function */
			switch (getc())
			{
			case 'l':	/* draw a line */
				n = getn();
				m = getn();
				p = Pt(hpos,vpos);
				q = addpt(p, Pt(n,m));
				hpos += n;
				vpos += m;
				line(screen, scale(p), scale(q), 0, 0, 0, display->black, ZP);
				break;
			case 'c':	/* circle */
				/*nop*/
				m = getn()/2;
				p = Pt(hpos+m,vpos);
				hpos += 2*m;
				ellipse(screen, scale(p), m/DIV, m/DIV, 0, display->black, ZP);
				/* p=currentpt; p.x+=dmap(m/2);circle bp,p,a,ONES,Mode*/
				break;
			case 'e':	/* ellipse */
				/*nop*/
				m = getn()/2;
				n = getn()/2;
				p = Pt(hpos+m,vpos);
				hpos += 2*m;
				ellipse(screen, scale(p), m/DIV, n/DIV, 0, display->black, ZP);
				break;
			case 'a':	/* arc */
				p = scale(Pt(hpos,vpos));
				n = getn();
				m = getn();
				hpos += n;
				vpos += m;
				q = scale(Pt(hpos,vpos));
				n = getn();
				m = getn();
				hpos += n;
				vpos += m;
				qq = scale(Pt(hpos,vpos));
				/*
				  * tricky: convert from 3-point clockwise to
				  * center, angle1, delta-angle counterclockwise.
				 */
				a = hypot(qq.x-q.x, qq.y-q.y);
				phi = atan2(q.y-p.y, p.x-q.x)*180./PI;
				alpha = atan2(q.y-qq.y, qq.x-q.x)*180./PI - phi;
				if(alpha < 0)
					alpha += 360;
				arc(screen, q, a, a, 0, display->black, ZP, phi, alpha);
				break;
			case '~':	/* wiggly line */
				wiggly(0);
				break;
			default:
				break;
			}
			eatline();
			break;
		case 's':
			n = getn();	/* ignore fractional sizes */
			if (cursize == n)
				break;
			cursize = n;
			if (cursize >= NFONT)
				cursize = NFONT-1;
			break;
		case 'f':
			curfont = getn();
			break;
		case 'H':	/* absolute horizontal motion */
			hpos = getn();
			break;
		case 'h':	/* relative horizontal motion */
			hpos += getn();
			break;
		case 'w':	/* word space */
			break;
		case 'V':
			vpos = getn();
			break;
		case 'v':
			vpos += getn();
			break;
		case '#':	/* comment */
		case 'n':	/* end of line */
			eatline();
			break;
		case 'x':	/* device control */
			devcntrl();
			break;
		default:
			fprint(2, "unknown input character %o %c at offset %ld\n", c, c, (long)(inp-input));
			exits("bad char");
		}
	}
}

static void
spline(Image *b, int n, Point *pp)
{
	long w, t1, t2, t3, fac=1000; 
	int i, j, steps=10; 
	Point p, q;

	for (i = n; i > 0; i--)
		pp[i] = pp[i-1];
	pp[n+1] = pp[n];
	n += 2;
	p = pp[0];
	for(i = 0; i < n-2; i++)
	{
		for(j = 0; j < steps; j++)
		{
			w = fac * j / steps;
			t1 = w * w / (2 * fac);
			w = w - fac/2;
			t2 = 3*fac/4 - w * w / fac;
			w = w - fac/2;
			t3 = w * w / (2*fac);
			q.x = (t1*pp[i+2].x + t2*pp[i+1].x + 
				t3*pp[i].x + fac/2) / fac;
			q.y = (t1*pp[i+2].y + t2*pp[i+1].y + 
				t3*pp[i].y + fac/2) / fac;
			line(b, p, q, 0, 0, 0, display->black, ZP);
			p = q;
		}
	}
}

static void
wiggly(int skip)
{
	Point p[300];
	int c,i,n;
	for (n = 1; (c = getc()) != '\n' && c>=0; n++) {
		ungetc();
		p[n].x = getn();
		p[n].y = getn();
	}
	p[0] = Pt(hpos, vpos);
	for (i = 1; i < n; i++)
		p[i] = addpt(p[i],p[i-1]);
	hpos = p[n-1].x;
	vpos = p[n-1].y;
	for (i = 0; i < n; i++)
		p[i] = scale(p[i]);
	if (!skip)
		spline(screen,n,p);
}

static void
devcntrl(void)	/* interpret device control functions */
{
        char str[80], line[256], *p;
	int n;

	getstr(str);
	switch (str[0]) {	/* crude for now */
	case 'i':	/* initialize */
		break;
	case 'T':	/* device name */
		getstr(devname);
		break;
	case 't':	/* trailer */
		break;
	case 'p':	/* pause -- can restart */
		break;
	case 's':	/* stop */
		break;
	case 'r':	/* resolution assumed when prepared */
		res=getn();
		DIV = res/ppi;
		break;
	case 'f':	/* font used */
		n = getn();
		getstr(str);
		loadfontname(n, str);
		break;
	/* these don't belong here... */
	case 'H':	/* char height */
		break;
	case 'S':	/* slant */
		break;
	case 'X':
		getline(line, sizeof line);
		if(strncmp(line, "PI:", 3) == 0)
			picture(line);
		if(strncmp(line, "InlinePicture ", 14) == 0){	/* readinput has it */
			eatline();
			p = strrchr(line, ' ');
			n = atoi(p);
			inp += n < ine-inp ? n : ine-inp;
			return;
		}
		break;
	}
	eatline();
}

int
isspace(int c)
{
	return c==' ' || c=='\t' || c=='\n';
}

static void
getstr(char *is)
{
	uchar *s = (uchar *) is;

	for (*s = getc(); isspace(*s); *s = getc())
		;
	for (; !isspace(*s); *++s = getc())
		;
	ungetc();
	*s = 0;
}

/* what is left of the line, but for its newline */
static void
getline(char *s, int max)
{
	int c, n;

	while((c = getc()) == ' ')
		;
	for(n = 0; c != '\n' && c >= 0; c = getc())
		if(n < max-1)
			s[n++] = c;
	s[n] = '\0';
	ungetc();
}

static void
eatline(void)
{
	int c;

	while ((c=getc()) != '\n' && c >= 0)
		;
}

static int
getn(void)
{
	int n, c, sign;

	while (c = getc())
		if (!isspace(c))
			break;
	if(c == '-'){
		sign = -1;
		c = getc();
	}else
		sign = 1;
	for (n = 0; '0'<=c && c<='9'; c = getc())
		n = n*10 + c - '0';
	while (c == ' ')
		c = getc();
	ungetc();
	return(n*sign);
}
