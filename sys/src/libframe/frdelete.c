#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <mouse.h>
#include <frame.h>

int
frdelete(Frame *f, ulong p0, ulong p1)
{
	Point pt0, pt1, pt2, ppt0, opt0;
	Frbox *b;
	int n0, n1, n, atend;
	Rectangle r;
	int nn0;

	if(p0>=f->nchars || p0==p1 || f->b==nil)
		return 0;
	if(p1 > f->nchars)
		p1 = f->nchars;
	n0 = _frfindbox(f, 0, 0, p0);
	if(n0 == f->nbox)
		drawerror(f->display, "off end in frdelete");
	n1 = _frfindbox(f, n0, p0, p1);
	pt0 = _frptofcharnb(f, p0, n0);
	pt1 = frptofchar(f, p1);
	if(f->p0 == f->p1)
		frtick(f, frptofchar(f, f->p0), 0);
	nn0 = n0;
	ppt0 = pt0;
	opt0 = pt0;
	_frfreebox(f, n0, n1-1);
	f->modified = 1;

	/*
	 * Invariants:
	 *  - pt0 points to beginning, pt1 points to end
	 *  - n0 is box containing beginning of stuff being deleted
	 *  - n1, b are box containing beginning of stuff to be kept after deletion
	 *  - f->p0 and f->p1 are not adjusted until after all deletion is done
	 */
	b = &f->box[n1];
	while(pt1.x!=pt0.x && n1<f->nbox){
		_frcklinewrap0(f, &pt0, b);
		_frcklinewrap(f, &pt1, b);
		if(b->nrune > 0){
			n = _frcanfit(f, pt0, b);
			if(n==0)
				drawerror(f->display, "_frcanfit==0");
			if(n != b->nrune){
				_frsplitbox(f, n1, n);
				b = &f->box[n1];
			}
		}
		_fradvance(f, &pt1, b);
		pt0.x += _frnewwid(f, pt0, b);
		f->box[n0++] = f->box[n1++];
		b++;
	}
	pt2 = _frptofcharptb(f, 32767, pt1, n1);	/* the end, as it was */
	if(pt2.y > f->r.max.y)
		drawerror(f->display, "frptofchar in frdelete");
	if(pt1.y!=pt0.y && n1<f->nbox){
		/*
		 * From here on the lines are as they were, but higher; what
		 * is before pt0 in the first of them is painted below.
		 */
		opt0.x = f->r.min.x;
		r = f->r;
		r.min.x -= FRBLEED;
		r.min.y = pt0.y;
		r.max.y = pt0.y + pt2.y+f->font->height - pt1.y;
		if(r.max.y > f->r.max.y-(pt1.y-pt0.y))
			r.max.y = f->r.max.y-(pt1.y-pt0.y);
		draw(f->b, r, f->b, nil, Pt(r.min.x, pt1.y));
	}
	atend = n1 == f->nbox;	/* nothing is left where it was */
	_frclosebox(f, n0, n1-1);
	if(nn0>0 && f->box[nn0-1].nrune>=0 && ppt0.x-f->box[nn0-1].wid>=(int)f->r.min.x){
		--nn0;
		ppt0.x -= f->box[nn0].wid;
	}
	_frclean(f, ppt0, nn0, n0<f->nbox-1? n0+1 : n0);
	if(f->p1 > p1)
		f->p1 -= p1-p0;
	else if(f->p1 > p0)
		f->p1 = p0;
	if(f->p0 > p1)
		f->p0 -= p1-p0;
	else if(f->p0 > p0)
		f->p0 = p0;
	f->nchars -= p1-p0;
	if(atend)
		_frrepaint(f, opt0, pt2);
	else{
		_frrepaint(f, opt0, pt0);
		if(pt1.y != pt0.y)
			_frrepaint(f, Pt(pt2.x, pt2.y-(pt1.y-pt0.y)), pt2);
	}
	if(f->p0 == f->p1)
		frtick(f, frptofchar(f, f->p0), 1);
	pt0 = frptofchar(f, f->nchars);
	n = f->nlines;
	f->nlines = (pt0.y-f->r.min.y)/f->font->height+(pt0.x>f->r.min.x);
	return n - f->nlines;
}
