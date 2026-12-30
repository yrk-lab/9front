/*
 * A Diagram as pic(1) input, as box characters for nroff, and as SVG.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <draw.h>
#include "md.h"

/*
 * pic
 */

static double	cell;		/* width of a cell in inches; it is twice as high */
static int	points;		/* size of the letters */

static char*
at(double x, double y)
{
	return smprint("%.3f,%.3f", (x+.5)*cell, -(y+.5)*2*cell);
}

static void
picline(Str *o, char *kind, double x0, double y0, double x1, double y1, char *how)
{
	sputs(o, smprint("%s %s from %s to %s\n", kind, how, at(x0, y0), at(x1, y1)));
}

static void
pictext(Str *o, Shape *s)
{
	char *p;
	int open;

	open = 1;
	sputs(o, smprint("\"\\s%d", points));
	for(p = s->s; *p != '\0'; p++)
		switch(*p){
		case '"':
			sputs(o, open ? "“" : "”");	/* troff has no way to name the plain one */
			open = !open;
			break;
		case '\\':
			sputs(o, "\\e");
			break;
		case '$':
			sputs(o, hasmath ? "\\*(Do" : "$");
			break;
		default:
			sputc(o, *p);
		}
	if(s->type == Sleft)
		sputs(o, smprint("\\s0\" ljust at %s\n", at(s->x-.5, s->y)));
	else
		sputs(o, smprint("\\s0\" at %s\n", at(s->x - s->half, s->y)));
}

/* a box with its corners rounded off */
static void
picround(Str *o, double x0, double y0, double x1, double y1)
{
	double r;

	r = .5;		/* of a cell's height */
	picline(o, "line", x0+2*r, y0, x1-2*r, y0, "");
	picline(o, "line", x0+2*r, y1, x1-2*r, y1, "");
	picline(o, "line", x0, y0+r, x0, y1-r, "");
	picline(o, "line", x1, y0+r, x1, y1-r, "");
	sputs(o, smprint("arc from %s to %s at %s\n", at(x0+2*r, y0), at(x0, y0+r), at(x0+2*r, y0+r)));
	sputs(o, smprint("arc from %s to %s at %s\n", at(x0, y1-r), at(x0+2*r, y1), at(x0+2*r, y1-r)));
	sputs(o, smprint("arc from %s to %s at %s\n", at(x1-2*r, y1), at(x1, y1-r), at(x1-2*r, y1-r)));
	sputs(o, smprint("arc from %s to %s at %s\n", at(x1, y0+r), at(x1-2*r, y0), at(x1-2*r, y0+r)));
}

static void
picellipse(Str *o, double x, double y, double w, double h)
{
	sputs(o, smprint("ellipse wid %.3f ht %.3f at %s\n", w*cell, h*2*cell, at(x, y)));
}

static void
picbox(Str *o, Shape *s)
{
	double x0, y0, x1, y1, xm, ym;

	x0 = s->x;
	y0 = s->y;
	x1 = s->x + s->w - 1;
	y1 = s->y + s->h - 1;
	xm = (x0+x1)/2;
	ym = (y0+y1)/2;
	switch(s->type){
	case Sbox:
	case Sframe:
		sputs(o, smprint("box%s wid %.3f ht %.3f at %s\n", s->type == Sframe ? " dashed" : "",
			(x1-x0)*cell, (y1-y0)*2*cell, at(xm, ym)));
		break;
	case Sround:
		picround(o, x0, y0, x1, y1);
		break;
	case Scircle:
		picellipse(o, xm, ym, x1-x0, y1-y0);
		break;
	case Sdiamond:
		picline(o, "line", xm, y0, x1, ym, "");
		picline(o, "line", x1, ym, xm, y1, "");
		picline(o, "line", xm, y1, x0, ym, "");
		picline(o, "line", x0, ym, xm, y0, "");
		break;
	case Scylinder:
		picellipse(o, xm, y0+.5, x1-x0, 1);
		picline(o, "line", x0, y0+.5, x0, y1-.5, "");
		picline(o, "line", x1, y0+.5, x1, y1-.5, "");
		sputs(o, smprint("spline from %s to %s to %s to %s\n",
			at(x0, y1-.5), at(x0+1, y1), at(x1-1, y1), at(x1, y1-.5)));
		break;
	}
}

/* how high it is in inches */
double
pic(Str *o, Diagram *d)
{
	Shape *s;
	char *how;
	int i, last;

	cell = .08;
	if(d->w*cell > 6)
		cell = 6./d->w;
	if(d->h*2*cell > 8.5)
		cell = 8.5/(2*d->h);
	points = 10*cell/.08;
	if(points < 4)
		points = 4;
	sputs(o, ".PS\narrowht = .08; arrowwid = .05; dashwid = .04\n");
	for(s = d->shape; s != nil; s = s->next){
		if(s->type == Stext || s->type == Sleft){
			pictext(o, s);
			continue;
		}
		if(s->type != Sline){
			picbox(o, s);
			continue;
		}
		last = s->npt-2;
		for(i = 0; i <= last; i++){
			if(eqpt(s->pt[i], s->pt[i+1]))
				continue;
			how = s->dash ? "dashed" : "";
			if(i == 0 && (s->arrow&2))
				how = smprint("%s <-", how);
			if(i == last && (s->arrow&1))
				how = smprint("%s ->", how);
			picline(o, "line", s->pt[i].x, s->pt[i].y, s->pt[i+1].x, s->pt[i+1].y, how);
		}
	}
	sputs(o, ".PE\n");
	return d->h*2*cell;
}

/*
 * box characters
 */

enum
{
	Up = 1,
	Right = 2,
	Down = 4,
	Left = 8,
};

static Rune joints[] = {
	' ', L'╵', L'╶', L'└', L'╷', L'│', L'┌', L'├',
	L'╴', L'┘', L'─', L'┴', L'┐', L'┤', L'┬', L'┼',
};

typedef struct Cel Cel;
struct Cel
{
	int	dirs;
	int	dash;
	int	thick;
	Rune	r;		/* instead of the lines */
	Rune	mark;		/* a combining one after it */
};

static Cel	*grid;
static int	gridw;
static int	gridh;

static Cel*
cel(int x, int y)
{
	static Cel off;

	if(x < 0 || y < 0 || x >= gridw || y >= gridh)
		return &off;
	return &grid[y*gridw+x];
}

static void
stroke(Point a, Point b, int dash, int thick)
{
	Point d;
	int out, in;
	Cel *c;

	d = Pt((b.x > a.x) - (b.x < a.x), (b.y > a.y) - (b.y < a.y));
	if(d.x != 0){
		out = d.x > 0 ? Right : Left;
		in = d.x > 0 ? Left : Right;
	}else{
		out = d.y > 0 ? Down : Up;
		in = d.y > 0 ? Up : Down;
	}
	while(!eqpt(a, b)){
		c = cel(a.x, a.y);
		c->dirs |= out;
		c->dash |= dash;
		c->thick |= thick;
		a = addpt(a, d);
		c = cel(a.x, a.y);
		c->dirs |= in;
		c->dash |= dash;
		c->thick |= thick;
	}
}

static void
corners(int x0, int y0, int x1, int y1, char *s)
{
	Rune r;

	s += chartorune(&r, s);
	cel(x0, y0)->r = r;
	s += chartorune(&r, s);
	cel(x1, y0)->r = r;
	s += chartorune(&r, s);
	cel(x0, y1)->r = r;
	chartorune(&r, s);
	cel(x1, y1)->r = r;
}

static void
charbox(Shape *s)
{
	Point a, b;
	int dash;

	a = Pt(s->x, s->y);
	b = Pt(s->x+s->w-1, s->y+s->h-1);
	dash = s->type == Sframe;
	stroke(a, Pt(b.x, a.y), dash, 0);
	stroke(Pt(b.x, a.y), b, dash, 0);
	stroke(Pt(a.x, b.y), b, dash, 0);
	stroke(a, Pt(a.x, b.y), dash, 0);
	switch(s->type){
	case Sround:
	case Scircle:
	case Scylinder:
		corners(a.x, a.y, b.x, b.y, "╭╮╰╯");
		break;
	case Sdiamond:
		corners(a.x, a.y, b.x, b.y, "╱╲╲╱");
		break;
	}
}

/* the last cell before b, on the way from a, becomes an arrow head */
static Point
head(Point a, Point b)
{
	Rune r;

	if(b.x > a.x){
		b.x--;
		r = L'▸';
	}else if(b.x < a.x){
		b.x++;
		r = L'◂';
	}else if(b.y > a.y){
		b.y--;
		r = L'▾';
	}else{
		b.y++;
		r = L'▴';
	}
	cel(b.x, b.y)->r = r;
	return b;
}

static void
charline(Shape *s)
{
	Point *p;
	int i, last;

	p = emalloc(s->npt*sizeof p[0]);
	memmove(p, s->pt, s->npt*sizeof p[0]);
	last = s->npt-1;
	if((s->arrow&1) && !eqpt(p[last-1], p[last]))
		p[last] = head(p[last-1], p[last]);
	if((s->arrow&2) && !eqpt(p[1], p[0]))
		p[0] = head(p[1], p[0]);
	for(i = 0; i < last; i++)
		stroke(p[i], p[i+1], s->dash, s->thick);
}

static void
chartext(Shape *s)
{
	Rune r;
	Cel *c;
	char *p;
	int x;

	x = s->x;
	if(s->type == Stext)
		x -= utfwidth(s->s)/2;
	c = nil;
	for(p = s->s; *p != '\0'; ){
		p += chartorune(&r, p);
		if(r >= 0x300 && r < 0x370 && c != nil){
			c->mark = r;
			continue;
		}
		c = cel(x++, s->y);
		c->r = r;
	}
}

static Rune
celrune(Cel *c)
{
	if(c->r != 0)
		return c->r;
	if(c->dirs == (Left|Right)){
		if(c->dash)
			return L'┄';
		if(c->thick)
			return L'━';
	}
	if(c->dirs == (Up|Down)){
		if(c->dash)
			return L'┆';
		if(c->thick)
			return L'┃';
	}
	return joints[c->dirs];
}

/*
 * In a proportional font lines and letters for code are of one
 * width, and so is a figure space, unlike the ordinary one.
 */
void
boxchars(Str *o, Diagram *d)
{
	Shape *s;
	Cel *c;
	Rune r;
	int x, y, end;

	gridw = d->w;
	gridh = d->h;
	grid = emalloc(gridw*gridh*sizeof grid[0]);
	for(s = d->shape; s != nil; s = s->next)
		if(s->type < Sline)
			charbox(s);
		else if(s->type == Sline)
			charline(s);
	for(s = d->shape; s != nil; s = s->next)
		if(s->type > Sline)
			chartext(s);
	for(y = 0; y < gridh; y++){
		end = 0;
		for(x = 0; x < gridw; x++)
			if(celrune(cel(x, y)) != ' ')
				end = x+1;
		for(x = 0; x < end; x++){
			c = cel(x, y);
			r = celrune(c);
			if(r == ' ')
				r = 0x2007;
			sprune(o, r);
			if(c->mark != 0)
				sprune(o, c->mark);
		}
		sputc(o, '\n');
	}
}

/*
 * SVG
 */

enum
{
	Cw = 9,
	Ch = 20,
};

static double
sx(double x)
{
	return (x+.5)*Cw;
}

static double
sy(double y)
{
	return (y+.5)*Ch;
}

static void
svgbox(Str *o, Shape *s)
{
	double x, y, w, h;

	x = sx(s->x);
	y = sy(s->y);
	w = (s->w-1)*Cw;
	h = (s->h-1)*Ch;
	switch(s->type){
	case Sbox:
	case Sround:
	case Sframe:
		sputs(o, smprint("<rect x=\"%g\" y=\"%g\" width=\"%g\" height=\"%g\"%s />\n", x, y, w, h,
			s->type == Sround ? " rx=\"12\"" : s->type == Sframe ? " stroke-dasharray=\"4 3\"" : ""));
		break;
	case Scircle:
		sputs(o, smprint("<ellipse cx=\"%g\" cy=\"%g\" rx=\"%g\" ry=\"%g\" />\n", x+w/2, y+h/2, w/2, h/2));
		break;
	case Sdiamond:
		sputs(o, smprint("<path d=\"M%g %gL%g %gL%g %gL%g %gZ\" />\n",
			x+w/2, y, x+w, y+h/2, x+w/2, y+h, x, y+h/2));
		break;
	case Scylinder:
		sputs(o, smprint("<path d=\"M%g %ga%g 8 0 0 0 %g 0a%g 8 0 0 0 %g 0v%ga%g 8 0 0 0 %g 0v%g\" />\n",
			x, y+8, w/2, w, w/2, -w, h-16, w/2, w, 16-h));
		break;
	}
}

static void
svgline(Str *o, Shape *s)
{
	int i;

	sputs(o, "<path d=\"");
	for(i = 0; i < s->npt; i++)
		sputs(o, smprint("%c%g %g", i == 0 ? 'M' : 'L', sx(s->pt[i].x), sy(s->pt[i].y)));
	sputc(o, '"');
	if(s->dash)
		sputs(o, " stroke-dasharray=\"4 3\"");
	if(s->thick)
		sputs(o, " stroke-width=\"2.5\"");
	if(s->arrow&1)
		sputs(o, " marker-end=\"url(#arrow)\"");
	if(s->arrow&2)
		sputs(o, " marker-start=\"url(#arrow)\"");
	sputs(o, " />\n");
}

void
svg(Str *o, Diagram *d)
{
	Shape *s;

	sputs(o, smprint("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" width=\"%d\""
		" style=\"max-width: 100%%\" fill=\"none\" stroke=\"currentColor\">\n",
		d->w*Cw, d->h*Ch, d->w*Cw));
	sputs(o, "<defs><marker id=\"arrow\" viewBox=\"0 0 10 8\" refX=\"10\" refY=\"4\""
		" markerWidth=\"10\" markerHeight=\"8\" markerUnits=\"userSpaceOnUse\" orient=\"auto-start-reverse\">"
		"<path d=\"M0 0L10 4L0 8Z\" fill=\"currentColor\" stroke=\"none\" /></marker></defs>\n");
	for(s = d->shape; s != nil; s = s->next)
		if(s->type < Sline)
			svgbox(o, s);
		else if(s->type == Sline)
			svgline(o, s);
	sputs(o, "<g font-size=\"14\" font-family=\"sans-serif\" fill=\"currentColor\" stroke=\"none\">\n");
	for(s = d->shape; s != nil; s = s->next){
		if(s->type <= Sline)
			continue;
		sputs(o, smprint("<text x=\"%g\" y=\"%g\"%s>", s->type == Stext ? sx(s->x - s->half) : (double)s->x*Cw,
			sy(s->y)+5, s->type == Stext ? " text-anchor=\"middle\"" : ""));
		esc(o, s->s);
		sputs(o, "</text>\n");
	}
	sputs(o, "</g>\n</svg>\n");
}
