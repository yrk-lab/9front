#include <u.h>
#include <libc.h>
#include <draw.h>

/*
 * The theme: one 1×1 replicated image per colour role.
 * The window system serves the roles as named images; a program
 * keeps its own copies in display->theme and repaints them in
 * place at each getwindow, so the pointers it holds stay good.
 * Without a window system that serves them the copies hold
 * the light theme below, which is plain Plan 9.
 */

char *themename[Nthemerole] = {
	[DDesk]		"desk",
	[DDeskmark]	"deskmark",
	[DBack]		"back",
	[DBackalt]	"backalt",
	[DText]		"text",
	[DTextdim]	"textdim",
	[DSelect]	"select",
	[DSelect2]	"select2",
	[DSelect3]	"select3",
	[DHold]		"hold",
	[DBorder]	"border",
	[DOutlinelo]	"outlinelo",
	[DOutline]	"outline",
	[DOutlinehi]	"outlinehi",
	[DFocus]	"focus",
	[DAlert]	"alert",
	[DGood]		"good",
	[DLink]		"link",
	[DShadow]	"shadow",
	[DBlend]	"blend",
	[DTint]		"tint",
	[DHint]		"hint",
	[DThumb]	"thumb",
	[DThumbedge]	"thumbedge",
	[DSelblend]	"selblend",
};

ulong themelight[Nthemerole] = {
	[DDesk]		0x777777FF,
	[DDeskmark]	0x6E6E6EFF,
	[DBack]		0xFFFFFFFF,
	[DBackalt]	0xF2F2EEFF,
	[DText]		0x000000FF,
	[DTextdim]	0x6A6A70FF,
	[DSelect]	0x9EEEEEFF,
	[DSelect2]	0xAA0000FF,
	[DSelect3]	0x006600FF,
	[DHold]		0x005DBBFF,
	[DBorder]	0x3A3A40FF,
	[DOutlinelo]	0x9ECACAFF,
	[DOutline]	0xBEE6E6FF,
	[DOutlinehi]	0x55AAAAFF,
	[DFocus]	0xFF8A00FF,
	[DAlert]	0xCC2222FF,
	[DGood]		0x228B22FF,
	[DLink]		0x0055CCFF,
	[DShadow]	0x00000050,
	[DBlend]	0xFFFFFFFF,
	[DTint]		0xFFFFFFFF,
	[DHint]		0x303030FF,
	[DThumb]	0xE0E6E6FF,
	[DThumbedge]	0x4A9696FF,
	[DSelblend]	0xCCCCCCFF,
};

typedef struct Mix Mix;
struct Mix
{
	Display	*d;
	Image	*i;
	ulong	col;
	int	base;
	int	alpha;
	Mix	*next;
};

static Mix *mixes;

static ulong
themechan(int r)
{
	switch(r){
	case DShadow:
		return RGBA32;
	case DBlend:
	case DTint:
	case DHint:
	case DSelblend:
		return GREY8;
	}
	return RGB24;
}

static void
paintmix(Mix *m)
{
	Image *t;

	t = allocimage(m->d, Rect(0,0,1,1), RGB24, 1, m->col);
	if(t == nil)
		return;
	draw(m->i, m->i->r, m->d->theme[m->base], nil, ZP);
	draw(m->i, m->i->r, t, m->d->theme[m->alpha], ZP);
	freeimage(t);
}

/*
 * read the theme the window system serves, if it does, and
 * repaint every mix; returns the number of roles it served
 */
int
themeload(Display *d)
{
	char buf[32];
	Image *n;
	Mix *m;
	int i, found;

	found = 0;
	for(i=0; i<Nthemerole; i++){
		if(d->theme[i] == nil){
			d->theme[i] = allocimage(d, Rect(0,0,1,1), themechan(i), 1, themelight[i]);
			if(d->theme[i] == nil)
				return -1;
		}
		snprint(buf, sizeof buf, "theme.%s", themename[i]);
		n = namedimage(d, buf);
		if(n == nil)
			continue;
		drawop(d->theme[i], d->theme[i]->r, n, nil, ZP, S);
		freeimage(n);
		found++;
	}
	for(m=mixes; m!=nil; m=m->next)
		if(m->d == d)
			paintmix(m);
	return found;
}

/*
 * col laid over role base through mask role alpha, as an image
 * that follows the theme.  The image is libdraw's: do not free it.
 */
Image*
thememix(Display *d, ulong col, int base, int alpha)
{
	Mix *m;

	if(d->theme[0] == nil && themeload(d) < 0)
		return nil;
	for(m=mixes; m!=nil; m=m->next)
		if(m->d == d && m->col == col && m->base == base && m->alpha == alpha)
			return m->i;
	m = malloc(sizeof *m);
	if(m == nil)
		return nil;
	m->i = allocimage(d, Rect(0,0,1,1), RGB24, 1, col);
	if(m->i == nil){
		free(m);
		return nil;
	}
	m->d = d;
	m->col = col;
	m->base = base;
	m->alpha = alpha;
	m->next = mixes;
	mixes = m;
	paintmix(m);
	return m->i;
}
