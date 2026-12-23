/*
 * bcm2385 framebuffer
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"

enum {
	Wid		= 1024,
	Ht		= 768,
	Depth		= 16,
};

Memimage *gscreen;

static Memdata xgdata;

static Memimage xgscreen =
{
	{ 0, 0, Wid, Ht },	/* r */
	{ 0, 0, Wid, Ht },	/* clipr */
	Depth,			/* depth */
	3,			/* nchan */
	RGB16,			/* chan */
	nil,			/* cmap */
	&xgdata,		/* data */
	0,			/* zero */
	0, 			/* width in words of a single scan line */
	0,			/* layer */
	0,			/* flags */
};

static Memsubfont *memdefont;

static Lock screenlock;

static void myscreenputs(char *s, int n);
static int screenwin(void);
static void screengone(void);

/* called from devmouse */
enum
{
	CMaccelerated,
	CMlinear,
};

static Cmdtab mousectlmsg[] =
{
	CMaccelerated,		"accelerated",		0,
	CMlinear,		"linear",		1,
};

void
mousectl(Cmdbuf *cb)
{
	Cmdtab *ct;

	ct = lookupcmd(cb, mousectlmsg, nelem(mousectlmsg));
	switch(ct->index){
	case CMaccelerated:
		mouseaccelerate(cb->nf == 1? 1: atoi(cb->f[1]));
		break;
	case CMlinear:
		mouseaccelerate(0);
		break;
	}
}

void
cursoron(void)
{
	swcursorhide(0);
	swcursordraw(mousexy());
}

void
cursoroff(void)
{
	swcursorhide(0);
}

void
setcursor(Cursor* curs)
{
	swcursorload(curs);
}

/* a GPU's 'd', set by its driver; 0 leaves the draw to memdraw */
int (*gpudraw)(Memdrawparam*);

int
hwdraw(Memdrawparam *par)
{
	Memimage *dst, *src, *mask;

	if((dst = par->dst) == nil || dst->data == nil)
		return 0;
	if((src = par->src) && src->data == nil)
		src = nil;
	if((mask = par->mask) && mask->data == nil)
		mask = nil;

	if(dst->data->bdata == xgdata.bdata)
		swcursoravoid(par->r);
	if(src && src->data->bdata == xgdata.bdata)
		swcursoravoid(par->sr);
	if(mask && mask->data->bdata == xgdata.bdata)
		swcursoravoid(par->mr);

	if(gpudraw != nil && src != nil && mask != nil && gpudraw(par))
		return 1;
	return 0;
}

static int
screensize(void)
{
	char *p;
	char *f[3];
	int width, height, depth;

	p = getconf("vgasize");
	if(p == nil || getfields(p, f, nelem(f), 0, "x") != nelem(f) ||
	    (width = atoi(f[0])) < 16 || (height = atoi(f[1])) <= 0 ||
	    (depth = atoi(f[2])) <= 0)
		return -1;
	xgscreen.r.max = Pt(width, height);
	xgscreen.depth = depth;
	return 0;
}

/*
 * For devdraw's vblank file. The firmware sets up the display; the
 * video scaler (HVS), which composes its lines, says which one it is
 * at. It starts a picture as the blank begins, and runs ahead of the
 * display by the lines its buffer holds, so only while the buffer is
 * full does its line tell the display's.
 */
enum {
	Hvsregs	= 0x400000,
	Hvsctl	= 0x40/4,	/* of the first of 3 channels: on, width, height */
	Hvsstat	= 0x48/4,	/* mode, frame count, line */
	Hvsbase	= 0x4C/4,	/* its buffer: last pixel, first pixel */
	Hvschan	= 0x10/4,
	Nhvs	= 3,

	Hvson	= 1<<31,
	Hvsrun	= 2,
};

static int
hvsblankleft(void)
{
	u32int *r, ctl, stat, buf;
	int i, l, w, ahead;

	for(i=0; i<Nhvs; i++){
		r = (u32int*)(soc.virtio + Hvsregs) + i*Hvschan;
		ctl = r[Hvsctl];
		w = ctl>>12 & 0xFFF;
		if((ctl & Hvson) == 0 || w == 0)
			continue;
		stat = r[Hvsstat];
		buf = r[Hvsbase];
		ahead = ((buf>>16) - (buf & 0xFFFF) + 1) / w;
		l = stat & 0xFFF;
		if(stat>>30 != Hvsrun || l <= ahead+1)
			return 0;
		return (ctl & 0xFFF) + ahead - l;
	}
	return -1;
}

void
screeninit(void)
{
	uchar *fb;
	int set;
	ulong chan;
	char *p;

	set = screensize() == 0;
	fb = fbinit(set, &xgscreen.r.max.x, &xgscreen.r.max.y, &xgscreen.depth);
	if(fb == nil){
		print("can't initialise %dx%dx%d framebuffer \n",
			xgscreen.r.max.x, xgscreen.r.max.y, xgscreen.depth);
		return;
	}
	xgscreen.clipr = xgscreen.r;
	switch(xgscreen.depth){
	default:
		print("unsupported screen depth %d\n", xgscreen.depth);
		xgscreen.depth = 16;
		/* fall through */
	case 16:
		chan = RGB16;
		break;
	case 24:
		chan = RGB24;
		break;
	case 32:
		chan = XRGB32;
		break;
	}
	memsetchan(&xgscreen, chan);
	conf.monitor = 1;
	if((p = getconf("*dpi")) != nil)
		drawdpi = atoi(p);
	else
		drawdpi = fbdpi(Dx(xgscreen.r));
	xgdata.bdata = fb;
	xgdata.ref = 1;
	gscreen = &xgscreen;
	gscreen->width = wordsperline(gscreen->r, gscreen->depth);

	memimageinit();
	memdefont = getmemdefont();
	if(screenwin() < 0)
		return;
	myscreenputs(kmesg.buf, kmesg.n);
	screenputs = myscreenputs;
	drawscreengone = screengone;
	if(soc.physio != 0xFC000000)	/* the Pi 4's differs */
		blankleft = hvsblankleft;
	swcursorinit();
}

void
flushmemscreen(Rectangle)
{
}

Memdata*
attachscreen(Rectangle *r, ulong *chan, int* d, int *width, int *softscreen)
{
	if(gscreen == nil)
		return nil;

	*r = gscreen->r;
	*d = gscreen->depth;
	*chan = gscreen->chan;
	*width = gscreen->width;
	*softscreen = 0;

	gscreen->data->ref++;
	return gscreen->data;
}

void
getcolor(ulong p, ulong *pr, ulong *pg, ulong *pb)
{
	USED(p, pr, pg, pb);
}

int
setcolor(ulong p, ulong r, ulong g, ulong b)
{
	USED(p, r, g, b);
	return 0;
}

void
blankscreen(int blank)
{
	fbblank(blank);
}

/*
 * The boot screen, as the pc kernels have it (../pc/vga.c), always in
 * the dark theme's colours whatever the desktop's: the logo centred, a
 * little above the middle, when the kernel carries one (/lib/riva/logo
 * as the boot file rivalogo), and under it the console as a strip of
 * its last four lines, from the left of a centred box, each older one
 * fainter.  "bootcons toggle" on #v/vgactl (devbootcons.c), which
 * kbdfs -b writes on Esc, shows the console in full instead: its last
 * 24 lines, ending where the strip does, in the text colour on the
 * window background, with the logo moved up and, if it must, made
 * smaller to stay clear of them; *bootcons=full starts that way.
 * "bootcons legend" shows the key that does it.  A dump of the
 * kernel's state (panic, registers, stack) takes the whole screen, a
 * window system's too: its lines and the ones before them over all of
 * it, no logo, nothing drawn after.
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
static int	scrolled;	/* the lines moved up since myscreenputs began */
static Memimage	*logo;
static Memimage	*small;	/* the logo made smaller for the full console */
static Memimage	*col[Nstrip+3];	/* strip lines newest first, desk, back, text */
static int	stripmix[Nstrip] = { 60, 45, 30, 17 };	/* percent of text over desk */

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
mkcolor(ulong color)
{
	Memimage *i;

	if(i = allocmemimage(Rect(0,0,1,1), gscreen->chan)){
		i->flags |= Frepl;
		i->clipr = Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF);
		memfillcolor(i, color);
	}
	return i;
}

static int
mkcolors(void)
{
	int i;

	for(i=0; i<Nstrip; i++)
		col[i] = mkcolor(mix(Text, Desk, stripmix[i]));
	col[Nstrip] = mkcolor(Desk);
	col[Nstrip+1] = mkcolor(Back);
	col[Nstrip+2] = mkcolor(Text);
	for(i=0; i<nelem(col); i++)
		if(col[i] == nil)
			return -1;
	return 0;
}

/*
 * where the console's lines go, in full (f) or as the strip: a box
 * two thirds of the screen wide, centred, its bottom Margin above the
 * screen's, Nfull or Nstrip lines high, fewer if the screen is too
 * small; lines wrap at its width.  A dump takes the whole screen
 */
static Rectangle
consr(int f)
{
	Rectangle s, r;
	int h;

	s = gscreen->clipr;
	h = memdefont->height;
	if(big)
		return Rect(s.min.x+h, s.min.y+h/2, s.max.x-h, s.max.y-h/2);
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
logoroom(void)
{
	Rectangle s;

	s = gscreen->clipr;
	return Rect(s.min.x, s.min.y+Margin, s.max.x, consr(1).min.y-Margin);
}

/*
 * the logo from its outlines, at the screen's dpi, and one made
 * smaller to fit the room over the full console, if it must be
 */
static void
loadlogo(void)
{
	uchar *p;
	ulong n;
	int room, dpi;

	if((p = bootfile("rivalogo", &n)) == nil)
		return;
	dpi = drawdpi > 0? drawdpi : Logodpi;
	logo = memlogo((char*)p, n, dpi, dpi);
	if(logo == nil)
		return;
	room = Dy(logoroom());
	if(room >= Dy(logo->r) || room < Margin)
		return;
	for(dpi = dpi*room/Dy(logo->r); dpi > 0; dpi--){
		small = memlogo((char*)p, n, dpi, dpi);
		if(small == nil || Dy(small->r) <= room)
			break;
		freememimage(small);
		small = nil;
	}
}

/*
 * the logo to draw, nil for none, and where: over the strip centred
 * where riva's glide starts (bootglide in riva's deco.c); over the
 * full console there too if it is clear of it, else moved up as
 * little as will do, or made smaller and centred in the room
 */
static Memimage*
logoat(Rectangle *rp)
{
	Rectangle s, r, room;
	Point c;

	if(logo == nil)
		return nil;
	s = gscreen->clipr;
	c = Pt((s.min.x+s.max.x)/2, s.min.y + Dy(s)*467/1000);
	r = rectsubpt(logo->r, logo->r.min);
	r = rectaddpt(r, subpt(c, divpt(r.max, 2)));
	*rp = r;
	if(!full)
		return logo;
	room = logoroom();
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
 * box is never blank all at once; with last, the newest line only,
 * as when a character went on it
 */
static void
drawcons(int last)
{
	Rectangle r, lr;
	Memimage *c, *bg;
	Point p;
	int h, i, n, o;
	char *s;

	r = consr(full);
	h = memdefont->height;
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
		memimagedraw(gscreen, Rect(r.min.x, r.min.y, r.max.x, r.max.y-n*h), bg, ZP, nil, ZP, S);
	p = Pt(r.min.x, r.max.y);
	for(i=0; i<n; i++){
		p.y -= h;
		lr = Rect(r.min.x, p.y, r.max.x, p.y+h);
		memimagedraw(gscreen, lr, bg, ZP, nil, ZP, S);
		s = conl[Nline-1-o-i];
		c = col[Nstrip+2];
		if(!full && !big)
			c = col[i];
		memimagestring(gscreen, p, c, ZP, memdefont, s);
	}
	if(legend && !big){
		s = full? "Esc  back" : "Esc  console";
		p = memsubfontwidth(memdefont, s);
		p = Pt(gscreen->clipr.max.x-Margin-p.x, r.max.y-h);
		memimagestring(gscreen, p, col[Nstrip-1], ZP, memdefont, s);
	}
}

static void
drawboot(void)
{
	Rectangle r;
	Memimage *l;

	memimagedraw(gscreen, gscreen->clipr, col[full || big? Nstrip+1 : Nstrip], ZP, nil, ZP, S);
	if(!big && (l = logoat(&r)) != nil)
		memimagedraw(gscreen, r, col[Nstrip+2], ZP, l, l->r.min, SoverD);
	drawcons(0);
}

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
screenputc(char *buf, int wid)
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
		if(n+m >= Linelen || memsubfontwidth(memdefont, l).x + memsubfontwidth(memdefont, buf).x > wid){
			newline();
			n = 0;
		}
		memmove(l+n, buf, m+1);
	}
}

static void
myscreenputs(char *s, int n)
{
	static char rb[UTFmax+1];
	static int nrb;
	int gotdraw, wid, o;
	char *e;

	if(!islo()) {
		/* don't deadlock trying to print in interrupt */
		if(!canlock(&screenlock))
			return;
	}
	else {
		while(!canlock(&screenlock))
			;
	}

	/* nice to hold, but not worth a deadlock */
	gotdraw = canqlock(&drawlock);

	if(consdump && !big){
		big = 1;
		drawboot();
	}
	wid = Dx(consr(full));
	o = conl[Nline-1][0] == 0;
	scrolled = 0;
	e = s + n;
	while(s < e){
		rb[nrb++] = *s++;
		if(nrb >= UTFmax || fullrune(rb, nrb)){
			rb[nrb] = 0;
			screenputc(rb, wid);
			nrb = 0;
		}
	}
	/* all the lines if they moved, or the newest one began or emptied */
	drawcons(!scrolled && o == (conl[Nline-1][0] == 0));

	if(gotdraw)
		qunlock(&drawlock);
	unlock(&screenlock);
}

/*
 * called with drawlock held, from devdraw, when the window system
 * on the screen is gone: the boot screen again, as it was left; the
 * strip empty, for what comes now (fshalt's prints), the older lines
 * kept for Esc
 */
static void
screengone(void)
{
	lock(&screenlock);
	if(conl[Nline-1][0] != 0)
		newline();
	fresh = 0;
	drawboot();
	unlock(&screenlock);
}

static int
screenwin(void)
{
	char *p;

	if(mkcolors() < 0)
		return -1;
	if((p = getconf("*bootcons")) != nil && strcmp(p, "full") == 0)
		full = 1;
	drawboot();
	return 0;
}

/*
 * the boot files, the logo's among them, are there only from
 * links(), after the boot screen is up: draw it again with the logo
 */
void
bootlogo(void)
{
	if(screenputs != myscreenputs || logo != nil)
		return;
	loadlogo();
	if(logo == nil)
		return;
	lock(&screenlock);
	drawboot();
	unlock(&screenlock);
}

/* from devbootcons */
void
bootcons(char *how)
{
	if(screenputs != myscreenputs)
		error("no boot screen");
	qlock(&drawlock);
	if(waserror()){
		qunlock(&drawlock);
		nexterror();
	}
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
	lock(&screenlock);
	drawboot();
	unlock(&screenlock);
	poperror();
	qunlock(&drawlock);
}

/*
 * A test kernel's: where each processor is, straight into the frame
 * buffer at the top left, to be read off a dead machine. A row each:
 * number, ticks, pc, pid; under them, in the same way, one whose
 * clock has stopped for a second, with who took its process's last ilock.
 */
static void
wdhex(int x, int y, uvlong v, int n)
{
	static ushort dig[16] = {	/* 3 by 5 */
		075557, 026227, 071747, 071717, 055711, 074717, 074757, 071122,
		075757, 075717, 075755, 065656, 074447, 065556, 074747, 074744,
	};
	uchar *p;
	int i, j, k, b, on;

	b = gscreen->depth/8;
	for(; --n >= 0; x += 8){
		k = dig[v>>4*n & 15];
		for(j = 0; j < 12; j++){
			p = byteaddr(gscreen, addpt(gscreen->r.min, Pt(x, y+j)));
			for(i = 0; i < 8; i++){
				on = j < 10 && i < 6 && k>>(14 - 3*(j/2) - i/2) & 1;
				memset(p + i*b, on ? 0xFF : 0, b);
			}
		}
	}
}

void
wdtick(uintptr pc)
{
	static ulong seen[MAXMACH][MAXMACH], since[MAXMACH][MAXMACH];
	Mach *o;
	Proc *p;
	Lock *l;
	int i, y;

	if(gscreen == nil || gscreen->data == nil)
		return;
	if(m->ticks % (HZ/4) != 0)
		return;
	y = 12*m->machno;
	wdhex(0, y, m->machno, 1);
	wdhex(16, y, m->ticks, 8);
	wdhex(88, y, pc, 16);
	wdhex(224, y, up != nil ? up->pid : 0, 6);
	for(i = 0; i < conf.nmach; i++){
		o = MACHP(i);
		if(i == m->machno || !active.machs[i])
			continue;
		if(o->ticks != seen[m->machno][i]){
			seen[m->machno][i] = o->ticks;
			since[m->machno][i] = m->ticks;
		}else if(m->ticks - since[m->machno][i] > HZ){
			y = 12*(MAXMACH + 1 + i);
			wdhex(0, y, i, 1);
			wdhex(16, y, o->ticks, 8);
			p = o->proc;
			l = p != nil ? p->lastilock : nil;
			wdhex(88, y, l != nil ? l->pc : 0, 16);
			wdhex(224, y, p != nil ? p->pid : 0, 6);
		}
	}
}
