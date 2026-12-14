#include <u.h>
#include <libc.h>
#include <draw.h>

/*
 * A gradient, and the scroll bar drawn as riva draws its windows',
 * for every program's to look the same.
 */

enum
{
	Nramp	= 4,	/* ramps kept, by height */
	Thumbwid	= 7,
};

static Image	*ramp[Nramp];
static int	nextramp;
static Image	*holdrule, *holdthumb;

/* a GREY8 mask, 1 wide and replicated across, from 0 at the top to 255 at h-1 */
static Image*
getramp(Display *d, int h)
{
	Image *m;
	uchar *b;
	int i, y;

	for(i=0; i<Nramp; i++)
		if(ramp[i] != nil && Dy(ramp[i]->r) == h)
			return ramp[i];
	m = allocimage(d, Rect(0, 0, 1, h), GREY8, 1, DNofill);
	if(m == nil)
		return nil;
	replclipr(m, 1, Rect(-0x3FFFFFF, 0, 0x3FFFFFF, h));
	b = malloc(h);
	if(b == nil){
		freeimage(m);
		return nil;
	}
	for(y=0; y<h; y++)
		b[y] = h>1? y*255/(h-1) : 0;
	loadimage(m, m->r, b, h);
	free(b);
	freeimage(ramp[nextramp]);
	ramp[nextramp] = m;
	nextramp = (nextramp+1) % Nramp;
	return m;
}

/* fill r of dst with top at its top fading to bot at its bottom */
void
drawgrad(Image *dst, Rectangle r, Image *top, Image *bot)
{
	Image *m;

	draw(dst, r, top, nil, ZP);
	m = getramp(dst->display, Dy(r));
	if(m == nil)
		return;
	draw(dst, r, bot, m, ZP);
}

static Image*
alpha(Display *d, Image **m, int a)
{
	if(*m == nil)
		*m = allocimage(d, Rect(0, 0, 1, 1), GREY8, 1, a<<24 | a<<16 | a<<8 | 0xFF);
	return *m;
}

/*
 * The scroll bar in column r: the column is bg, the text's own
 * background, cut from the text by a 1 px border rule at its right;
 * the thumb, at thumb's height, is a 7 px rounded bar in backalt
 * with a 1 px outline graded down it, lit (thumb, with a stronger
 * outline) where typing goes, and tinted with the hold colour in
 * hold mode.
 */
void
drawscroll(Image *b, Rectangle r, Rectangle thumb, Image *bg, int style)
{
	Display *d;
	Image **t;
	Rectangle rr;

	d = b->display;
	t = d->theme;
	draw(b, r, bg, nil, ZP);
	rr = Rect(r.max.x-1, r.min.y, r.max.x, r.max.y);
	draw(b, rr, t[DBorder], nil, ZP);
	if(style == Held)
		draw(b, rr, t[DHold], alpha(d, &holdrule, 0x99), ZP);
	thumb.min.x = r.min.x+2;
	thumb.max.x = thumb.min.x+Thumbwid;
	if(thumb.max.x > r.max.x-2)	/* a narrow column */
		thumb.max.x = r.max.x-2;
	if(rectclip(&thumb, r))
		drawthumb(b, thumb, bg, style);
}

/*
 * the thumb alone: a bar in backalt, or thumb when lit, with a
 * 1 px outline graded down it, its corners cut round to bg
 */
void
drawthumb(Image *b, Rectangle thumb, Image *bg, int style)
{
	Display *d;
	Image **t, *top, *bot, *fill;
	Rectangle rr;

	if(Dx(thumb) < 1 || Dy(thumb) < 1)
		return;
	d = b->display;
	t = d->theme;
	fill = t[DBackalt];
	switch(style){
	case Lit:
		top = t[DOutlinehi];
		bot = t[DThumbedge];
		fill = t[DThumb];
		break;
	case Held:
		top = t[DHold];
		bot = t[DSelect];
		break;
	default:
		top = t[DOutline];
		bot = t[DOutlinelo];
	}
	drawgrad(b, thumb, top, bot);
	if(Dx(thumb) <= 2 || Dy(thumb) <= 2)
		return;
	rr = insetrect(thumb, 1);
	draw(b, rr, fill, nil, ZP);
	if(style == Held)
		draw(b, rr, t[DHold], alpha(d, &holdthumb, 0x40), ZP);
	if(Dx(thumb) < 6 || Dy(thumb) < 6)
		return;
	/* round the corners */
	draw(b, Rect(thumb.min.x, thumb.min.y, thumb.min.x+1, thumb.min.y+1), bg, nil, ZP);
	draw(b, Rect(thumb.max.x-1, thumb.min.y, thumb.max.x, thumb.min.y+1), bg, nil, ZP);
	draw(b, Rect(thumb.min.x, thumb.max.y-1, thumb.min.x+1, thumb.max.y), bg, nil, ZP);
	draw(b, Rect(thumb.max.x-1, thumb.max.y-1, thumb.max.x, thumb.max.y), bg, nil, ZP);
}
