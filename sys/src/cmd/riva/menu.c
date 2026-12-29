#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <cursor.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <fcall.h>
#include "dat.h"
#include "fns.h"

/*
 * libdraw's menuhit in riva's look: a thin window, round at the
 * corners, the items spaced as the design has them; the selected
 * item on a lighter rounded band with a focus mark at its left.
 * Items from group on, if it is not 0, are a second group,
 * under a rule.
 */

enum
{
	Vmargin = 6,		/* frame to the first and after the last item */
	Hmargin = 16,		/* frame to the widest item, each side */
	Vspacing = 8,		/* an item is the font's height and this */
	Edge = 2,		/* the frame: a dark line and the outline */
	Bandin = 2,		/* an item's row to its selection band */
	Bandrad = 4,		/* the band's corners */
	Markwid = 3,		/* the focus mark */
	Markht = 12,
	Minwid = 96,		/* the narrowest menu */
	Menurad = 8,		/* the frame's corners, as windows' */
	Maxunscroll = 25,	/* maximum #entries before scrolling turns on */
	Nscroll = 20,		/* number entries in scrolling part */
	Menuscrollwid = 12,	/* width of scroll bar */
	Sep = 9,		/* the rule between the groups and round it */
	Sepin = 10,		/* the rule from the frame */
	Ttap = 400,		/* ms a tap of button 2 or 3 may last */
};

static int	group;	/* the second group's first item, 0 for none */
static int	gap;	/* the row the rule is over, as drawn, -1 for none */

static void
setgap(int off, int nitemdrawn)
{
	gap = -1;
	if(group > off && group < off+nitemdrawn)
		gap = group-off;
}

static int
itemht(void)
{
	return font->height+Vspacing;
}

/* the row of item i: textr's width, one item high */
static Rectangle
menurect(Rectangle r, int i)
{
	if(i < 0)
		return Rect(0, 0, 0, 0);
	r.min.y += itemht()*i;
	if(gap >= 0 && i >= gap)
		r.min.y += Sep;
	r.max.y = r.min.y+itemht();
	return r;
}

/* the element number containing p, or -1 */
static int
menusel(Rectangle r, Point p)
{
	int y;

	if(!ptinrect(p, r))
		return -1;
	y = p.y-r.min.y;
	if(gap >= 0 && y >= gap*itemht()){
		if(y < gap*itemht()+Sep)
			return -1;
		y -= Sep;
	}
	return y/itemht();
}

static void
paintitem(Image *m, Menu *menu, Rectangle textr, int off, int i, int highlight, Image *save, Image *restore)
{
	char *item;
	Rectangle r, band;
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
	draw(m, r, role[DBackalt], nil, ZP);
	if(highlight){
		band = Rect(r.min.x+Bandin, r.min.y+1, r.max.x-Bandin, r.max.y-1);
		roundfill(m, band, Bandrad, role[DOutlinelo], ZP);
		band.min.x += 4;
		band.min.y = (r.min.y+r.max.y-Markht)/2;
		band.max.x = band.min.x+Markwid;
		band.max.y = band.min.y+Markht;
		roundfill(m, band, 1, role[DFocus], ZP);
	}
	pt.x = (r.min.x+r.max.x-stringwidth(font, item))/2;
	pt.y = r.min.y+Vspacing/2;
	string(m, pt, role[DText], pt, font, item);
}

/*
 * textr holds the items' rows.
 * track mouse while inside the box, return what's selected when button
 * is raised, -1 as soon as it leaves box.
 * invariant: nothing is highlighted on entry or exit.
 */
static int
menuscan(Image *b, Menu *menu, int but, Mousectl *mc, Rectangle textr, int off, int lasti, Image *save)
{
	int i;

	paintitem(b, menu, textr, off, lasti, 1, save, nil);
	for(readmouse(mc); mc->buttons == (1<<(but-1)); readmouse(mc)){
		i = menusel(textr, mc->xy);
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

	Rectangle r;

	for(i = 0; i<nitemdrawn; i++)
		paintitem(b, menu, textr, off, i, 0, nil, nil);
	if(group > 0){
		/* the rule, or where it was */
		r = Rect(textr.min.x, textr.max.y-Sep, textr.max.x, textr.max.y);
		if(gap >= 0)
			r = Rect(textr.min.x, textr.min.y+gap*itemht(), textr.max.x, textr.min.y+gap*itemht()+Sep);
		draw(b, r, role[DBackalt], nil, ZP);
		if(gap >= 0)
			draw(b, Rect(r.min.x+Sepin, r.min.y+Sep/2, r.max.x-Sepin, r.min.y+Sep/2+1), role[DBorder], nil, ZP);
	}
}

/* the scroll bar as a window's (drawscroll), lit while the mouse is on it */
static void
menuscrollpaint(Image *b, Rectangle scrollr, int off, int nitem, int nitemdrawn, int lit)
{
	Rectangle r;

	r = scrollr;
	r.min.y = scrollr.min.y + (Dy(scrollr)*off)/nitem;
	r.max.y = scrollr.min.y + (Dy(scrollr)*(off+nitemdrawn))/nitem;
	if(r.max.y < r.min.y+6)
		r.max.y = r.min.y+6;
	drawscroll(b, scrollr, r, role[DBackalt], lit? Lit : Dimmed);
}

/* where a second tap puts a tapped menu away, as on the button that opened it */
Rectangle	menuaway;

int	menupick;	/* the button the last menu's item was picked with, as in buttons */

/*
 * a menu left up by a tap: the next button down, 1; or Escape, 0,
 * which puts it away as a tap elsewhere does
 */
static int
tapwait(Mousectl *mc)
{
	Channel *k, *ok;
	char *s;
	Rune ch;
	int r;
	Alt alts[3];

	ok = kbdgrab;
	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	alts[0].c = mc->c;
	alts[0].v = &mc->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	r = 1;
	for(;;){
		flushimage(display, 1);
		if(alt(alts) == 1){
			ch = 0;
			if(*s == 'c')
				chartorune(&ch, s+1);
			free(s);
			if(ch == Kesc){
				r = 0;
				break;
			}
			continue;
		}
		if(mc->buttons != 0)
			break;
	}
	kbdgrab = ok;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	return r;
}

static int
near(Point p, Point p0, Point p1)
{
	return abs(p.x-p0.x) <= 3 && abs(p.y-p0.y) <= 3
		|| abs(p.x-p1.x) <= 3 && abs(p.y-p1.y) <= 3;
}

int
rmenuhit(int but, Mousectl *mc, Menu *menu, Screen *scr, int grp)
{
	int i, nitem, nitemdrawn, maxwid, lasti, off, noff, wid, sw, screenitem;
	int scrolling, lit, tapped, here;
	ulong t0;
	Rectangle r, menur, sc, textr, scrollr, mr;
	Image *b, *save;
	Point pt, p0, p1;
	char *item;

	t0 = mc->msec;
	sc = screen->clipr;
	replclipr(screen, 0, screen->r);
	/* the menu stays on the monitor the pointer is on */
	mr = nmon > 0? mon[monat(mc->xy)].r : screen->r;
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
	group = grp;
	if(group >= nitem)
		group = 0;
	screenitem = (Dy(mr)-2*Vmargin-10)/itemht();
	sw = 0;
	if(nitem>Maxunscroll || nitem>screenitem){
		scrolling = 1;
		nitemdrawn = Nscroll;
		if(nitemdrawn > screenitem)
			nitemdrawn = screenitem;
		sw = Menuscrollwid;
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
	setgap(off, nitemdrawn);
	r = Rect(0, 0, sw+wid, nitemdrawn*itemht()+2*Vmargin+(group > 0? Sep : 0));
	r = rectsubpt(r, Pt(sw+wid/2, Vmargin+lasti*itemht()+(gap >= 0 && lasti >= gap? Sep : 0)+itemht()/2));
	r = rectaddpt(r, mc->xy);
	pt = ZP;
	if(r.max.x>mr.max.x)
		pt.x = mr.max.x-r.max.x;
	if(r.max.y>mr.max.y)
		pt.y = mr.max.y-r.max.y;
	if(r.min.x<mr.min.x)
		pt.x = mr.min.x-r.min.x;
	if(r.min.y<mr.min.y)
		pt.y = mr.min.y-r.min.y;
	menur = rectaddpt(r, pt);
	textr = Rect(menur.min.x+Edge+sw, menur.min.y+Vmargin, menur.max.x-Edge, menur.max.y-Vmargin);
	if(scrolling)
		scrollr = Rect(menur.min.x+Edge, textr.min.y, menur.min.x+Edge+sw, textr.max.y);
	else
		scrollr = Rect(0, 0, 0, 0);

	b = allocwindow(scr, menur, Refbackup, DNofill);
	if(b == nil)
		b = screen;
	compmark(b, Kshadow);
	/* the frame drawn round, so its corners show on any backdrop */
	draw(b, menur, role[DBackalt], nil, ZP);
	contour(b, menur, Menurad, role[DBackalt]);
	save = allocimage(display, menurect(textr, 0), screen->chan, 0, -1);
	r = menurect(textr, lasti);
	p1 = mc->xy;
	if(pt.x || pt.y)
		moveto(mc, divpt(addpt(r.min, r.max), 2));
	menupaint(b, menu, textr, off, nitemdrawn);
	lit = 0;
	if(scrolling)
		menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
	p0 = mc->xy;
	tapped = 0;
Again:
	while(mc->buttons == (1<<(but-1))){
		lasti = menuscan(b, menu, but, mc, textr, off, lasti, save);
		if(lasti >= 0)
			break;
		while(!ptinrect(mc->xy, textr) && mc->buttons == (1<<(but-1))){
			if(scrolling && ptinrect(mc->xy, scrollr) != lit){
				lit = !lit;
				menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
			}
			if(scrolling && ptinrect(mc->xy, scrollr)){
				noff = ((mc->xy.y-scrollr.min.y)*nitem)/Dy(scrollr);
				noff -= nitemdrawn/2;
				if(noff < 0)
					noff = 0;
				if(noff > nitem-nitemdrawn)
					noff = nitem-nitemdrawn;
				if(noff != off){
					off = noff;
					setgap(off, nitemdrawn);
					menupaint(b, menu, textr, off, nitemdrawn);
					menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
				}
			}
			readmouse(mc);
		}
		if(scrolling && lit){
			lit = 0;
			menuscrollpaint(b, scrollr, off, nitem, nitemdrawn, lit);
		}
	}
	/* another button with it cancels */
	if(mc->buttons != 0)
		lasti = -1;
	/*
	 * let go where it went down: a tap, which picks nothing.  A
	 * menu of button 1 stays for a tap of button 1 on an item, a tap
	 * elsewhere or another button putting it away; one of button 2
	 * or 3 goes at once, so a quick click neither sticks nor picks
	 * the item it came up on again.  Held longer than a tap, they
	 * pick that item.  A touch screen lets go where the finger is
	 * (p1), not where moveto() put it
	 */
	if(!tapped && but != 1 && mc->buttons == 0 && near(mc->xy, p0, p1)
	&& mc->msec-t0 < Ttap)
		lasti = -1;
	else if(!tapped && mc->buttons == 0 && near(mc->xy, p0, p1) && but == 1){
		tapped = 1;
		here = tapwait(mc) && mc->buttons == 1 && ptinrect(mc->xy, menur);
		/*
		 * a second tap of button 1 where the first was puts it
		 * away, as a button tapped twice: the item there, under
		 * the first tap, is not picked by it
		 */
		if(but == 1 && (ptinrect(mc->xy, menuaway) || near(mc->xy, p0, p1)))
			here = 0;
		if(here){
			but = 1;
			if(lasti >= 0)
				paintitem(b, menu, textr, off, lasti, 0, nil, save);
			lasti = menusel(textr, mc->xy);
			goto Again;
		}
		lasti = -1;
	}
	if(b != screen)
		freeimage(b);
	freeimage(save);
	replclipr(screen, 0, sc);
	flushimage(display, 1);
	/* cancelled: a button still down is no new click */
	while(mc->buttons)
		readmouse(mc);
	menupick = 1<<(but-1);
	if(lasti >= 0){
		menu->lasthit = lasti+off;
		return menu->lasthit;
	}
	return -1;
}
