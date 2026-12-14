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
	if(f->tick==nil && f->cols[BACK]!=nil)
		frinittick(f);
}

void
frinittick(Frame *f)
{
	Image *b;
	Font *ft;

	b = f->display->screenimage;
	ft = f->font;
	if(f->tick != nil)
		freeimage(f->tick);
	f->tick = allocimage(f->display, Rect(0, 0, FRTICKW, ft->height), b->chan, 0, DWhite);
	if(f->tick == nil)
		return;
	if(f->tickback)
		freeimage(f->tickback);
	f->tickback = allocimage(f->display, f->tick->r, b->chan, 0, DWhite);
	if(f->tickback == nil){
		freeimage(f->tick);
		f->tick = nil;
		return;
	}
	/* background color */
	draw(f->tick, f->tick->r, display->black, nil, ZP);
	/* vertical line */
	draw(f->tick, Rect(FRTICKW/2, 0, FRTICKW/2+1, ft->height), display->white, nil, ZP);
	/* a bar on each end */
	draw(f->tick, Rect(0, 0, FRTICKW, 2), display->white, nil, ZP);
	draw(f->tick, Rect(0, ft->height-2, FRTICKW, ft->height), display->white, nil, ZP);
}

void
frsetrects(Frame *f, Rectangle r, Image *b)
{
	f->b = b;
	f->entire = r;
	f->r = r;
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
		f->tick = nil;
		f->tickback = nil;
	}
	f->box = nil;
	f->ticked = 0;
}
