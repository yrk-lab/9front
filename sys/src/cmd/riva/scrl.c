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

static Image *scrtmp;

static
Image*
scrtemps(void)
{
	int h;

	if(scrtmp == nil){
		h = BIG*Dy(screen->r);
		scrtmp = allocimage(display, Rect(0, 0, 32, h), screen->chan, 0, DNofill);
	}
	return scrtmp;
}

void
freescrtemps(void)
{
	if(scrtmp){
		freeimage(scrtmp);
		scrtmp = nil;
	}
}

static
Rectangle
scrpos(Rectangle r, uint p0, uint p1, uint tot)
{
	Rectangle q;
	int h;

	q = r;
	h = q.max.y-q.min.y;
	if(tot == 0)
		return q;
	if(tot > 1024*1024){
		tot>>=10;
		p0>>=10;
		p1>>=10;
	}
	if(p0 > 0)
		q.min.y += h*p0/tot;
	if(p1 < tot)
		q.max.y -= h*(tot-p1)/tot;
	if(q.max.y < q.min.y+2){
		if(q.min.y+2 <= r.max.y)
			q.max.y = q.min.y+2;
		else
			q.min.y = q.max.y-2;
	}
	return q;
}

/* a mask of alpha a, made once */
static Image*
alpha(Image **m, int a)
{
	if(*m == nil)
		*m = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, a*0x01010101);
	return *m;
}

/*
 * no band: a rule at the right, and the thumb a narrow bar
 * outlined in the window's border gradient; in hold mode the rule
 * and the thumb are tinted with the hold colour too
 */
void
wscrdraw(Window *w)
{
	static Image *rule, *thumb;
	Rectangle r, r1, r2, t;
	Image *b;

	b = scrtemps();
	if(b == nil || w->i == nil)
		return;
	r = w->scrollr;
	r1 = r;
	r1.min.x = 0;
	r1.max.x = Dx(r);
	r2 = scrpos(r1, w->org, w->org+w->nchars, w->nr);
	if(!eqrect(r2, w->lastsr)){
		w->lastsr = r2;
		/* move r1, r2 to (0,0) to avoid clipping */
		r2 = rectsubpt(r2, r1.min);
		r1 = rectsubpt(r1, r1.min);
		draw(b, r1, role[DBack], nil, ZP);
		t = Rect(r1.max.x-1, r1.min.y, r1.max.x, r1.max.y);
		draw(b, t, role[DBorder], nil, ZP);
		if(w->holding)
			draw(b, t, role[DHold], alpha(&rule, 0x99), ZP);
		t = Rect(r1.min.x+2, r2.min.y, r1.min.x+2+Thumbwid, r2.max.y);
		gradfill(b, t, wgrad(w), t);
		if(Dy(t) > 2){
			draw(b, insetrect(t, 1), role[DBackalt], nil, ZP);
			if(w->holding)
				draw(b, insetrect(t, 1), role[DHold], alpha(&thumb, 0x40), ZP);
		}
		draw(w->i, r, b, nil, Pt(0, r1.min.y));
	}
}

void
wscrsleep(Window *w, uint dt)
{
	Timer	*timer;
	int y, b;
	static Alt alts[3];

	if(display->bufp > display->buf)
		flushimage(display, 1);
	timer = timerstart(dt);
	y = w->mc.xy.y;
	b = w->mc.buttons;
	alts[0].c = timer->c;
	alts[0].v = nil;
	alts[0].op = CHANRCV;
	alts[1].c = w->mc.c;
	alts[1].v = &w->mc.Mouse;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	for(;;)
		switch(alt(alts)){
		case 0:
			timerstop(timer);
			return;
		case 1:
			if(abs(w->mc.xy.y-y)>2 || w->mc.buttons!=b){
				timercancel(timer);
				return;
			}
			break;
		}
}

void
wscroll(Window *w, int but)
{
	uint p0, oldp0;
	Rectangle s;
	int y, my, h, first;
	ulong lastmsec, delay;

	lastmsec = w->mc.msec;
	s = insetrect(w->scrollr, 1);
	h = s.max.y-s.min.y;
	oldp0 = ~0;
	first = TRUE;
	do{
		my = w->mc.xy.y;
		if(my < s.min.y)
			my = s.min.y;
		if(my >= s.max.y)
			my = s.max.y;
		if(but == 2){
			y = my;
			if(y > s.max.y-2)
				y = s.max.y-2;
			if(w->nr > 1024*1024)
				p0 = ((w->nr>>10)*(y-s.min.y)/h)<<10;
			else
				p0 = w->nr*(y-s.min.y)/h;
			if(oldp0 != p0)
				wsetorigin(w, p0, FALSE);
			oldp0 = p0;
			readmouse(&w->mc);
			continue;
		}
		if(but == 1 || but == 4){
			y = max(1, (my-s.min.y)/w->font->height);
			p0 = wbacknl(w, w->org, y);
		}else{
			y = max(my, s.min.y+w->font->height);
			p0 = w->org+frcharofpt(w, Pt(s.max.x, y));
		}
		if(oldp0 != p0)
			wsetorigin(w, p0, TRUE);
		oldp0 = p0;
		/* debounce */
		if(first){
			if(display->bufp > display->buf)
				flushimage(display, 1);
			if(but > 3)
				return;
			nbrecv(w->mc.c, &w->mc.Mouse);
			delay = 200;
			first = FALSE;
		}else
			delay = 100;
		if(w->mc.msec - lastmsec < delay)
			wscrsleep(w, delay - w->mc.msec + lastmsec);
		lastmsec = w->mc.msec;
	}while(w->mc.buttons & (1<<(but-1)));
	while(w->mc.buttons)
		readmouse(&w->mc);
}
