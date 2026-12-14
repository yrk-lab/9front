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
 * At Glance: the current desktop's windows as tiles in a grid.
 * A click on a tile makes it current; Esc or the eye leaves.
 */

/* draw src's rectangle sr into dr of dst, scaled by point sampling */
static void
shrink(Image *dst, Rectangle dr, Image *src, Rectangle sr)
{
	Image *t;
	int x, y, dx, dy;

	dx = Dx(dr);
	dy = Dy(dr);
	if(dx <= 0 || dy <= 0)
		return;
	t = allocimage(display, Rect(0, 0, dx, Dy(sr)), screen->chan, 0, DNofill);
	if(t == nil)
		return;
	for(x=0; x<dx; x++)
		draw(t, Rect(x, 0, x+1, Dy(sr)), src, nil, Pt(sr.min.x+x*Dx(sr)/dx, sr.min.y));
	for(y=0; y<dy; y++)
		draw(dst, Rect(dr.min.x, dr.min.y+y, dr.max.x, dr.min.y+y+1), t, nil, Pt(0, y*Dy(sr)/dy));
	freeimage(t);
}

void
glance(void)
{
	Window *v[Maxwin], *w, *pick;
	Rectangle tr[Maxwin], a, r;
	Image *o;
	Channel *k;
	Point p;
	int i, n, cols, rows, cw, ch, dw, dh, sw, sh, len;
	char *s;
	Rune c;
	Alt alts[3];

	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++){
		w = window[i];
		if(!w->deleted && w != wkeyboard && w->desk == curdesk && Dx(w->screenr) > 0)
			v[n++] = w;
	}
	if(n == 0)
		return;
	qsort(v, n, sizeof v[0], wtopcmp);
	o = allocwindow(wscreen, deskr, Refbackup, DNofill);
	if(o == nil)
		return;
	riosetcursor(nil);
	draw(o, deskr, role[DDesk], nil, ZP);
	for(cols=1; cols*cols<n; cols++)
		;
	rows = (n+cols-1)/cols;
	a = insetrect(deskr, 24);
	cw = Dx(a)/cols;
	ch = Dy(a)/rows;
	for(i=0; i<n; i++){
		w = v[i];
		r = w->screenr;
		/* at most a third of the desktop each way */
		dw = min(cw-48, Dx(deskr)/3);
		dh = min(ch-40-font->height, Dy(deskr)/3);
		if(Dx(r)*dh > Dy(r)*dw){
			sw = dw;
			sh = Dy(r)*dw/Dx(r);
		}else{
			sh = dh;
			sw = Dx(r)*dh/Dy(r);
		}
		if(sw > Dx(r) || sh > Dy(r)){
			sw = Dx(r);
			sh = Dy(r);
		}
		p.x = a.min.x + (i%cols)*cw + cw/2;
		p.y = a.min.y + (i/cols)*ch + (ch-font->height-8)/2;
		tr[i] = Rect(p.x-sw/2, p.y-sh/2, p.x-sw/2+sw, p.y-sh/2+sh);
		shrink(o, tr[i], w->i, r);
		border(o, insetrect(tr[i], -1), 1, role[DBorder], ZP);
		if(w == input)
			border(o, insetrect(tr[i], -4), 3, role[DFocus], ZP);
		s = w->label;
		len = strlen(s);
		while(len > 0 && stringnwidth(font, s, len) > cw-16)
			len--;
		stringn(o, Pt(p.x-stringnwidth(font, s, len)/2, tr[i].max.y+8), role[DTextdim], ZP, font, s, len);
	}
	topwindow(bar);
	flushimage(display, 1);

	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	pick = nil;
	for(;;){
		if(alt(alts) == 1){
			c = 0;
			if(*s == 'c')
				chartorune(&c, s+1);
			free(s);
			if(c == Kesc)
				break;
			continue;
		}
		if((mouse->buttons & 1) == 0)
			continue;
		if(ptinrect(mouse->xy, eyer))
			break;
		for(i=0; i<n; i++)
			if(ptinrect(mouse->xy, tr[i]))
				break;
		if(i < n){
			pick = v[i];
			break;
		}
	}
	kbdgrab = nil;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	freeimage(o);
	flushimage(display, 1);
	while(mouse->buttons)
		readmouse(mousectl);
	for(i=0; i<nwindow; i++)
		if(window[i] == pick)
			wmakecurrent(pick);
}
