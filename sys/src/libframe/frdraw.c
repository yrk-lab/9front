#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <mouse.h>
#include <frame.h>

/*
 * A letter's ink can reach out of its cell, over the letters on
 * either side: an italic f does so on both.  So text is painted by
 * area, not by letter: the area is cleared, and all that falls in it
 * is drawn, cut at its edges.
 */

/* paint what is in r, a piece of one line */
static void
paintrect(Frame *f, Rectangle r, Image *back, Image *text)
{
	Frbox *b;
	Point pt;

	if(!rectclip(&r, f->b->clipr))
		return;
	draw(f->b, r, back, nil, r.min);
	pt = f->r.min;
	for(b = f->box; b < f->box + f->nbox; b++){
		_frcklinewrap(f, &pt, b);
		if(pt.y > r.min.y)
			break;
		if(pt.y == r.min.y && b->nrune > 0)
			_string(f->b, pt, text, ZP, f->font, (char*)b->ptr, nil, b->nrune, r, nil, ZP, SoverD);
		_fradvance(f, &pt, b);
	}
}

/*
 * Paint the line at p from there to x.  The left margin comes with
 * the line's beginning, but is never part of a selection.
 */
static void
paintline(Frame *f, Point p, int x, Image *back, Image *text)
{
	Rectangle r;

	if(p.x >= x || p.y >= f->r.max.y)
		return;
	r = Rect(p.x, p.y, x, p.y+f->font->height);
	paintrect(f, r, back, text);
	if(p.x == f->r.min.x){
		r.min.x = f->entire.min.x;
		r.max.x = f->r.min.x;
		paintrect(f, r, f->cols[BACK], f->cols[TEXT]);
	}
}

/*
 * Paint from p0 to p1, in reading order.  The right margin stands
 * for the end of a line, and is painted with it.
 */
static void
paint(Frame *f, Point p0, Point p1, Image *back, Image *text)
{
	while(p0.y < p1.y){
		paintline(f, p0, f->entire.max.x, back, text);
		p0 = Pt(f->r.min.x, p0.y+f->font->height);
	}
	paintline(f, p0, p1.x, back, text);
}

/* where the text up to p ends: on the next line, if it wraps after p */
static Point
endofchar(Frame *f, ulong p)
{
	Point pt;

	pt = frptofchar(f, p);
	if(p >= f->nchars && f->lastlinefull && pt.x > f->r.min.x)
		pt = Pt(f->r.min.x, pt.y+f->font->height);
	return pt;
}

/* p, or the end of p0 to p1 that it is beyond */
static Point
clamp(Point p, Point p0, Point p1)
{
	if(p.y < p0.y || p.y == p0.y && p.x < p0.x)
		return p0;
	if(p.y > p1.y || p.y == p1.y && p.x > p1.x)
		return p1;
	return p;
}

/*
 * The text from p0 to p1 has changed: paint it, and as far to both
 * sides as a letter can reach, with the selection.
 */
void
_frrepaint(Frame *f, Point p0, Point p1)
{
	Point s0, s1;

	p0.x -= f->font->height;
	if(p0.x < f->r.min.x)
		p0.x = f->r.min.x;
	p1.x += f->font->height;
	if(p1.x >= f->r.max.x)
		p1 = Pt(f->r.min.x, p1.y+f->font->height);
	paint(f, p0, p1, f->cols[BACK], f->cols[TEXT]);
	if(f->p0 < f->p1){
		s0 = clamp(frptofchar(f, f->p0), p0, p1);
		s1 = clamp(endofchar(f, f->p1), p0, p1);
		paint(f, s0, s1, f->cols[HIGH], f->cols[HTEXT]);
	}
}

void
frdrawsel(Frame *f, Point pt, ulong p0, ulong p1, int issel)
{
	Image *back, *text;

	if(f->ticked)
		frtick(f, frptofchar(f, f->p0), 0);

	if(p0 == p1){
		frtick(f, pt, issel);
		return;
	}

	if(issel){
		back = f->cols[HIGH];
		text = f->cols[HTEXT];
	}else{
		back = f->cols[BACK];
		text = f->cols[TEXT];
	}

	frdrawsel0(f, pt, p0, p1, back, text);
}

Point
frdrawsel0(Frame *f, Point pt, ulong p0, ulong p1, Image *back, Image *text)
{
	Point pt1;

	if(p0 >= p1)
		return pt;
	pt1 = endofchar(f, p1);
	paint(f, pt, pt1, back, text);
	if(p1 >= f->nchars)	/* the last letter's ink past the end */
		paint(f, pt1, Pt(f->r.min.x, pt1.y+f->font->height), f->cols[BACK], f->cols[TEXT]);
	return pt1;
}

void
frredraw(Frame *f)
{
	int ticked;

	ticked = f->ticked;
	if(ticked)
		frtick(f, frptofchar(f, f->p0), 0);
	_frrepaint(f, f->r.min, Pt(f->r.min.x, f->r.max.y));
	if(ticked)
		frtick(f, frptofchar(f, f->p0), 1);
}

static void tickcolours(Frame*);

void
frtick(Frame *f, Point pt, int ticked)
{
	Rectangle r;

	if(f->ticked==ticked || f->tick==nil || !ptinrect(pt, f->r))
		return;
	pt.x -= 2;	/* looks best just left of where requested, and the halo */
	r = Rect(pt.x, pt.y, pt.x+FRTICKW+2, pt.y+f->font->height);
	/* can go into left border but not right */
	if(r.max.x > f->r.max.x)
		r.max.x = f->r.max.x;
	if(ticked){
		draw(f->tickback, f->tickback->r, f->b, nil, pt);
		tickcolours(f);
		gendraw(f->b, r, f->cols[BACK], r.min, f->tickhalo, ZP);
		draw(f->b, r, f->tickgrad, f->tick, ZP);
	}else
		draw(f->b, r, f->tickback, nil, ZP);
	f->ticked = ticked;
}

/*
 * the tick's colours, graded down it as the window border is:
 * lit where typing goes, dimmed elsewhere, the hold colours in
 * hold mode; from the theme each time, so a switch needs nothing
 */
static void
tickcolours(Frame *f)
{
	Image **t;

	t = f->display->theme;
	switch(f->tickstyle){
	case Dimmed:
		drawgrad(f->tickgrad, f->tickgrad->r, t[DOutline], t[DOutlinelo]);
		break;
	case Held:
		drawgrad(f->tickgrad, f->tickgrad->r, t[DHold], t[DSelect]);
		break;
	default:
		drawgrad(f->tickgrad, f->tickgrad->r, t[DText], t[DOutlinehi]);
	}
}

Point
_frdraw(Frame *f, Point pt)
{
	Frbox *b;
	int nb, n;

	for(b=f->box,nb=0; nb<f->nbox; nb++, b++){
		_frcklinewrap0(f, &pt, b);
		if(pt.y == f->r.max.y){
			f->nchars -= _frstrlen(f, nb);
			_frdelbox(f, nb, f->nbox-1);
			break;
		}
		if(b->nrune > 0){
			n = _frcanfit(f, pt, b);
			if(n == 0)
				drawerror(f->display, "_frcanfit==0");
			if(n != b->nrune){
				_frsplitbox(f, nb, n);
				b = &f->box[nb];
			}
			pt.x += b->wid;
		}else{
			if(b->bc == '\n'){
				pt.x = f->r.min.x;
				pt.y+=f->font->height;
			}else
				pt.x += _frnewwid(f, pt, b);
		}
	}
	return pt;
}

int
_frstrlen(Frame *f, int nb)
{
	int n;

	for(n=0; nb<f->nbox; nb++)
		n += NRUNE(&f->box[nb]);
	return n;
}
