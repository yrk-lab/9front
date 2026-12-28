#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <mouse.h>
#include <frame.h>

#define	min(a, b)	((a) < (b)? (a) : (b))
#define	max(a, b)	((a) > (b)? (a) : (b))

/*
 * A letter's ink can reach out of its cell, over the letters on
 * either side: an italic f does so on both.  So text is painted by
 * area, not by letter.  Whatever has to change, the area is cleared
 * and all ink that falls in it is drawn, its neighbours' too, cut at
 * the area's edges.  A selection's edge is the edge of an area: a
 * letter that reaches over it has the colours of the side it is on.
 */

/* draw what box b, at pt, has in clip */
static void
boxpaint(Frame *f, Point pt, Frbox *b, Rectangle clip, Image *text)
{
	char *s, *e;
	int n, w, x, min, max, end;
	Rune r;

	/* no letter reaches farther out than this */
	min = clip.min.x - f->font->height;
	max = clip.max.x + f->font->height;
	end = pt.x + b->wid;
	if(end<=min || pt.x>=max || !rectclip(&clip, f->b->clipr))
		return;
	s = (char*)b->ptr;
	n = b->nrune;
	while(n > 1){
		w = stringnwidth(f->font, s, 1);
		if(pt.x+w > min)
			break;
		pt.x += w;
		s += chartorune(&r, s);
		n--;
	}
	if(end > max){
		n = 0;
		for(e=s, x=pt.x; *e!=0 && x<max; n++){
			x += stringnwidth(f->font, e, 1);
			e += chartorune(&r, e);
		}
	}
	_string(f->b, pt, text, ZP, f->font, s, nil, n, clip, nil, ZP, SoverD);
}

/*
 * The parts of the line at y that are in the area from p0 to p1: the
 * text there, the left margin if the area has the line's beginning,
 * and the right margin if it goes on to the next line.
 */
enum{
	Text,
	Left,
	Right,
	NPART
};

static Rectangle
linepart(Frame *f, Point p0, Point p1, int y, int part)
{
	Rectangle r;

	r = Rect(f->r.min.x, y, f->r.max.x, y+f->font->height);
	if(y == p0.y)
		r.min.x = p0.x;
	if(y == p1.y)
		r.max.x = p1.x;
	if(part == Left){
		if(r.min.x==f->r.min.x && r.min.x<r.max.x)
			r.min.x = f->entire.min.x;
		else
			r.min.x = f->r.min.x;
		r.max.x = f->r.min.x;
	}else if(part == Right){
		r.min.x = f->r.max.x;
		r.max.x = y<p1.y? f->entire.max.x : f->r.max.x;
	}
	return r;
}

/*
 * Paint the area from p0 to p1, in reading order.  The left margin
 * has only ink that reaches into it: it is never part of a selection,
 * whose left edge is straight that way.  The right one stands for the
 * line's end, and is part of a selection that has that.
 */
void
_frpaint(Frame *f, Point p0, Point p1, Image *back, Image *text)
{
	Frbox *b;
	Point pt;
	Rectangle r;
	int i, y;

	p0.x = min(p0.x, f->r.max.x);
	p1.x = min(p1.x, f->r.max.x);
	if(p1.y >= f->r.max.y)
		p1 = Pt(f->r.min.x, f->r.max.y);
	for(y=p0.y; y<=p1.y; y+=f->font->height)
		for(i=0; i<NPART; i++){
			r = linepart(f, p0, p1, y, i);
			if(r.min.x < r.max.x)
				draw(f->b, r, i==Left? f->cols[BACK] : back, nil, r.min);
		}
	pt = f->r.min;
	for(b=f->box; b<f->box+f->nbox; b++){
		_frcklinewrap(f, &pt, b);
		if(pt.y > p1.y)
			break;
		if(b->nrune>0 && pt.y>=p0.y)
			for(i=0; i<NPART; i++){
				r = linepart(f, p0, p1, pt.y, i);
				if(r.min.x < r.max.x)
					boxpaint(f, pt, b, r, i==Left? f->cols[TEXT] : text);
			}
		_fradvance(f, &pt, b);
	}
}

static int
before(Point p, Point q)
{
	return p.y<q.y || p.y==q.y && p.x<q.x;
}

/*
 * Where an area that ends at character p ends: at the next line if a
 * wrapped line does, also when that line has no room in the frame.
 */
static Point
areaend(Frame *f, ulong p)
{
	Point pt;

	pt = frptofchar(f, p);
	if(p>=f->nchars && f->lastlinefull && pt.x>f->r.min.x)
		pt = Pt(f->r.min.x, pt.y+f->font->height);
	return pt;
}

/*
 * The text from p0 to p1 has changed: paint it, and as far to both
 * sides as its ink, old or new, can reach, in the selection's colours.
 */
void
_frrepaint(Frame *f, Point p0, Point p1)
{
	Point s0, s1;

	p0.x = max(p0.x-f->font->height, f->r.min.x);
	p1.x += f->font->height;
	if(p1.x >= f->r.max.x)		/* the line's end, too */
		p1 = Pt(f->r.min.x, p1.y+f->font->height);
	s0 = s1 = p1;
	if(f->p0 < f->p1){
		s0 = frptofchar(f, f->p0);
		s1 = areaend(f, f->p1);
		if(before(s0, p0))
			s0 = p0;
		if(before(p1, s0))
			s0 = p1;
		if(before(s1, s0))
			s1 = s0;
		if(before(p1, s1))
			s1 = p1;
	}
	_frpaint(f, p0, s0, f->cols[BACK], f->cols[TEXT]);
	_frpaint(f, s0, s1, f->cols[HIGH], f->cols[HTEXT]);
	_frpaint(f, s1, p1, f->cols[BACK], f->cols[TEXT]);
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
	pt1 = areaend(f, p1);
	_frpaint(f, pt, pt1, back, text);
	if(p1 >= f->nchars)	/* what the last letter has past the end */
		_frpaint(f, pt1, Pt(f->r.min.x, pt1.y+f->font->height), f->cols[BACK], f->cols[TEXT]);
	return pt1;
}

void
frredraw(Frame *f)
{
	int ticked;
	Point pt;

	if(f->p0 == f->p1){
		ticked = f->ticked;
		if(ticked)
			frtick(f, frptofchar(f, f->p0), 0);
		frdrawsel0(f, frptofchar(f, 0), 0, f->nchars, f->cols[BACK], f->cols[TEXT]);
		if(ticked)
			frtick(f, frptofchar(f, f->p0), 1);
		return;
	}

	pt = frptofchar(f, 0);
	pt = frdrawsel0(f, pt, 0, f->p0, f->cols[BACK], f->cols[TEXT]);
	pt = frdrawsel0(f, pt, f->p0, f->p1, f->cols[HIGH], f->cols[HTEXT]);
	pt = frdrawsel0(f, pt, f->p1, f->nchars, f->cols[BACK], f->cols[TEXT]);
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
