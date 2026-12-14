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
 * left of a centred box, each older one fainter.
 * "bootcons toggle" on vgactl, which kbdfs -b writes on Esc, shows
 * the console in full instead: every line that fits under the logo,
 * in the text colour on the window background; *bootcons=full starts
 * that way.  "bootcons legend" shows the key that does it.
 */
enum
{
	Desk	= 0x58585CFF,
	Text	= 0xE8E8E6FF,
	Back	= 0x1E1E21FF,

	Nline	= 64,		/* lines kept */
	Linelen	= 160,
	Nstrip	= 4,
	Margin	= 40,
};

static char	conl[Nline][Linelen];	/* the last is being written */
static int	full;
static int	legend;
static Memimage	*logo;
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

/* the logo, a compressed k8 image(6) file, once the boot files are there */
static void
loadlogo(void)
{
	uchar *p, *e;
	ulong n;
	int miny, maxy, m;
	Rectangle r;

	if(logo != nil || (p = bootfile("rivalogo", &n)) == nil)
		return;
	e = p+n;
	if(n < 11+5*12 || memcmp(p, "compressed\n", 11) != 0 || memcmp(p+11, "         k8 ", 12) != 0)
		return;
	p += 11;
	r.min.x = strtol((char*)p+1*12, nil, 10);
	r.min.y = strtol((char*)p+2*12, nil, 10);
	r.max.x = strtol((char*)p+3*12, nil, 10);
	r.max.y = strtol((char*)p+4*12, nil, 10);
	p += 5*12;
	if(badrect(r) || (logo = allocmemimage(r, GREY8)) == nil)
		return;
	miny = r.min.y;
	while(miny < r.max.y){
		if(p+2*12 > e)
			goto Bad;
		maxy = strtol((char*)p, nil, 10);
		m = strtol((char*)p+12, nil, 10);
		p += 2*12;
		if(maxy <= miny || maxy > r.max.y || m <= 0 || p+m > e)
			goto Bad;
		if(cloadmemimage(logo, Rect(r.min.x, miny, r.max.x, maxy), p, m) < 0)
			goto Bad;
		p += m;
		miny = maxy;
	}
	return;
Bad:
	freememimage(logo);
	logo = nil;
}

static Rectangle
logor(Rectangle s)
{
	Point c;

	if(logo == nil)
		return Rect(s.min.x, s.min.y, s.max.x, s.min.y+Margin);
	c = Pt((s.min.x+s.max.x)/2, s.min.y + Dy(s)*467/1000);
	return rectaddpt(rectsubpt(logo->r, logo->r.min), subpt(c, divpt(subpt(logo->r.max, logo->r.min), 2)));
}

/*
 * where the console's lines go: a box two thirds of the screen
 * wide, centred, at the bottom for the strip and from under the
 * logo for the full console; lines wrap at its width
 */
static Rectangle
consr(VGAscr *scr)
{
	Rectangle s, r;
	int h;

	s = scr->gscreen->clipr;
	h = scr->memdefont->height;
	r = Rect(s.min.x+Dx(s)/6, 0, s.max.x-Dx(s)/6, s.max.y-Margin);
	if(full)
		r.min.y = logor(s).max.y + h;
	else
		r.min.y = r.max.y - Nstrip*h;
	if(r.min.y > r.max.y - h)
		r.min.y = r.max.y - h;
	return r;
}

static void
drawcons(VGAscr *scr)
{
	Rectangle r;
	Memimage *c;
	Point p;
	int h, i, n, o;
	char *s;

	r = consr(scr);
	h = scr->memdefont->height;
	memimagedraw(scr->gscreen, r, col[full? Nstrip+1 : Nstrip], ZP, nil, ZP, S);
	o = conl[Nline-1][0] == 0;	/* an empty line being written takes no room */
	n = Dy(r)/h;
	if(!full && n > Nstrip)
		n = Nstrip;
	if(n > Nline-o)
		n = Nline-o;
	p = Pt(r.min.x, r.max.y);
	for(i=0; i<n; i++){
		p.y -= h;
		s = conl[Nline-1-o-i];
		c = col[Nstrip+2];
		if(!full)
			c = col[i];
		memimagestring(scr->gscreen, p, c, ZP, scr->memdefont, s);
	}
	if(legend){
		s = full? "Esc  back" : "Esc  console";
		p = memsubfontwidth(scr->memdefont, s);
		p = Pt(scr->gscreen->clipr.max.x-Margin-p.x, r.max.y-h);
		memimagestring(scr->gscreen, p, col[Nstrip-1], ZP, scr->memdefont, s);
	}
}

static void
drawboot(VGAscr *scr)
{
	Rectangle s;

	s = scr->gscreen->clipr;
	memimagedraw(scr->gscreen, s, col[full? Nstrip+1 : Nstrip], ZP, nil, ZP, S);
	if(logo != nil)
		memimagedraw(scr->gscreen, logor(s), col[Nstrip+2], ZP, logo, logo->r.min, SoverD);
	drawcons(scr);
}

static void
newline(void)
{
	memmove(conl[0], conl[1], (Nline-1)*Linelen);
	conl[Nline-1][0] = 0;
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
	int gotdraw, wid;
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

	r = consr(scr);
	wid = Dx(r);
	e = s + n;
	while(s < e){
		rb[nrb++] = *s++;
		if(nrb >= UTFmax || fullrune(rb, nrb)){
			rb[nrb] = 0;
			vgascreenputc(scr, rb, wid);
			nrb = 0;
		}
	}
	if(logo == nil){
		loadlogo();
		if(logo != nil){
			drawboot(scr);
			r = scr->gscreen->clipr;
		}
	}
	drawcons(scr);
	flushmemscreen(r);

	if(gotdraw)
		qunlock(&drawlock);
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
	if((p = getconf("*dpi")) != nil)
		drawdpi = atoi(p);
	loadlogo();
	lock(&vgascreenlock);
	memset(conl, 0, sizeof conl);
	drawboot(scr);
	flushmemscreen(scr->gscreen->clipr);
	unlock(&vgascreenlock);
	vgascreenputs(kmesg.buf, kmesg.n);
	screenputs = vgascreenputs;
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
	loadlogo();
	if(logo == nil)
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
