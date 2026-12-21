#include <u.h>
#include <libc.h>
#include <draw.h>
#include <mouse.h>

enum
{
	Vmargin = 6,		/* frame to the first and after the last item */
	Hmargin = 16,		/* frame to the widest item, each side */
	Edge = 2,		/* the frame: a dark line and the outline */
	Vspacing = 8,		/* an item is the font's height and this */
	Bandin = 2,		/* an item's row to its selection band */
	Markwid = 3,		/* the focus mark */
	Markht = 12,
	Minwid = 96,		/* the narrowest menu */
	Maxunscroll = 25,	/* maximum #entries before scrolling turns on */
	Nscroll = 20,		/* number entries in scrolling part */
	Scrollwid = 12,		/* width of scroll bar */
};

static	Image	*menutxt;
static	Image	*back;
static	Image	*high;
static	Image	*bord;
static	Image	*text;
static	Image	*htext;
static	Image	*mark;

static void
menucolors(void)
{
	Image **t;

	/* the theme's, which follow it as it changes */
	t = display->theme;
	if(t[DBackalt] != nil){
		menutxt = t[DOutline];
		back = t[DBackalt];
		high = t[DOutlinelo];
		bord = t[DBorder];
		text = t[DText];
		htext = t[DText];
		mark = t[DFocus];
		return;
	}

	/* Main tone is greenish, with negative selection */
	menutxt = allocimage(display, Rect(0,0,1,1), screen->chan, 1, DDarkgreen);
	back = allocimagemix(display, DPalegreen, DWhite);
	high = allocimage(display, Rect(0,0,1,1), screen->chan, 1, DDarkgreen);	/* dark green */
	bord = allocimage(display, Rect(0,0,1,1), screen->chan, 1, DMedgreen);	/* not as dark green */
	if(menutxt==nil || back==nil || high==nil || bord==nil)
		goto Error;
	text = display->black;
	htext = back;
	return;

    Error:
	freeimage(menutxt);
	freeimage(back);
	freeimage(high);
	freeimage(bord);
	menutxt = display->black;
	back = display->white;
	high = display->black;
	bord = display->black;
	text = display->black;
	htext = display->white;
}

/*
 * r is a rectangle holding the items' rows.
 * return the row of element i.
 */
static Rectangle
menurect(Rectangle r, int i)
{
	if(i < 0)
		return Rect(0, 0, 0, 0);
	r.min.y += (font->height+Vspacing)*i;
	r.max.y = r.min.y+font->height+Vspacing;
	return r;
}

/*
 * r is a rectangle holding the text elements.
 * return the element number containing p.
 */
static int
menusel(Rectangle r, Point p)
{
	if(!ptinrect(p, r))
		return -1;
	return (p.y-r.min.y)/(font->height+Vspacing);
}

static void
paintitem(Image *m, Menu *menu, Rectangle textr, int off, int i, int highlight, Image *save, Image *restore)
{
	char *item;
	Rectangle r;
	Point pt;

	if(i < 0)
		return;
	r = menurect(textr, i);
	if(restore){
		draw(m, r, restore, nil, restore->r.min);
		return;
	}
	if(save)
		draw(save, save->r, m, nil, r.min);
	item = menu->item? menu->item[i+off] : (*menu->gen)(i+off);
	pt.x = (textr.min.x+textr.max.x-stringwidth(font, item))/2;
	pt.y = r.min.y+Vspacing/2;
	draw(m, r, back, nil, ZP);
	if(highlight){
		r = Rect(r.min.x+Bandin, r.min.y+1, r.max.x-Bandin, r.max.y-1);
		draw(m, r, high, nil, ZP);
		if(mark != nil){
			r.min.x += 4;
			r.min.y = (r.min.y+r.max.y-Markht)/2;
			draw(m, Rect(r.min.x, r.min.y, r.min.x+Markwid, r.min.y+Markht), mark, nil, ZP);
		}
	}
	string(m, pt, highlight? htext : text, pt, font, item);
}

/*
 * menur is a rectangle holding all the highlightable text elements.
 * track mouse while inside the box, return what's selected when button
 * is raised, -1 as soon as it leaves box.
 * invariant: nothing is highlighted on entry or exit.
 */
static int
menuscan(Image *b, Menu *menu, int but, Mouse *m, void (*_readmouse)(Mouse*), Rectangle textr, int off, int lasti, Image *save)
{
	int i;

	paintitem(b, menu, textr, off, lasti, 1, save, nil);
	for((*_readmouse)(m); m->buttons & (1<<(but-1)); (*_readmouse)(m)){
		i = menusel(textr, m->xy);
		if(i != -1 && i == lasti)
			continue;
		paintitem(b, menu, textr, off, lasti, 0, nil, save);
		if(i == -1)
			return i;
		lasti = i;
		paintitem(b, menu, textr, off, lasti, 1, save, nil);
	}
	return lasti;
}

static void
menupaint(Image *b, Menu *menu, Rectangle textr, int off, int nitemdrawn)
{
	int i;

	for(i = 0; i<nitemdrawn; i++)
		paintitem(b, menu, textr, off, i, 0, nil, nil);
}

/*
 * with a theme, the scroll bar as the windows' (drawscroll), lit
 * while the mouse is on it
 */
static void
menuscrollpaint(Image *b, Rectangle scrollr, int off, int nitem, int nitemdrawn, int lit)
{
	Rectangle r;

	r.min.x = scrollr.min.x+2;
	r.max.x = scrollr.max.x-3;
	r.min.y = scrollr.min.y + (Dy(scrollr)*off)/nitem;
	r.max.y = scrollr.min.y + (Dy(scrollr)*(off+nitemdrawn))/nitem;
	if(r.max.y < r.min.y+2)
		r.max.y = r.min.y+2;
	if(display->theme[DBackalt] != nil){
		drawscroll(b, scrollr, r, back, lit? Lit : Dimmed);
		return;
	}
	draw(b, scrollr, back, nil, ZP);
	draw(b, Rect(scrollr.max.x-1, scrollr.min.y, scrollr.max.x, scrollr.max.y), bord, nil, ZP);
	border(b, r, 1, bord, ZP);
	draw(b, insetrect(r, 1), menutxt, nil, ZP);
}

int
genmenuhit(int but, Mouse *m, void (*_readmouse)(Mouse*), void (*_moveto)(Mouse*, Point), Menu *menu, Screen *scr)
{
	int i, nitem, nitemdrawn, maxwid, lasti, off, noff, wid, sw, screenitem;
	int scrolling, lit;
	Rectangle r, menur, sc, textr, scrollr;
	Image *b, *save, *backup;
	Point pt;
	char *item;

	if(back == nil)
		menucolors();
	sc = screen->clipr;
	replclipr(screen, 0, screen->r);
	maxwid = 0;
	for(nitem = 0;
	    item = menu->item? menu->item[nitem] : (*menu->gen)(nitem);
	    nitem++){
		i = stringwidth(font, item);
		if(i > maxwid)
			maxwid = i;
	}
	if(menu->lasthit<0 || menu->lasthit>=nitem)
		menu->lasthit = 0;
	screenitem = (Dy(screen->r)-2*Vmargin-10)/(font->height+Vspacing);
	sw = 0;
	if(nitem>Maxunscroll || nitem>screenitem){
		scrolling = 1;
		nitemdrawn = Nscroll;
		if(nitemdrawn > screenitem)
			nitemdrawn = screenitem;
		sw = Scrollwid;
		off = menu->lasthit - nitemdrawn/2;
		if(off < 0)
			off = 0;
		if(off > nitem-nitemdrawn)
			off = nitem-nitemdrawn;
		lasti = menu->lasthit-off;
	}else{
		scrolling = 0;
		nitemdrawn = nitem;
		off = 0;
		lasti = menu->lasthit;
	}
	wid = maxwid + 2*Hmargin;
	if(wid < Minwid)
		wid = Minwid;
	wid += sw + 2*Edge;
	r = Rect(0, 0, wid, nitemdrawn*(font->height+Vspacing)+2*Vmargin);
	r = rectsubpt(r, Pt(sw+Edge+(wid-sw-2*Edge)/2,Vmargin+lasti*(font->height+Vspacing)+(font->height+Vspacing)/2));
	r = rectaddpt(r, m->xy);
	pt = ZP;
	if(r.max.x>screen->r.max.x)
		pt.x = screen->r.max.x-r.max.x;
	if(r.max.y>screen->r.max.y)
		pt.y = screen->r.max.y-r.max.y;
	if(r.min.x<screen->r.min.x)
		pt.x = screen->r.min.x-r.min.x;
	if(r.min.y<screen->r.min.y)
		pt.y = screen->r.min.y-r.min.y;
	menur = rectaddpt(r, pt);
	textr = Rect(menur.min.x+Edge+sw, menur.min.y+Vmargin, menur.max.x-Edge, menur.max.y-Vmargin);
	if(scrolling)
		scrollr = Rect(menur.min.x+Edge, textr.min.y, menur.min.x+Edge+sw, textr.max.y);
	else
		scrollr = Rect(0, 0, 0, 0);

	if(scr){
		b = allocwindow(scr, menur, Refbackup, DWhite);
		if(b == nil)
			b = screen;
		backup = nil;
	}else{
		b = screen;
		backup = allocimage(display, menur, screen->chan, 0, -1);
		if(backup)
			draw(backup, menur, screen, nil, menur.min);
	}
	draw(b, menur, back, nil, ZP);
	border(b, menur, 1, bord, ZP);
	border(b, insetrect(menur, 1), Edge-1, menutxt, ZP);
	save = allocimage(display, menurect(textr, 0), screen->chan, 0, -1);
	r = menurect(textr, lasti);
	if(pt.x || pt.y)
		(*_moveto)(m, divpt(addpt(r.min, r.max), 2));
	menupaint(b, menu, textr, off, nitemdrawn);
	lit = 0;
	if(scrolling)
		menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
	while(m->buttons & (1<<(but-1))){
		lasti = menuscan(b, menu, but, m, _readmouse, textr, off, lasti, save);
		if(lasti >= 0)
			break;
		while(!ptinrect(m->xy, textr) && (m->buttons & (1<<(but-1)))){
			if(scrolling && ptinrect(m->xy, scrollr) != lit){
				lit = !lit;
				menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
			}
			if(scrolling && ptinrect(m->xy, scrollr)){
				noff = ((m->xy.y-scrollr.min.y)*nitem)/Dy(scrollr);
				noff -= nitemdrawn/2;
				if(noff < 0)
					noff = 0;
				if(noff > nitem-nitemdrawn)
					noff = nitem-nitemdrawn;
				if(noff != off){
					off = noff;
					menupaint(b, menu, textr, off, nitemdrawn);
					menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
				}
			}
			(*_readmouse)(m);
		}
		if(scrolling && lit){
			lit = 0;
			menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
		}
	}
	if(b != screen)
		freeimage(b);
	if(backup){
		draw(screen, menur, backup, nil, menur.min);
		freeimage(backup);
	}
	freeimage(save);
	replclipr(screen, 0, sc);
	flushimage(display, 1);
	if(lasti >= 0){
		menu->lasthit = lasti+off;
		return menu->lasthit;
	}
	return -1;
}
