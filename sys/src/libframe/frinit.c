#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <mouse.h>
#include <frame.h>

void
frinit(Frame *f, Rectangle r, Font *ft, Image *b, Image *cols[NCOL])
{
	f->font = ft;
	f->display = b->display;
	f->maxtab = 8*stringwidth(ft, "0");
	f->nbox = 0;
	f->nalloc = 0;
	f->nchars = 0;
	f->nlines = 0;
	f->p0 = 0;
	f->p1 = 0;
	f->box = nil;
	f->lastlinefull = 0;
	if(cols != nil)
		memmove(f->cols, cols, sizeof f->cols);
	else if(f->cols[BACK] == nil && f->display->theme[DBack] != nil){
		/* the theme's colours */
		f->cols[BACK] = f->display->theme[DBack];
		f->cols[HIGH] = f->display->theme[DSelect];
		f->cols[BORD] = f->display->theme[DBorder];
		f->cols[TEXT] = f->display->theme[DText];
		f->cols[HTEXT] = f->display->theme[DText];
	}
	frsetrects(f, r, b);
	/* a new font (a move to a display of another dpi) needs a new tick */
	if(f->cols[BACK]!=nil && (f->tick==nil || Dy(f->tick->r)!=ft->height))
		frinittick(f);
}

void
frinittick(Frame *f)
{
	Image *b;
	Font *ft;
	Rectangle r;

	b = f->display->screenimage;
	ft = f->font;
	freeimage(f->tick);
	freeimage(f->tickback);
	freeimage(f->tickhalo);
	freeimage(f->tickgrad);
	/*
	 * the tick: a 1 px stem with ends 3 px wide and 2 tall, in a
	 * 1 px halo of the background; the masks and images are
	 * FRTICKW+2 wide, the halo's column on each side
	 */
	r = Rect(0, 0, FRTICKW+2, ft->height);
	f->tick = allocimage(f->display, r, GREY1, 0, DBlack);
	f->tickhalo = allocimage(f->display, r, GREY1, 0, DBlack);
	f->tickback = allocimage(f->display, r, b->chan, 0, DNofill);
	f->tickgrad = allocimage(f->display, r, b->chan, 0, DNofill);
	if(f->tick==nil || f->tickhalo==nil || f->tickback==nil || f->tickgrad==nil){
		freeimage(f->tick);
		freeimage(f->tickhalo);
		freeimage(f->tickback);
		freeimage(f->tickgrad);
		f->tick = nil;
		f->tickhalo = nil;
		f->tickback = nil;
		f->tickgrad = nil;
		return;
	}
	draw(f->tick, Rect(2, 0, 3, ft->height), display->white, nil, ZP);
	draw(f->tick, Rect(1, 0, 4, 2), display->white, nil, ZP);
	draw(f->tick, Rect(1, ft->height-2, 4, ft->height), display->white, nil, ZP);
	draw(f->tickhalo, Rect(1, 0, 4, ft->height), display->white, nil, ZP);
	draw(f->tickhalo, Rect(0, 0, 5, 3), display->white, nil, ZP);
	draw(f->tickhalo, Rect(0, ft->height-3, 5, ft->height), display->white, nil, ZP);
}

/*
 * The room to keep on both sides of the text, that letters may reach
 * into.  An italic letter reaches at most .4 of an m out of its cell.
 */
int
frmargin(Font *ft)
{
	return (stringwidth(ft, "m")+1)/2;
}

void
frsetrects(Frame *f, Rectangle r, Image *b)
{
	int m;

	f->b = b;
	f->entire = r;
	f->r = r;
	m = frmargin(f->font);
	if(Dx(r) > 4*m){
		f->r.min.x += m;
		f->r.max.x -= m;
	}
	f->r.max.y -= (r.max.y-r.min.y)%f->font->height;
	f->maxlines = (r.max.y-r.min.y)/f->font->height;
}

void
frclear(Frame *f, int freeall)
{
	if(f->nbox)
		_frdelbox(f, 0, f->nbox-1);
	if(f->box != nil)
		free(f->box);
	if(freeall){
		freeimage(f->tick);
		freeimage(f->tickback);
		freeimage(f->tickhalo);
		freeimage(f->tickgrad);
		f->tick = nil;
		f->tickback = nil;
		f->tickhalo = nil;
		f->tickgrad = nil;
	}
	f->box = nil;
	f->ticked = 0;
}
