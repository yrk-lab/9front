#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"

/*
 * The boot screen, always in the dark theme's colours whatever the
 * desktop's: the logo centred, a little above the middle, when the
 * kernel carries one (/lib/riva/logo as the boot file rivalogo), and
 * under it the console as a strip of its last four lines, from the
 * left of a centred box, each older one fainter.  On a screen extended
 * over several monitors the logo goes on each, at its dpi, and the
 * console on the first one.
 * "bootcons toggle" on vgactl, which kbdfs -b writes on Esc, shows
 * the console in full instead: its last 24 lines, ending where the
 * strip does, in the text colour on the window background, with the
 * logo moved up and, if it must, made smaller to stay clear of them;
 * *bootcons=full starts that way.  "bootcons legend" shows the key
 * that does it.  A dump of the kernel's state (panic, registers,
 * stack) takes the whole screen, a window system's too: its lines and
 * the ones before them over all of it, no logo, nothing drawn after.
 */
enum
{
	Desk	= 0x58585CFF,
	Text	= 0xE8E8E6FF,
	Back	= 0x1E1E21FF,

	Nline	= 128,		/* lines kept */
	Linelen	= 256,
	Nstrip	= 4,
	Nfull	= 24,
	Margin	= 40,
	Logodpi	= 125,	/* what memlogo takes a dpi of 0 for */
};

static char	conl[Nline][Linelen];	/* the last is being written */
static int	full;
static int	big;	/* a kernel dump: the whole screen */
static int	fresh = Nline;	/* lines since a window system went: the strip shows none older */
static int	legend;
static Memimage	*logos[nelem(((VGAscr*)0)->disp)];	/* each monitor's; one is the first's */
#define	logo	logos[0]
static int	logogen;	/* counts the logos made */
static Memimage	*small;	/* the logo made smaller for the full console */
static Rectangle	drawnon[nelem(logos)];	/* the monitors when drawboot last drew */
static int	ndrawnon;
static Memimage	*col[Nstrip+3];	/* strip lines newest first, desk, back, text */
static int	stripmix[Nstrip] = { 60, 45, 30, 17 };	/* percent of text over desk */
Lock vgascreenlock;

void
vgaimageinit(ulong)
{
}

static ulong
mix(ulong a, ulong b, int p)
{
	ulong v;
	int s, x, y;

	v = 0xFF;
	for(s=8; s<32; s+=8){
		x = a>>s & 0xFF;
		y = b>>s & 0xFF;
		v |= (ulong)((x*p + y*(100-p))/100) << s;
	}
	return v;
}

static Memimage*
mkcolor(Memimage *screen, ulong color)
{
	Memimage *i;

	if(i = allocmemimage(Rect(0,0,1,1), screen->chan)){
		i->flags |= Frepl;
		i->clipr = Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF);
		memfillcolor(i, color);
	}
	return i;
}

static int
mkcolors(Memimage *screen)
{
	int i;

	for(i=0; i<nelem(col); i++){
		freememimage(col[i]);
		col[i] = nil;
	}
	for(i=0; i<Nstrip; i++)
		col[i] = mkcolor(screen, mix(Text, Desk, stripmix[i]));
	col[Nstrip] = mkcolor(screen, Desk);
	col[Nstrip+1] = mkcolor(screen, Back);
	col[Nstrip+2] = mkcolor(screen, Text);
	for(i=0; i<nelem(col); i++)
		if(col[i] == nil)
			return -1;
	return 0;
}

/* the monitors with a logo: those the screen is extended over, or one */
static int
nboot(VGAscr *scr)
{
	return scr->ndisp > 1? scr->ndisp : 1;
}

/*
 * the part of the screen the console and the first logo go on: all of
 * it, or on a screen extended over several monitors the first one's
 */
static Rectangle
bootr(VGAscr *scr)
{
	Rectangle s, d;

	s = scr->gscreen->clipr;
	d = scr->disp[0];
	if(scr->ndisp > 0 && rectclip(&d, s))
		return d;
	return s;
}

/*
 * the dpi across for dy down: the same, but when the loader set a
 * mode not of the panel's shape, which *bootaspect=w:h gives, and the
 * panel stretches it to fill; then the pixels are not square
 */
static int
xdpi(VGAscr *scr, int dy)
{
	Rectangle s;
	char *p;
	vlong w, h, x, y;

	if((p = getconf("*bootaspect")) == nil || scr->gscreen == nil)
		return dy;
	w = strtol(p, &p, 10);
	if(*p++ != ':')
		return dy;
	h = strtol(p, nil, 10);
	s = bootr(scr);
	x = Dx(s);
	y = Dy(s);
	if(w <= 0 || h <= 0 || x <= 0 || y <= 0)
		return dy;
	return dy*h*x / (w*y);
}

/* the part of the screen monitor i shows */
static Rectangle
dispr(VGAscr *scr, int i)
{
	Rectangle d;

	if(i == 0)
		return bootr(scr);
	d = scr->disp[i];
	if(!rectclip(&d, scr->gscreen->clipr))
		return Rect(0, 0, 0, 0);
	return d;
}

/*
 * the dpi monitor i's logo is made at: the screen's, or for those
 * after the first, as that monitor's own is to the first's, if both
 * are known (devdraw's imagedpi, and riva's sdpi, are the same)
 */
static int
logodpi(VGAscr *scr, int i)
{
	int d0;

	if(drawdpi <= 0)
		return Logodpi;
	d0 = scr->dispdpi[0];
	if(i == 0 || !samesize || d0 <= 0 || scr->dispdpi[i] <= 0)
		return drawdpi;
	return (drawdpi*scr->dispdpi[i] + d0/2) / d0;
}

/*
 * each monitor's logo from its outlines, at its dpi, once the boot
 * files are there; again when the mode changes the pixels' shape
 */
static void
loadlogo(VGAscr *scr)
{
	static int logodx[nelem(logos)];
	uchar *p;
	ulong n;
	int i, dy, dx;

	for(i=0; i<nboot(scr); i++){
		dy = logodpi(scr, i);
		dx = i == 0? xdpi(scr, dy) : dy;
		if(logos[i] != nil && dx == logodx[i])
			continue;
		if((p = bootfile("rivalogo", &n)) == nil)
			return;
		freememimage(logos[i]);
		logos[i] = memlogo((char*)p, n, dx, dy);
		logodx[i] = dx;
		logogen++;
	}
}

/* where logo l goes on the monitor that shows s */
static Rectangle
logor(Rectangle s, Memimage *l)
{
	Point c;

	if(l == nil)
		return Rect(s.min.x, s.min.y, s.max.x, s.min.y+Margin);
	c = Pt((s.min.x+s.max.x)/2, s.min.y + Dy(s)*467/1000);
	return rectaddpt(rectsubpt(l->r, l->r.min), subpt(c, divpt(subpt(l->r.max, l->r.min), 2)));
}

/*
 * where the console's lines go, in full (f) or as the strip: a box
 * two thirds of bootr wide, centred, its bottom Margin above bootr's,
 * Nfull or Nstrip lines high, fewer if the screen is too small; lines
 * wrap at its width.  A dump takes the whole screen
 */
static Rectangle
consr(VGAscr *scr, int f)
{
	Rectangle s, r;
	int h;

	s = scr->gscreen->clipr;
	h = scr->memdefont->height;
	if(big)
		return Rect(s.min.x+h, s.min.y+h/2, s.max.x-h, s.max.y-h/2);
	s = bootr(scr);
	r = Rect(s.min.x+Dx(s)/6, 0, s.max.x-Dx(s)/6, s.max.y-Margin);
	r.min.y = r.max.y - (f? Nfull : Nstrip)*h;
	if(r.min.y < s.min.y+Margin)
		r.min.y = r.max.y - (r.max.y-s.min.y-Margin)/h*h;
	if(r.min.y > r.max.y - h)
		r.min.y = r.max.y - h;
	return r;
}

/* the room for the logo over the full console: Margin clear of it and of the top */
static Rectangle
logoroom(VGAscr *scr)
{
	Rectangle s;

	s = bootr(scr);
	return Rect(s.min.x, s.min.y+Margin, s.max.x, consr(scr, 1).min.y-Margin);
}

/*
 * the logo made smaller to fit the room over the full console, if it
 * must be; at the dpi it is made at, scaled, as its size goes with it
 */
static void
fitlogo(VGAscr *scr)
{
	static int smalldpi, smallgen;
	uchar *p;
	ulong n;
	int room, dpi;

	if(logo == nil || scr->gscreen == nil)
		return;
	room = Dy(logoroom(scr));
	dpi = 0;
	if(room < Dy(logo->r) && room >= Margin)
		dpi = (drawdpi > 0? drawdpi : Logodpi) * room / Dy(logo->r);
	if(dpi == smalldpi && smallgen == logogen)
		return;
	freememimage(small);
	small = nil;
	smalldpi = dpi;
	smallgen = logogen;
	if(dpi == 0 || (p = bootfile("rivalogo", &n)) == nil)
		return;
	while(dpi > 0 && (small = memlogo((char*)p, n, xdpi(scr, dpi), dpi)) != nil && Dy(small->r) > room){
		freememimage(small);
		small = nil;
		dpi--;
	}
}

/*
 * the first logo to draw, nil for none, and where: over the strip as
 * logor has it; over the full console there too if it is clear of
 * it, else moved up as little as will do, or made smaller and
 * centred in the room
 */
static Memimage*
logoat(VGAscr *scr, Rectangle *rp)
{
	Rectangle s, r, room;

	s = bootr(scr);
	r = logor(s, logo);
	*rp = r;
	if(logo == nil || !full)
		return logo;
	room = logoroom(scr);
	if(r.max.y <= room.max.y)
		return logo;
	if(Dy(r) <= Dy(room)){
		*rp = rectaddpt(r, Pt(0, room.max.y-r.max.y));
		return logo;
	}
	if(small == nil)
		return nil;
	r = rectsubpt(small->r, small->r.min);
	*rp = rectaddpt(r, Pt((s.min.x+s.max.x-Dx(r))/2, room.min.y+(Dy(room)-Dy(r))/2));
	return small;
}

/*
 * the console's lines, each cleared just before it is drawn, so the
 * box is never blank all at once on a screen drawn directly; with
 * last, the newest line only, as when a character went on it: what
 * was drawn, to flush
 */
static Rectangle
drawcons(VGAscr *scr, int last)
{
	Rectangle r, lr;
	Memimage *c, *bg;
	Point p;
	int h, i, n, o;
	char *s;

	r = consr(scr, full);
	h = scr->memdefont->height;
	bg = col[full || big? Nstrip+1 : Nstrip];
	o = conl[Nline-1][0] == 0;	/* an empty line being written takes no room */
	n = Dy(r)/h;
	if(!full && !big && n > Nstrip)
		n = Nstrip;
	if(!full && !big && n > fresh+!o)
		n = fresh+!o;
	if(n > Nline-o)
		n = Nline-o;
	if(n < 0)
		n = 0;
	if(last && n > 1)
		n = 1;
	if(!last)
		memimagedraw(scr->gscreen, Rect(r.min.x, r.min.y, r.max.x, r.max.y-n*h), bg, ZP, nil, ZP, S);
	p = Pt(r.min.x, r.max.y);
	for(i=0; i<n; i++){
		p.y -= h;
		lr = Rect(r.min.x, p.y, r.max.x, p.y+h);
		memimagedraw(scr->gscreen, lr, bg, ZP, nil, ZP, S);
		s = conl[Nline-1-o-i];
		c = col[Nstrip+2];
		if(!full && !big)
			c = col[i];
		memimagestring(scr->gscreen, p, c, ZP, scr->memdefont, s);
	}
	if(legend && !big){
		s = full? "Esc  back" : "Esc  console";
		p = memsubfontwidth(scr->memdefont, s);
		p = Pt(bootr(scr).max.x-Margin-p.x, r.max.y-h);
		memimagestring(scr->gscreen, p, col[Nstrip-1], ZP, scr->memdefont, s);
	}
	if(last)
		r.min.y = r.max.y-h;
	return r;
}

static void
drawboot(VGAscr *scr)
{
	Rectangle s, r;
	Memimage *l;
	int i;

	s = scr->gscreen->clipr;
	memimagedraw(scr->gscreen, s, col[full || big? Nstrip+1 : Nstrip], ZP, nil, ZP, S);
	if(!big && (l = logoat(scr, &r)) != nil)
		memimagedraw(scr->gscreen, r, col[Nstrip+2], ZP, l, l->r.min, SoverD);
	/* the other monitors', where there is room, as riva has it */
	for(i=1; !big && i<nboot(scr); i++){
		s = dispr(scr, i);
		l = logos[i];
		if(l == nil || Dx(l->r) > Dx(s)/2 || Dy(l->r) > Dy(s)/2)
			continue;
		memimagedraw(scr->gscreen, logor(s, l), col[Nstrip+2], ZP, l, l->r.min, SoverD);
	}
	ndrawnon = scr->ndisp;
	memmove(drawnon, scr->disp, sizeof drawnon);
	drawcons(scr, 0);
}

static int	scrolled;	/* the lines moved up since vgascreenputs began */

static void
newline(void)
{
	memmove(conl[0], conl[1], (Nline-1)*Linelen);
	conl[Nline-1][0] = 0;
	scrolled = 1;
	if(fresh < Nline)
		fresh++;
}

static void
vgascreenputc(VGAscr *scr, char *buf, int wid)
{
	char *l;
	int n, m;

	l = conl[Nline-1];
	n = strlen(l);
	switch(buf[0]){
	case '\n':
		newline();
		break;
	case '\r':
	case '\0':
		break;
	case '\b':
		while(n > 0 && (l[--n]&0xC0) == 0x80)
			;
		l[n] = 0;
		break;
	case '\t':
		do
			l[n++] = ' ';
		while(n%8 && n < Linelen-1);
		l[n] = 0;
		break;
	default:
		m = strlen(buf);
		if(n+m >= Linelen || memsubfontwidth(scr->memdefont, l).x + memsubfontwidth(scr->memdefont, buf).x > wid){
			newline();
			n = 0;
		}
		memmove(l+n, buf, m+1);
	}
}

static void
vgascreenputs(char* s, int n)
{
	static char rb[UTFmax+1];
	static int nrb;
	char *e;
	int gotdraw, wid, o, last;
	VGAscr *scr;
	Rectangle r;

	scr = &vgascreen[0];

	if(!islo()){
		/*
		 * Don't deadlock trying to
		 * print in an interrupt.
		 */
		if(!canlock(&vgascreenlock))
			return;
	}
	else {
		while(!canlock(&vgascreenlock))
			;
	}

	/*
	 * Be nice to hold this, but not going to deadlock
	 * waiting for it.  Just try and see.
	 */
	gotdraw = canqlock(&drawlock);

	if(consdump && !big){
		big = 1;
		drawboot(scr);
		flushmemscreen(scr->gscreen->clipr);
	}
	r = consr(scr, full);
	wid = Dx(r);
	o = conl[Nline-1][0] == 0;
	scrolled = 0;
	e = s + n;
	while(s < e){
		rb[nrb++] = *s++;
		if(nrb >= UTFmax || fullrune(rb, nrb)){
			rb[nrb] = 0;
			vgascreenputc(scr, rb, wid);
			nrb = 0;
		}
	}
	/* the lines moved, or the newest one began or emptied: all of them */
	last = !scrolled && o == (conl[Nline-1][0] == 0);
	if(logo == nil){
		loadlogo(scr);
		if(logo != nil){
			fitlogo(scr);
			drawboot(scr);
			flushmemscreen(scr->gscreen->clipr);
			last = 1;
		}
	}
	r = drawcons(scr, last);
	flushmemscreen(r);

	if(gotdraw)
		qunlock(&drawlock);
	unlock(&vgascreenlock);
}

/*
 * called with drawlock held, from devdraw, when the window system
 * on the screen is gone: the boot screen again, as it was left,
 * the strip under the logo unless Esc made it full; the strip empty,
 * for what comes now (fshalt's prints), the older lines kept for Esc
 */
static void
vgascreengone(void)
{
	VGAscr *scr;

	scr = &vgascreen[0];
	if(scr->gscreen == nil || screenputs != vgascreenputs)
		return;
	lock(&vgascreenlock);
	if(conl[Nline-1][0] != 0)
		newline();
	fresh = 0;
	drawboot(scr);
	flushmemscreen(scr->gscreen->clipr);
	unlock(&vgascreenlock);
}

void
vgascreenwin(VGAscr* scr)
{
	char *p;
	int n;

	lock(&vgascreenlock);
	n = mkcolors(scr->gscreen);
	unlock(&vgascreenlock);
	if(n < 0)
		return;
	if(screenputs != vgascreenputs && (p = getconf("*bootcons")) != nil && strcmp(p, "full") == 0)
		full = 1;
	/* the loader's *bootdpi till vga(8) sets it; this runs at each drawinit */
	if((p = getconf("*dpi")) != nil || drawdpi == 0 && (p = getconf("*bootdpi")) != nil)
		drawdpi = atoi(p);
	if((p = getconf("*samesize")) != nil && strcmp(p, "off") == 0)
		samesize = 0;
	loadlogo(scr);
	fitlogo(scr);
	lock(&vgascreenlock);
	memset(conl, 0, sizeof conl);
	drawboot(scr);
	flushmemscreen(scr->gscreen->clipr);
	unlock(&vgascreenlock);
	vgascreenputs(kmesg.buf, kmesg.n);
	screenputs = vgascreenputs;
	drawscreengone = vgascreengone;
}

/*
 * the boot files, the logo's among them, are there only from
 * links(), after the boot screen is up: draw it again with the logo
 */
void
vgabootlogo(void)
{
	VGAscr *scr;

	scr = &vgascreen[0];
	if(logo != nil || scr->gscreen == nil || screenputs != vgascreenputs)
		return;
	loadlogo(scr);
	if(logo == nil)
		return;
	fitlogo(scr);
	lock(&vgascreenlock);
	drawboot(scr);
	flushmemscreen(scr->gscreen->clipr);
	unlock(&vgascreenlock);
}

/*
 * called with drawlock held, from vgactl: the screen's dpi or its
 * monitors are known now, or others; the logos again at it, on each,
 * as riva draws them, on the screen too unless a window system has
 * that
 */
void
vgabootdpi(VGAscr *scr)
{
	int gen;

	if(scr->gscreen == nil || screenputs != vgascreenputs)
		return;
	gen = logogen;
	loadlogo(scr);
	fitlogo(scr);
	if(gen == logogen && (nboot(scr) == 1 && ndrawnon <= 1
	|| scr->ndisp == ndrawnon && memcmp(drawnon, scr->disp, ndrawnon*sizeof(Rectangle)) == 0))
		return;
	if(drawscreenused())
		return;
	lock(&vgascreenlock);
	drawboot(scr);
	flushmemscreen(scr->gscreen->clipr);
	unlock(&vgascreenlock);
}

/* called with drawlock held, from vgactl */
void
vgabootcons(VGAscr *scr, char *how)
{
	if(scr->gscreen == nil || screenputs != vgascreenputs)
		error("no boot screen");
	if(strcmp(how, "toggle") == 0)
		full = !full;
	else if(strcmp(how, "full") == 0)
		full = 1;
	else if(strcmp(how, "strip") == 0)
		full = 0;
	else if(strcmp(how, "legend") == 0)
		legend = 1;
	else
		error(Ebadarg);
	lock(&vgascreenlock);
	drawboot(scr);
	flushmemscreen(scr->gscreen->clipr);
	unlock(&vgascreenlock);
}

/*
 * Supposedly this is the way to turn DPMS
 * monitors off using just the VGA registers.
 * Unfortunately, it seems to mess up the video mode
 * on the cards I've tried.
 */
void
vgablank(VGAscr*, int blank)
{
	uchar seq1, crtc17;

	if(blank) {
		seq1 = 0x00;
		crtc17 = 0x80;
	} else {
		seq1 = 0x20;
		crtc17 = 0x00;
	}

	outs(Seqx, 0x0100);			/* synchronous reset */
	seq1 |= vgaxi(Seqx, 1) & ~0x20;
	vgaxo(Seqx, 1, seq1);
	crtc17 |= vgaxi(Crtx, 0x17) & ~0x80;
	delay(10);
	vgaxo(Crtx, 0x17, crtc17);
	outs(Crtx, 0x0300);				/* end synchronous reset */
}

void
addvgaseg(char *name, uvlong pa, vlong size)
{
	Physseg seg;

	if((uintptr)pa != pa || size <= 0 || -(uintptr)pa < size){
		print("addvgaseg %s: bad address %llux-%llux pc %#p\n",
			name, pa, pa+size, getcallerpc(&name));
		return;
	}
	memset(&seg, 0, sizeof seg);
	seg.attr = SG_PHYSICAL | SG_DEVICE | SG_NOEXEC;
	seg.name = name;
	seg.pa = (uintptr)pa;
	seg.size = size;
	addphysseg(&seg);
}
