#include <u.h>
#include <libc.h>
#include <ctype.h>
#include <draw.h>
#include "wells.h"

/*
 * decor[l] is a look's gap round a well, its corners' radius and its
 * frame's width; smaller, the frame thinner and squarer, then gone
 * for a line between graphs
 */
int	decor[Nlook][3] = {
	[Lwell]	{ 6, 5, 2 },
	[Lthin]	{ 2, 2, 1 },
	[Lplain]	{ 0, 0, 0 },
};
int	look;
Image	*cols[Ncolor][3];

static int	dark;
static Image	*wellbg, *grid, *outline, *hueline[Ncolor], *faint;
static ulong	hue[Ncolor][2];	/* each colour's fill: dark, light */
static ulong	tcol[Nthemerole];	/* the theme's colours as last read, 0 not yet */
static int	themegen;		/* counts the theme's changes */

/* a quarter of c over white, as allocimagemix(c, DWhite) */
static ulong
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
static void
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
static ulong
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

static ulong
themecol(int r)
{
	if(tcol[r] == 0)
		tcol[r] = themeread(r);
	return tcol[r];
}

/* k/255 of the way from a to b */
static ulong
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
static Image*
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
	static ulong dk[Ncolor] = { 0xBB5D5DFF, DPurpleblue, DYellowgreen, DDarkgreen, 0x0088CCFF, 0x888888FF };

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
	for(i=0; i<Ncolor; i++){
		freeimage(hueline[i]);
		if(dark)
			c = mixc(themecol(DText), hue[i][0], k);
		else
			c = mixc(back, dk[i], k);
		hueline[i] = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, c);
	}
}

/* the look graphs dx by dy allow: frames no more than a quarter */
void
picklook(int dx, int dy)
{
	int gap, rad, fw;

	for(look=Lwell; look<Lplain; look++){
		gap = decor[look][0];
		rad = decor[look][1];
		fw = decor[look][2];
		if(4*(gap+2*rad) <= dx && 4*(gap+2*fw) <= dy)
			break;
	}
}

/*
 * drawn off the screen and put up at once: the window system may
 * show the window at any time, and the wells' frames are filled
 * dark before their insides light
 */
Image*
wellsbegin(void)
{
	Image *win, *off;

	looks();
	win = screen;
	off = allocimage(display, screen->r, screen->chan, 0, DNofill);
	if(off != nil)
		screen = off;
	draw(screen, screen->r, display->theme[DBack], nil, ZP);
	return win;
}

void
wellsend(Image *win)
{
	if(screen != win){
		draw(win, win->r, screen, nil, win->r.min);
		freeimage(screen);
		screen = win;
	}
	flushimage(display, 1);
}

/* a column ht high of colour c fading from alpha a0 at the top to a1 */
static Image*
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
	buf = malloc(4*ht);
	if(buf == nil){
		freeimage(i);
		return nil;
	}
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
static void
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
 * w's well and graph in slot, in the look: plain ones with a line
 * to the next (across or down), unless last; the graph's corners
 * cut round
 */
void
wellset(Well *w, Rectangle slot, int across, int last)
{
	int k, gap, fw;

	gap = decor[look][0];
	fw = decor[look][2];
	if(look == Lplain){
		w->well = slot;
		if(!last && across)
			w->well.max.x--;
		else if(!last)
			w->well.max.y--;
		w->r = w->well;
	}else{
		w->well = insetrect(slot, gap/2);
		w->r = insetrect(w->well, fw);
	}
	w->ir = look == Lplain? 0 : decor[look][1]-fw;
	free(w->inset);
	w->inset = nil;
	if(w->ir > 0){
		w->inset = malloc(w->ir*sizeof(int));
		if(w->inset == nil){
			w->ir = 0;
			return;
		}
		for(k=0; k<w->ir; k++)
			w->inset[k] = w->ir - (int)sqrt(w->ir*w->ir - (w->ir-k)*(w->ir-k));
	}
}

/*
 * where w's name and value go: in the label column, at lab, if
 * there is one (col); else in a band over the graph, if it is high
 * enough; else the name alone in the well
 */
void
labcell(Well *w, int col, Rectangle lab)
{
	w->lab = lab;
	w->band = 0;
	w->mark = 0;
	if(col)
		return;
	if(2*Dy(w->r) >= 5*font->height){
		w->lab = Rect(w->r.min.x+w->ir, w->r.min.y, w->r.max.x-w->ir, w->r.min.y+font->height+4);
		w->r.min.y = w->lab.max.y;
		w->band = 1;
	}else
		w->mark = 1;
}

/* the columns of a graph wid wide, from the oldest, that fade */
static int
agedcols(int wid)
{
	return 2*wid/5;
}

/* a row wid long: a quarter at the oldest column up to all where the aged ones end */
static Image*
mkage(int wid)
{
	uchar *buf;
	Image *i;
	int x, n;

	if(wid <= 0)
		return nil;
	i = allocimage(display, Rect(0, 0, wid, 1), GREY8, 1, DWhite);
	if(i == nil)
		return nil;
	buf = malloc(wid);
	if(buf == nil){
		freeimage(i);
		return nil;
	}
	n = agedcols(wid);
	for(x=0; x<wid; x++)
		buf[x] = x < n? 0xFF*(n+3*x)/(4*n) : 0xFF;
	loadimage(i, i->r, buf, wid);
	free(buf);
	return i;
}

/* w's well: the frame in its look, the inside the well's colour; the fill and the fading made for its size */
void
wellframe(Well *w)
{
	static int oht, ogen;
	Rectangle r;
	Image *o, *f;
	int rad;

	if(w->fade == nil || w->fadeht != Dy(w->r) || w->fadegen != themegen){
		freeimage(w->fade);
		if(dark)
			w->fade = mkfade(hue[w->colindex][0], Dy(w->r), 0xBF, 0x0F);
		else
			w->fade = mkfade(hue[w->colindex][1], Dy(w->r), 0xF2, 0x40);
		w->fadeht = Dy(w->r);
		w->fadegen = themegen;
	}
	if(w->age == nil || w->agew != Dx(w->r)){
		freeimage(w->age);
		w->age = mkage(Dx(w->r));
		w->agew = Dx(w->r);
	}
	r = w->well;
	rad = decor[look][1];
	switch(look){
	case Lwell:
		rfill(screen, r, rad, display->theme[DBorder], ZP);
		r = insetrect(r, 1);
		/* the outline from DOutline at the top to DOutlinelo */
		if(oht != Dy(r) || ogen != themegen){
			freeimage(outline);
			outline = allocimage(display, Rect(0, 0, 1, Dy(r)), screen->chan, 1, themecol(DOutlinelo));
			f = mkfade(themecol(DOutline), Dy(r), 0xFF, 0);
			if(outline != nil && f != nil)
				draw(outline, outline->r, f, nil, ZP);
			freeimage(f);
			oht = Dy(r);
			ogen = themegen;
		}
		o = outline;
		rfill(screen, r, rad-1, o != nil? o : display->theme[DOutline], ZP);
		rfill(screen, insetrect(r, 1), rad-2, wellbg, ZP);
		break;
	case Lthin:
		rfill(screen, r, rad, display->theme[DBorder], ZP);
		rfill(screen, insetrect(r, 1), rad-1, wellbg, ZP);
		break;
	case Lplain:
		draw(screen, r, wellbg, nil, ZP);
		draw(screen, Rect(r.min.x, r.max.y, r.max.x, r.max.y+1), display->theme[DBorder], nil, ZP);
		break;
	}
}

/* the graph empty: the well and its quarter lines */
void
wellclear(Well *w)
{
	int i, y;

	rfill(screen, w->r, w->ir, wellbg, ZP);
	if(Dy(w->r) >= 16)
		for(i=1; i<4; i++){
			y = w->r.max.y - Dy(w->r)*i/4;
			draw(screen, Rect(w->r.min.x+w->ir, y, w->r.max.x-w->ir, y+1), grid, nil, ZP);
		}
}

/* the first column wellshift moves: past the corner's and those that fade */
static int
shiftmin(Well *w)
{
	int n;

	n = agedcols(Dx(w->r));
	return w->r.min.x + (n > w->ir? n : w->ir);
}

/* the graph a column to the left, but for the corners' and the fading columns, drawn again (wellnext) */
void
wellshift(Well *w)
{
	Rectangle r;

	r = Rect(shiftmin(w), w->r.min.y, w->r.max.x-w->ir-1, w->r.max.y);
	if(Dx(r) > 0)
		draw(screen, r, screen, nil, Pt(r.min.x+1, r.min.y));
}

/* after column x, the next to draw again after wellshift: the corners', the fading and the newest */
int
wellnext(Well *w, int x)
{
	x++;
	if(x == shiftmin(w) && x < w->r.max.x-w->ir-1)
		x = w->r.max.x-w->ir-1;
	return x;
}

/* the rows of column x inside w's well, its round corners cut off */
static void
colspan(Well *w, int x, int *top, int *bot)
{
	int k, n;

	n = 0;
	k = x - w->r.min.x;
	if(k > w->r.max.x-1-x)
		k = w->r.max.x-1-x;
	if(k < w->ir && w->inset != nil)
		n = w->inset[k];
	*top = w->r.min.y + n;
	*bot = w->r.max.y - n;
}

/* the well and its quarter lines in column x, inside the corners */
void
clearcol(Well *w, int x)
{
	int i, y, top, bot;

	colspan(w, x, &top, &bot);
	draw(screen, Rect(x, top, x+1, bot), wellbg, nil, ZP);
	if(Dy(w->r) >= 16)
		for(i=1; i<4; i++){
			y = w->r.max.y - Dy(w->r)*i/4;
			if(y >= top && y < bot)
				draw(screen, Rect(x, y, x+1, y+1), grid, nil, ZP);
		}
}

/* a line's column at x in colour c, from row y0 to y1; the older columns fainter, by age */
void
drawline(Well *w, int x, int y0, int y1, int c)
{
	int top, bot;

	colspan(w, x, &top, &bot);
	if(y0 < top)
		y0 = top;
	if(y1 > bot)
		y1 = bot;
	if(y0 < y1)
		gendraw(screen, Rect(x, y0, x+1, y1), hueline[c] != nil? hueline[c] : cols[c][2], ZP, w->age, Pt(x-w->r.min.x, 0));
}

/*
 * a sample's column at x over the well: the line from row y0 to y1
 * (the last value's to this one's), the fill under it fading down
 */
void
drawcol(Well *w, int x, int y0, int y1)
{
	int y, top, bot;

	colspan(w, x, &top, &bot);
	y = y1 < bot? y1 : bot;
	if(w->fade != nil && y < bot)
		gendraw(screen, Rect(x, y, x+1, bot), w->fade, Pt(0, y-w->r.min.y), w->age, Pt(x-w->r.min.x, 0));
	drawline(w, x, y0, y1, w->colindex);
}

/*
 * the name the font was asked for, $font: font->name is the file
 * opened, already at the dpi's size, which openfont would scale again
 */
static char*
basefont(void)
{
	static char *b;

	if(b == nil && (b = getenv("font")) == nil)
		b = font->name != nil? strdup(font->name) : "";
	return b;
}

/*
 * the font w's watermark fits in, padding round it: the font, a
 * smaller one, or nil, the name then left out, never cut
 */
static Font*
markfont(Well *w, char *name)
{
	static Font *small;
	static int tried;
	char *s, *e, buf[128];

	if(stringwidth(font, name)+8 <= Dx(w->r) && font->height+2 <= Dy(w->r))
		return font;
	if(!tried){
		tried = 1;
		/*
		 * the font's name with its size halved: .../12a/... or
		 * ...12.font; $font's, as openfont scales it for the dpi
		 */
		snprint(buf, sizeof buf, "%s", basefont());
		for(s = buf+strlen(buf); s > buf && !isdigit(s[-1]); s--)
			;
		for(e = s; s > buf && isdigit(s[-1]); s--)
			;
		if(s < e && atoi(s) >= 12){
			snprint(buf+(s-buf), sizeof buf-(s-buf), "%d%s", atoi(s)*2/3, basefont()+(e-buf));
			small = openfont(display, buf);
		}
	}
	if(small != nil && stringwidth(small, name)+8 <= Dx(w->r) && small->height+2 <= Dy(w->r))
		return small;
	return nil;
}

/* the bold of the font, if fontsrv has it */
static Font*
boldfont(void)
{
	static Font *f;
	static int tried;
	char *s, *p, *b;

	if(tried)
		return f != nil? f : font;
	tried = 1;
	b = basefont();
	if((p = strstr(b, "/GoRegular/")) != nil){
		s = smprint("%.*s/GoBold/%s", (int)(p-b), b, p+11);
		if(s != nil)
			f = openfont(display, s);
		free(s);
	}
	return f != nil? f : font;
}

/*
 * a name and a value in r: the value under the name if there is
 * room, else beside it at r's right, if it fits
 */
static void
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
 * w's name and value in the label column or in a band over the
 * graph; or the name alone in the well, faint
 */
void
drawlab(Well *w, char *name, char *val)
{
	Rectangle r;
	Point p;
	Font *f;

	if(w->mark){
		f = markfont(w, name);
		if(f == nil)
			return;
		p.x = (w->r.min.x+w->r.max.x-stringwidth(f, name))/2;
		p.y = (w->r.min.y+w->r.max.y-f->height)/2;
		string(screen, p, faint, ZP, f, name);
		return;
	}
	r = w->lab;
	if(Dx(r) <= 0)
		return;
	if(w->band){
		draw(screen, r, wellbg, nil, ZP);
		nameval(Rect(r.min.x+2, r.min.y+2, r.max.x-2, r.min.y+2+font->height), boldfont(), name, val);
		return;
	}
	draw(screen, r, display->theme[DBack], nil, ZP);
	nameval(Rect(r.min.x+Labspace, r.min.y, r.max.x-Labspace, r.max.y), font, name, val);
}
