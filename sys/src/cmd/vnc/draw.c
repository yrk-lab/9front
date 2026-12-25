#include "vnc.h"
#include "vncv.h"

static struct {
	char	*name;
	int	num;
} enctab[] = {
	"copyrect",	EncCopyRect,
	"corre",	EncCorre,
	"hextile",	EncHextile,
	"raw",		EncRaw,
	"rre",		EncRre,
	"zrle",		EncZrle,
	"cursor",	EncCursor,
	"mousewarp",	EncMouseWarp,
	"desktopsize",	EncDesktopSize,
	"xdesktopsize",	EncXDesktopSize,
};

/*
 * all of the server's screen, in the format of chan.
 * the lock on the display covers its size and moves in it.
 */
static	uchar	*fb;
static	int	stride;
static	ulong	chan;

static	uchar	*linebuf;	/* for cvtpixels */
static	uchar	*winbuf;	/* rectangle on its way to the window */
static	long	nwinbuf;
static	Image	*winimage;	/* for windows of another format than chan */
static	Rectangle	view;	/* where fb is in the window, when scaled */
static	int	updating;	/* an update is arriving */
static	int	wantfull;	/* ask for everything after it */
static	int	waitfull;	/* asked for everything, nothing came yet */
static	vlong	asktime;	/* when we last asked */
static	int	cantri;		/* the draw device can scale */
static	int	usetri;		/* it does */
static	Rectangle	asked;	/* what the server keeps us up to date with */

int	vpixb;
int	pixb;
void	(*pixcp)(uchar*, uchar*);

uchar*
fbaddr(Point p)
{
	return fb + p.y*stride + p.x*pixb;
}

static uchar*
getwinbuf(long n)
{
	if(n > nwinbuf){
		free(winbuf);
		winbuf = malloc(n);
		if(winbuf == nil)
			sysfatal("malloc: %r");
		nwinbuf = n;
	}
	return winbuf;
}

static void
allocfb(Vnc *v)
{
	free(fb);
	free(linebuf);
	stride = v->dim.max.x * pixb;
	fb = mallocz(stride * v->dim.max.y + 1, 1);	/* + 1: may be empty */
	linebuf = malloc(v->dim.max.x * vpixb + 1);
	if(fb == nil || linebuf == nil)
		sysfatal("can't allocate frame buffer: %r");
}

/*
 * a server whose display is asleep may say that it has size 0,
 * until it wakes up
 */
static int
isempty(Rectangle r)
{
	return Dx(r) <= 0 || Dy(r) <= 0;
}

/*
 * fit the server's screen in the window, keeping its shape
 */
static void
setview(Vnc *v)
{
	Point d, w;

	d = v->dim.max;
	if(isempty(v->dim))
		d = Pt(1, 1);
	w = Pt(Dx(screen->r), Dy(screen->r));
	if((vlong)w.x*d.y <= (vlong)w.y*d.x)
		view.max = Pt(w.x, (vlong)w.x*d.y/d.x);
	else
		view.max = Pt((vlong)w.y*d.x/d.y, w.y);
	if(view.max.x < 1)
		view.max.x = 1;
	if(view.max.y < 1)
		view.max.y = 1;
	setscale(d, view.max);
	view.min = divpt(subpt(w, view.max), 2);
	view.max = addpt(view.min, view.max);
	if(verbose > 1)
		fprint(2, "scaling %P to %R\n", d, view);
}

/* points in the window to points on the server's screen, and back */
Point
winpt(Vnc *v, Point p)
{
	if(!autoscale)
		return p;
	p = subpt(p, view.min);
	if(p.x < 0 || p.y < 0)
		return Pt(-1, -1);
	return Pt((vlong)p.x*v->dim.max.x/Dx(view), (vlong)p.y*v->dim.max.y/Dy(view));
}

Point
srvpt(Vnc *v, Point p)
{
	if(!autoscale || isempty(v->dim))
		return p;
	p = Pt((vlong)p.x*Dx(view)/v->dim.max.x, (vlong)p.y*Dy(view)/v->dim.max.y);
	return addpt(p, view.min);
}

/*
 * the pixels of r of the frame buffer, *n bytes with no gaps
 */
static uchar*
packed(Rectangle r, long *n)
{
	uchar *p;
	int y, bpl;

	bpl = Dx(r)*pixb;
	*n = bpl*Dy(r);
	if(bpl == stride)
		return fbaddr(r.min);
	p = getwinbuf(*n);
	for(y = r.min.y; y < r.max.y; y++)
		memmove(p + (y-r.min.y)*bpl, fbaddr(Pt(r.min.x, y)), bpl);
	return p;
}

/*
 * show r of the frame buffer.  called with the display locked.
 */
static void
updatewin(Rectangle r)
{
	Rectangle wr;
	uchar *p;
	long n;

	if(isempty(r))
		return;
	if(usetri){
		p = packed(r, &n);
		triload(r, p, n, scalerect(r), subpt(view.max, view.min), addpt(view.min, screen->r.min));
		return;
	}
	if(autoscale){
		r = scalerect(r);
		if(Dx(r) <= 0 || Dy(r) <= 0)
			return;
		wr = rectaddpt(r, addpt(view.min, screen->r.min));
		n = Dx(r)*Dy(r)*pixb;
		p = getwinbuf(n);
		scale((ulong*)p, r);
	}else{
		if(!rectclip(&r, rectsubpt(screen->r, screen->r.min)))
			return;
		wr = rectaddpt(r, screen->r.min);
		p = packed(r, &n);
	}

	/*
	 * loads fail only because of a resize, which draws it all again
	 */
	if(screen->chan == chan){
		if(loadimage(screen, wr, p, n) != n && verbose)
			fprint(2, "loadimage %R: %r\n", wr);
		return;
	}
	if(winimage == nil || !rectinrect(r, winimage->r)){
		freeimage(winimage);
		winimage = allocimage(display, Rpt(ZP, r.max), chan, 0, DNofill);
		if(winimage == nil)
			sysfatal("allocimage: %r");
	}
	loadimage(winimage, r, p, n);
	draw(screen, wr, winimage, nil, r.min);
}

static void
updatescreen(Rectangle r)
{
	lockdisplay(display);
	updatewin(r);
	unlockdisplay(display);
}

/* time to show r, until it is drawn */
static vlong
timewin(Rectangle r)
{
	uchar buf[4];
	vlong t;

	t = nsec();
	updatewin(r);
	r.min = addpt(view.min, screen->r.min);
	r.max = addpt(r.min, Pt(1, 1));
	unloadimage(screen, r, buf, sizeof buf);
	return nsec() - t;
}

/*
 * who scales: the draw device, if it is faster than we are.
 * a GPU is; its software isn't.
 */
static void
choosescaler(Vnc *v)
{
	enum { Try = 512 };
	Rectangle r;
	vlong dev, us;

	usetri = 0;
	if(!cantri || isempty(v->dim))
		return;
	r = v->dim;
	rectclip(&r, Rect(0, 0, Try, Try));
	us = timewin(r);
	if(trisize(v->dim.max, subpt(view.max, view.min)) < 0)
		return;
	usetri = 1;
	timewin(r);	/* the first has to set things up */
	dev = timewin(r);
	if(verbose > 1)
		fprint(2, "scaling %R takes the draw device %lld µs, us %lld\n", r, dev/1000, us/1000);
	if(dev >= us){
		usetri = 0;
		trifree();
	}
}

/*
 * draw the whole window, after a resize.  called with the display locked.
 */
void
redraw(Vnc *v)
{
	Rectangle r;

	if(autoscale){
		setview(v);
		/* black bars around it */
		r = rectaddpt(view, screen->r.min);
		draw(screen, Rpt(screen->r.min, Pt(screen->r.max.x, r.min.y)), display->black, nil, ZP);
		draw(screen, Rpt(Pt(screen->r.min.x, r.max.y), screen->r.max), display->black, nil, ZP);
		draw(screen, Rpt(screen->r.min, Pt(r.min.x, screen->r.max.y)), display->black, nil, ZP);
		draw(screen, Rpt(Pt(r.max.x, screen->r.min.y), screen->r.max), display->black, nil, ZP);
		choosescaler(v);
	}
	updatewin(v->dim);
	flushimage(display, 1);
}

static void
vncsetdim(Vnc *v, Rectangle dim)
{
	dim = rectsubpt(dim, dim.min);
	lockdisplay(display);
	if(!eqrect(dim, v->dim)){
		v->dim = dim;
		allocfb(v);
		redraw(v);
		wantfull = 1;
	}
	if(!autoscale)
		adjustwin(v, 0);
	unlockdisplay(display);
}

static void
vncrdcolor(Vnc *v, uchar *color)
{
	vncrdbytes(v, color, vpixb);

	if(cvtpixels)
		(*cvtpixels)(color, color, 1);
}

void
sendencodings(Vnc *v)
{
	char *f[16];
	int enc[16], nenc, i, j, nf;

	nf = tokenize(encodings, f, nelem(f));
	nenc = 0;
	for(i=0; i<nf; i++){
		for(j=0; j<nelem(enctab); j++)
			if(strcmp(f[i], enctab[j].name) == 0)
				break;
		if(j == nelem(enctab)){
			print("warning: unknown encoding %s\n", f[i]);
			continue;
		}
		enc[nenc++] = enctab[j].num;
		if(enctab[j].num == EncCursor && v->macos)
			enc[nenc++] = EncMacCursor;
	}

	vnclock(v);
	vncwrchar(v, MSetEnc);
	vncwrchar(v, 0);
	vncwrshort(v, nenc);
	for(i=0; i<nenc; i++)
		vncwrlong(v, enc[i]);
	vncflush(v);
	vncunlock(v);
}

/*
 * ask for a server screen of the window's size
 */
void
senddim(Vnc *v)
{
	Rectangle r;

	lockdisplay(display);
	r = rectsubpt(screen->r, screen->r.min);
	unlockdisplay(display);
	vnclock(v);
	if((v->canresize&2) != 0 && !eqrect(r, v->dim)){
		vncwrchar(v, MSetDesktopSize);
		vncwrchar(v, 0);
		vncwrpoint(v, r.max);
		vncwrchar(v, 1);
		vncwrchar(v, 0);
		vncwrlong(v, v->screen[0].id);
		vncwrrect(v, r);
		vncwrlong(v, v->screen[0].flags);
		vncflush(v);
	}
	vncunlock(v);
}

void
requestupdate(Vnc *v, int incremental)
{
	Rectangle r;

	lockdisplay(display);
	r = v->dim;
	if(!autoscale)
		rectclip(&r, rectsubpt(screen->r, screen->r.min));
	if(!incremental)
		asked = r;
	else
		rectclip(&asked, r);
	unlockdisplay(display);
	vnclock(v);
	if(updating && v->macos){
		/* it would ignore the request */
		if(!incremental)
			wantfull = 1;
		vncunlock(v);
		return;
	}
	vncwrchar(v, MFrameReq);
	vncwrchar(v, incremental);
	vncwrrect(v, r);
	vncflush(v);
	asktime = nsec();
	if(!incremental)
		waitfull = 1;
	vncunlock(v);
}

/*
 * macOS sometimes sends nothing more, as if it had missed the
 * last request.  called about once a second to repeat that.
 */
void
askagain(Vnc *v)
{
	int quiet, full;

	if(!v->macos)
		return;
	vnclock(v);
	full = waitfull;
	quiet = !updating && nsec() - asktime > (full ? 5000000000LL : 900000000LL);
	vncunlock(v);
	if(quiet)
		requestupdate(v, !full);
}

/*
 * is all that the window shows up to date?
 * called with the display locked.
 */
int
haveall(Vnc *v)
{
	Rectangle r;

	r = v->dim;
	if(!autoscale)
		rectclip(&r, rectsubpt(screen->r, screen->r.min));
	return rectinrect(r, asked);
}

void
fillrect(Rectangle r, uchar *color)
{
	int x, y, n;
	uchar *p, *d;

	if(Dx(r) <= 0 || Dy(r) <= 0)
		return;
	p = d = fbaddr(r.min);
	for(x = r.min.x; x < r.max.x; x++){
		(*pixcp)(d, color);
		d += pixb;
	}
	n = Dx(r)*pixb;
	d = p;
	for(y = r.min.y+1; y < r.max.y; y++){
		d += stride;
		memmove(d, p, n);
	}
}

static void
loadbuf(Vnc *v, Rectangle r)
{
	int y;
	uchar *p;

	p = fbaddr(r.min);
	for(y = r.min.y; y < r.max.y; y++){
		if(cvtpixels){
			vncrdbytes(v, linebuf, Dx(r) * vpixb);
			(*cvtpixels)(p, linebuf, Dx(r));
		}else
			vncrdbytes(v, p, Dx(r) * pixb);
		p += stride;
	}
}

static void
copyrect(Rectangle r, Point p)
{
	int y, n;
	Rectangle sr, wr;

	sr = rectaddpt(r, subpt(p, r.min));
	n = Dx(r)*pixb;
	lockdisplay(display);
	if(p.y >= r.min.y)
		for(y = 0; y < Dy(r); y++)
			memmove(fbaddr(Pt(r.min.x, r.min.y+y)), fbaddr(Pt(p.x, p.y+y)), n);
	else
		for(y = Dy(r)-1; y >= 0; y--)
			memmove(fbaddr(Pt(r.min.x, r.min.y+y)), fbaddr(Pt(p.x, p.y+y)), n);
	wr = rectsubpt(screen->r, screen->r.min);
	if(!autoscale && rectinrect(sr, wr))
		draw(screen, rectaddpt(r, screen->r.min), screen, nil, addpt(p, screen->r.min));
	else
		updatewin(r);
	unlockdisplay(display);
}

static Rectangle
hexrect(ushort u)
{
	int x, y, w, h;

	x = u>>12;
	y = (u>>8)&15;
	w = ((u>>4)&15)+1;
	h = (u&15)+1;

	return Rect(x, y, x+w, y+h);
}


static void
dohextile(Vnc *v, Rectangle r)
{
	ulong bg, fg, c;
	int enc, nsub;
	Rectangle sr, ssr;

	fg = bg = 0;
	for(sr.min.y = r.min.y; sr.min.y < r.max.y; sr.min.y += HextileDim){
		for(sr.min.x = r.min.x; sr.min.x < r.max.x; sr.min.x += HextileDim){
			sr.max = addpt(sr.min, Pt(HextileDim, HextileDim));
			rectclip(&sr, r);
			enc = vncrdchar(v);
			if(enc & HextileRaw){
				loadbuf(v, sr);
				continue;
			}

			if(enc & HextileBack)
				vncrdcolor(v, (uchar*)&bg);
			fillrect(sr, (uchar*)&bg);

			if(enc & HextileFore)
				vncrdcolor(v, (uchar*)&fg);

			if(enc & HextileRects){
				nsub = vncrdchar(v);
				(*pixcp)((uchar*)&c, (uchar*)&fg);
				while(nsub-- > 0){
					if(enc & HextileCols)
						vncrdcolor(v, (uchar*)&c);
					ssr = rectaddpt(hexrect(vncrdshort(v)), sr.min);
					if(!rectinrect(ssr, sr))
						sysfatal("bad encoding from server");
					fillrect(ssr, (uchar*)&c);
				}
			}
		}
	}
}

static void
dorectangle(Vnc *v)
{
	ulong type;
	long n;
	ulong color;
	Point p;
	Rectangle r, subr;

	r = vncrdrect(v);
	type = vncrdlong(v);
	switch(type){
	case EncMouseWarp:
		mousewarp(v, r.min);
		return;
	case EncCursor:
		docursor(v, r);
		return;
	case EncMacCursor:
		domaccursor(v, r);
		return;
	case EncDesktopSize:
		v->canresize |= 1;
		vncsetdim(v, r);
		return;
	case EncXDesktopSize:
		v->canresize |= 2;
		n = vncrdlong(v)>>24;
		if(n <= 0)
			break;
		v->screen[0].id = vncrdlong(v);
		v->screen[0].rect = vncrdrect(v);
		v->screen[0].flags = vncrdlong(v);
		while(--n > 0){
			vncrdlong(v);
			vncrdrect(v);
			vncrdlong(v);
		}
		vncsetdim(v, v->screen[0].rect);
		return;
	}

	if(!rectinrect(r, v->dim))
		sysfatal("bad rectangle from server: %R not in %R", r, v->dim);
	switch(type){
	default:
		sysfatal("bad rectangle encoding from server: %lx", type);
		break;
	case EncRaw:
		loadbuf(v, r);
		updatescreen(r);
		break;

	case EncCopyRect:
		p = vncrdpoint(v);
		if(!rectinrect(rectaddpt(r, subpt(p, r.min)), v->dim))
			sysfatal("bad copy from server: %R from %P", r, p);
		copyrect(r, p);
		break;

	case EncRre:
	case EncCorre:
		n = vncrdlong(v);
		vncrdcolor(v, (uchar*)&color);
		fillrect(r, (uchar*)&color);
		while(n-- > 0){
			vncrdcolor(v, (uchar*)&color);
			if(type == EncRre)
				subr = vncrdrect(v);
			else
				subr = vncrdcorect(v);
			subr = rectaddpt(subr, r.min);
			if(!rectinrect(subr, r))
				sysfatal("bad encoding from server");
			fillrect(subr, (uchar*)&color);
		}
		updatescreen(r);
		break;

	case EncHextile:
		dohextile(v, r);
		updatescreen(r);
		break;

	case EncZrle:
		dozrle(v, r);
		updatescreen(r);
		break;
	}
}

static void
doupdate(Vnc *v, int n)
{
	int i, full;
	vlong t, o;

	t = nsec();
	o = Boffset(&v->in);
	/*
	 * ask for the next update now, so that the server can
	 * prepare it while we draw this one.  macOS ignores
	 * requests while it is sending.
	 */
	if(!v->macos)
		requestupdate(v, 1);
	vnclock(v);
	updating = 1;
	waitfull = 0;
	vncunlock(v);
	for(i = 0; i < n; i++)
		dorectangle(v);
	vnclock(v);
	updating = 0;
	full = wantfull;
	wantfull = 0;
	vncunlock(v);
	if(v->macos || full)
		requestupdate(v, !full);
	lockdisplay(display);
	flushimage(display, 1);
	unlockdisplay(display);
	if(verbose > 1)
		fprint(2, "%lld ms: update of %d rectangles, %lld bytes, took %lld ms\n",
			t/1000000, n, Boffset(&v->in)-o, (nsec()-t)/1000000);
}

static void
pixcp8(uchar *dst, uchar *src)
{
	*dst = *src;
}

static void
pixcp16(uchar *dst, uchar *src)
{
	*(ushort*)dst = *(ushort*)src;
}

static void
pixcp32(uchar *dst, uchar *src)
{
	*(ulong*)dst = *(ulong*)src;
}

static void
pixcp24(uchar *dst, uchar *src)
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}

static int
calcpixb(int bpp)
{
	if(bpp / 8 * 8 != bpp)
		sysfatal("can't handle your screen");
	return bpp / 8;
}

/*
 * to be called before anything draws
 */
void
initfb(Vnc *v)
{
	chan = autoscale ? XRGB32 : screen->chan;
	vpixb = calcpixb(v->bpp);
	pixb = calcpixb(chantodepth(chan));
	switch(pixb){
	case 1:
		pixcp = pixcp8;
		break;
	case 2:
		pixcp = pixcp16;
		break;
	case 3:
		pixcp = pixcp24;
		break;
	case 4:
		pixcp = pixcp32;
		break;
	default:
		sysfatal("can't handle your screen: bad depth %d", pixb);
	}
	allocfb(v);
	lockdisplay(display);
	cantri = autoscale && hastri();
	unlockdisplay(display);
}

void
readfromserver(Vnc *v)
{
	uchar type;
	uchar junk[100];
	long n;

	for(;;){
		type = vncrdchar(v);
		switch(type){
		default:
			sysfatal("bad message from server: %x", type);
			break;
		case MFrameUpdate:
			vncrdchar(v);
			n = vncrdshort(v);
			doupdate(v, n);
			break;

		case MSetCmap:
			vncrdbytes(v, junk, 3);
			n = vncrdshort(v);
			vncgobble(v, n*3*2);
			break;

		case MBell:
			break;

		case MSAck:
			break;

		case MSCut:
			vncrdbytes(v, junk, 3);
			n = vncrdlong(v);
			writesnarf(v, n);
			break;
		}
	}
}
