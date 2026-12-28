#include <u.h>
#include <libc.h>
#include <thread.h>
#include <draw.h>
#include <bio.h>
#include <mouse.h>
#include <keyboard.h>
#include "nusb/cam/planes.h"

Screen *scr;
Image *disp;
Mousectl *mc;
Keyboardctl *kc;
int ctlfd;
char *videoname, *yuvname, *jpegname;

typedef struct Control Control;
struct Control {
	char *unit, *ctrl;
	char *value;
	char *info;
	Control *next;
};
Control *ctls;

Image *bg;

typedef struct Video Video;
struct Video {
	int w, h;
	int cw, ch;	/* chroma's size */
	int flags;	/* yuvdraw's */
	Image *plane[3];
};

/* a frame of the mjpeg file */
typedef struct Frame Frame;
struct Frame {
	uchar *p;
	int n, max;
	int w, h;
};

/*
 * The mjpeg file, read by Nahead procs at once: the network's round
 * trips would halve the rate of one that waits for each piece. Proc i
 * reads the pieces i, i+Nahead, ... of the file into its slot.
 */
enum { Nahead = 4 };

typedef struct Slot Slot;
struct Slot {
	uchar *p;
	int n;		/* bytes in; 0 again once they are used */
	int end;	/* no more will come */
};

typedef struct Ahead Ahead;
struct Ahead {
	QLock;
	Rendez;
	int fd;
	int size;	/* of a piece */
	int ref;
	int next;	/* for a proc to take its number */
	int done;
	Slot slot[Nahead];
	/* the user's */
	int cur;	/* slot */
	int pos, have;	/* in it */
};

typedef struct Reader Reader;
struct Reader {
	Ahead *a;
	Channel *empty, *full;	/* Frame*; a nil in full is the end */
};

void *
emalloc(ulong n)
{
	void *v;
	
	v = malloc(n);
	if(v == nil) sysfatal("malloc: %r");
	memset(v, 0, n);
	setmalloctag(v, getcallerpc(&n));
	return v;
}

void
screeninit(void)
{
	freescreen(scr);
	scr = allocscreen(screen, bg, 0);
	freeimage(disp);
	disp = allocwindow(scr, screen->r, 0, 0xCCCCCCFF);
	draw(screen, screen->r, bg, nil, ZP);
	flushimage(display, 1);
}

void
usage(void)
{
	fprint(2, "usage: %s [-j] cam-device\n", argv0);
	threadexitsall("usage");
}

void
readctls(void)
{
	char *s;
	char *f[5];
	int nf;
	static Biobuf *bp;
	Control *c, **cp;
	
	if(bp == nil)
		bp = Bfdopen(ctlfd, OREAD);
	Bflush(bp);
	Bseek(bp, 0, 0);
	assert(bp != nil);
	cp = &ctls;
	for(; s = Brdstr(bp, '\n', 1), s != nil; free(s)){
		nf = tokenize(s, f, nelem(f));
		if(nf < 3){
			fprint(2, "don't know how to interpret ctl line: %s\n", s);
			continue;
		}
		c = emalloc(sizeof(Control));
		c->unit = strdup(f[0]);
		c->ctrl = strdup(f[1]);
		c->value = strdup(f[2]);
		if(nf >= 4) c->info = strdup(f[3]);
		*cp = c;
		cp = &c->next;
	}
}

void
freectls(void)
{
	Control *c, *d;
	
	for(c = ctls; c != nil; c = d){
		d = c->next;
		free(c->unit);
		free(c->ctrl);
		free(c->value);
		free(c->info);
		free(c);
	}
	ctls = nil;
}

void
opencamera(char *dir)
{
	char *s;
	
	s = smprint("%s/ctl", dir);
	ctlfd = open(s, ORDWR);
	if(ctlfd < 0) sysfatal("open: %r");
	free(s);
	readctls();
	videoname = smprint("%s/video", dir);
	yuvname = smprint("%s/yuv", dir);
	jpegname = smprint("%s/mjpeg", dir);
}

void
resizethread(void *)
{
	ulong dummy;

	while(recv(mc->resizec, &dummy) > 0){
		lockdisplay(display);
		if(getwindow(display, Refnone) < 0)
			sysfatal("resize failed: %r");
		screeninit();
		unlockdisplay(display);
	}
}

void
rmb(void)
{
	enum {
		QUIT,
	};
	static char *items[] = {
		[QUIT] "quit",
		nil,
	};
	static Menu menu = { .item = items };
	switch(menuhit(3, mc, &menu, scr)){
	case QUIT:
		threadexitsall(nil);
	}
}

char *
ctlgen(int n)
{
	Control *c;
	static char buf[512];
	
	for(c = ctls; n-- > 0 && c != nil; c = c->next)
		;
	if(c == nil)
		return nil;
	snprint(buf, sizeof(buf), "%s(%s) = %s", c->ctrl, c->unit, c->value);
	return buf;
	
}

void
mmb(void)
{
	static char buf[512];
	static char nval[512];
	int n;
	Control *c;
	Menu menu = { .gen = ctlgen };
	
	n = menuhit(2, mc, &menu, scr);
	if(n < 0) return;
	for(c = ctls; n-- > 0 && c != nil; c = c->next)
		;
	assert(c != nil);
	snprint(buf, sizeof(buf), "%s(%s) = %s%c(%s)", c->ctrl, c->unit, c->value, c->info != nil ? ' ' : 0, c->info);
	nval[0] = 0;
	if(enter(buf, nval, sizeof(nval), mc, kc, scr) <= 0) return;
	if(fprint(ctlfd, "%q %q %q", c->unit, c->ctrl, nval) < 0){
		fprint(2, "fprint: %r\n");
		return;
	}
	freectls();
	readctls();
}

/* where a picture of w by h goes: as large as fits, in the middle */
Rectangle
fit(int w, int h)
{
	int dx, dy;
	Point p;

	dx = Dx(disp->r);
	dy = (vlong)dx*h/w;
	if(dy > Dy(disp->r)){
		dy = Dy(disp->r);
		dx = (vlong)dy*w/h;
	}
	p = addpt(disp->r.min, Pt((Dx(disp->r)-dx)/2, (Dy(disp->r)-dy)/2));
	return Rpt(p, addpt(p, Pt(dx, dy)));
}

enum { Bufsz = 128*1024 };

/* what the first line of YUV4MPEG2 says */
int
yuvheader(Video *v, char *s)
{
	char *f[20];
	int i, n;

	memset(v, 0, sizeof *v);
	v->flags = Ysmooth;
	v->cw = v->ch = 2;
	n = tokenize(s, f, nelem(f));
	if(n < 1 || strcmp(f[0], "YUV4MPEG2") != 0){
		werrstr("not YUV4MPEG2");
		return -1;
	}
	for(i = 1; i < n; i++)
		switch(f[i][0]){
		case 'W':
			v->w = atoi(f[i]+1);
			break;
		case 'H':
			v->h = atoi(f[i]+1);
			break;
		case 'C':
			if(strncmp(f[i], "C422", 4) == 0)
				v->ch = 1;
			else if(strncmp(f[i], "C444", 4) == 0)
				v->cw = v->ch = 1;
			break;
		case 'X':
			if(strcmp(f[i], "XCOLORRANGE=FULL") == 0)
				v->flags |= Yfull;
			break;
		}
	if(v->w <= 0 || v->h <= 0 || v->w > 8192 || v->h > 8192){
		werrstr("bad size %dx%d", v->w, v->h);
		return -1;
	}
	v->cw = (v->w+v->cw-1)/v->cw;
	v->ch = (v->h+v->ch-1)/v->ch;
	return 0;
}

/* images for the planes; an empty yuvdraw shows if the server has it */
int
mkplanes(Video *v)
{
	int i;

	lockdisplay(display);
	for(i = 0; i < 3; i++){
		v->plane[i] = allocimage(display, i == 0 ? Rect(0, 0, v->w, v->h) : Rect(0, 0, v->cw, v->ch),
			GREY8, 0, DNofill);
		if(v->plane[i] == nil)
			goto Err;
	}
	if(flushimage(display, 0) < 0)
		goto Err;
	yuvdraw(disp, Rect(0, 0, 0, 0), v->plane[0], v->plane[1], v->plane[2], Rect(0, 0, 0, 0), 0);
	if(flushimage(display, 0) < 0)
		goto Err;
	unlockdisplay(display);
	return 0;
Err:
	for(i = 0; i < 3; i++)
		freeimage(v->plane[i]);
	unlockdisplay(display);
	return -1;
}

void
freeplanes(Video *v)
{
	int i;

	lockdisplay(display);
	for(i = 0; i < 3; i++)
		freeimage(v->plane[i]);
	unlockdisplay(display);
}

/* the three planes at p, one after another, into the window */
void
show(Video *v, uchar *p)
{
	int n, m;

	n = v->w*v->h;
	m = v->cw*v->ch;
	rlockdisplay(display);
	loadimage(v->plane[0], v->plane[0]->r, p, n);
	loadimage(v->plane[1], v->plane[1]->r, p+n, m);
	loadimage(v->plane[2], v->plane[2]->r, p+n+m, m);
	/* yuvdraw's sr is 16.16 */
	yuvdraw(disp, fit(v->w, v->h), v->plane[0], v->plane[1], v->plane[2],
		Rect(0, 0, v->w<<16, v->h<<16), v->flags);
	flushimage(display, 1);
	runlockdisplay(display);
}

/* show the yuv file until it ends; -1 if that is not possible */
int
playyuv(void)
{
	Biobufhdr b;
	Video v;
	uchar *buf, *p;
	char *s;
	int n, fd;

	fd = open(yuvname, OREAD);
	if(fd < 0)
		return -1;
	buf = emalloc(Bungetsize+Bufsz);
	Binits(&b, fd, OREAD, buf, Bungetsize+Bufsz);
	s = Brdstr(&b, '\n', 1);
	if(s == nil || yuvheader(&v, s) < 0 || mkplanes(&v) < 0){
		free(s);
		free(buf);
		close(fd);
		return -1;
	}
	free(s);
	n = v.w*v.h + 2*v.cw*v.ch;
	p = emalloc(n);
	while((s = Brdstr(&b, '\n', 1)) != nil){
		free(s);
		if(Bread(&b, p, n) != n)
			break;
		show(&v, p);
	}
	fprint(2, "%s: %s: %r\n", argv0, yuvname);
	freeplanes(&v);
	free(p);
	free(buf);
	close(fd);
	return 0;
}

static void
aheadfree(Ahead *a)
{
	int i, n;

	qlock(a);
	n = --a->ref;
	a->done = 1;
	rwakeupall(a);
	qunlock(a);
	if(n > 0)
		return;
	close(a->fd);
	for(i = 0; i < Nahead; i++)
		free(a->slot[i].p);
	free(a);
}

static void
aheadproc(void *v)
{
	Ahead *a;
	Slot *s;
	vlong o;
	int i, n, m;

	a = v;
	threadsetname("ahead");
	qlock(a);
	i = a->next++;
	s = &a->slot[i];
	for(o = (vlong)i*a->size; !a->done; o += (vlong)Nahead*a->size){
		/* a read ends where a frame does */
		for(n = 0; n < a->size; n += m){
			qunlock(a);
			m = pread(a->fd, s->p + n, a->size - n, o + n);
			qlock(a);
			if(m <= 0){
				s->end = 1;
				rwakeupall(a);
				goto Out;
			}
			s->n = n+m;
			rwakeupall(a);
		}
		while(s->n != 0 && !a->done)
			rsleep(a);
	}
Out:
	qunlock(a);
	aheadfree(a);
	threadexits(nil);
}

static Ahead*
aheadopen(char *name)
{
	Ahead *a;
	int i, fd;

	fd = open(name, OREAD);
	if(fd < 0)
		return nil;
	a = emalloc(sizeof *a);
	a->Rendez.l = &a->QLock;
	a->fd = fd;
	a->size = iounit(fd);
	if(a->size <= 0)
		a->size = 8192;
	a->ref = Nahead+1;
	for(i = 0; i < Nahead; i++)
		a->slot[i].p = emalloc(a->size);
	for(i = 0; i < Nahead; i++)
		proccreate(aheadproc, a, mainstacksize);
	return a;
}

static int
getbyte(Ahead *a)
{
	Slot *s;

	s = &a->slot[a->cur];
	if(a->pos == a->have){
		qlock(a);
		if(a->pos == a->size){
			s->n = 0;
			rwakeupall(a);
			a->cur = (a->cur+1) % Nahead;
			a->pos = 0;
			s = &a->slot[a->cur];
		}
		while(s->n == a->pos && !s->end)
			rsleep(a);
		a->have = s->n;
		qunlock(a);
		if(a->pos == a->have)
			return -1;
	}
	return s->p[a->pos++];
}

/* the last byte again */
static void
ungetbyte(Ahead *a)
{
	a->pos--;
}

static void
put(Frame *f, int c)
{
	if(f->n == f->max){
		f->max = 2*f->max + 65536;
		f->p = realloc(f->p, f->max);
		if(f->p == nil)
			sysfatal("realloc: %r");
	}
	f->p[f->n++] = c;
}

/*
 * The next whole JPEG in a. They follow each other with no length, so
 * go from marker to marker; one that was cut short is skipped.
 */
static int
readjpeg(Ahead *a, Frame *f)
{
	int c, i, m, n;

Again:
	f->n = 0;
	for(m = 0; m != 0xD8; m = c){
		do
			c = getbyte(a);
		while(m != 0xFF && c >= 0 && c != 0xFF);
		if(c < 0)
			return -1;
	}
Start:
	f->n = 0;
	f->w = f->h = 0;
	put(f, 0xFF);
	put(f, 0xD8);
	c = getbyte(a);
	for(;;){
		if(c != 0xFF){
			if(c < 0)
				return -1;
			goto Again;
		}
		do
			m = getbyte(a);
		while(m == 0xFF);
		if(m < 0)
			return -1;
		if(m == 0xD8)
			goto Start;
		put(f, 0xFF);
		put(f, m);
		if(m == 0xD9)
			return 0;
		n = getbyte(a)<<8;
		n |= getbyte(a);
		if(n < 2)
			goto Again;
		put(f, n>>8);
		put(f, n);
		for(i = 2; i < n; i++){
			c = getbyte(a);
			if(c < 0)
				return -1;
			put(f, c);
		}
		if(m >= 0xC0 && m <= 0xC2 && n >= 8){
			f->h = f->p[f->n-n+3]<<8 | f->p[f->n-n+4];
			f->w = f->p[f->n-n+5]<<8 | f->p[f->n-n+6];
		}
		c = getbyte(a);
		if(m != 0xDA)
			continue;
		/* the picture's bits, to a marker that is not part of them */
		while(c >= 0){
			if(c == 0xFF){
				c = getbyte(a);
				if(c != 0 && (c < 0xD0 || c > 0xD7)){
					if(c >= 0)
						ungetbyte(a);
					c = 0xFF;
					break;
				}
				put(f, 0xFF);
			}
			put(f, c);
			c = getbyte(a);
		}
	}
}

/* keeps up with the camera; a frame that is not taken gives way to the next */
static void
readproc(void *v)
{
	Reader *r;
	Frame *f, *old;

	r = v;
	threadsetname("read");
	f = recvp(r->empty);
	for(;;){
		if(readjpeg(r->a, f) < 0)
			break;
		old = nbrecvp(r->full);
		sendp(r->full, f);
		f = old != nil ? old : recvp(r->empty);
	}
	nbrecvp(r->full);
	sendp(r->full, nil);
	threadexits(nil);
}

/* show the mjpeg file until it ends; -1 if that is not possible */
int
playjpeg(void)
{
	static Frame frame[3];	/* one filling, one ready, one on its way to the screen */
	static Reader r;
	Frame *f;
	Planes o;
	Video v;
	uchar *p;
	int i, n, bad;

	r.a = aheadopen(jpegname);
	if(r.a == nil)
		return -1;
	r.empty = chancreate(sizeof(Frame*), nelem(frame));
	r.full = chancreate(sizeof(Frame*), 1);
	for(i = 0; i < nelem(frame); i++)
		sendp(r.empty, &frame[i]);
	proccreate(readproc, &r, mainstacksize);

	memset(&o, 0, sizeof o);
	memset(&v, 0, sizeof v);
	p = nil;
	bad = 0;
	for(; (f = recvp(r.full)) != nil; sendp(r.empty, f)){
		if(p == nil){
			if(f->w <= 0 || f->h <= 0 || f->w > 8192 || f->h > 8192)
				continue;
			o.w = f->w;
			o.h = f->h;
			o.stride = o.w+15 & ~15;
			n = o.stride*(o.h+15 & ~15);
			o.y = emalloc(3*n);
			o.u = o.y + n;
			o.v = o.u + n;
			p = emalloc(3*n);
		}
		if(jpegplanes(f->p, f->n, &o) < 0){
			if(bad++ == 0)
				fprint(2, "%s: %s: %r\n", argv0, jpegname);
			continue;
		}
		if(v.w == 0){
			v.w = o.w;
			v.h = o.h;
			v.cw = o.cw;
			v.ch = o.ch;
			v.flags = Ysmooth|Yfull;
			if(mkplanes(&v) < 0)
				sysfatal("yuvdraw: %r");
		}
		planespack(&o, p);
		show(&v, p);
	}
	fprint(2, "%s: %s ended\n", argv0, jpegname);
	if(v.w != 0)
		freeplanes(&v);
	free(p);
	free(o.y);
	aheadfree(r.a);
	chanfree(r.empty);
	chanfree(r.full);
	return 0;
}

void
jpegproc(void *)
{
	while(playjpeg() == 0)
		;
	sysfatal("open: %r");
}

void
videoproc(void *)
{
	int fd;
	Image *i;
	Point p, q;
	Rectangle r;

	while(playyuv() == 0)
		;
	/* a camera or draw device without yuv */
restart:	
	fd = open(videoname, OREAD);
	if(fd < 0) sysfatal("open: %r");
	for(;;){
		i = readimage(display, fd, 1);
		if(i == nil) break;
		p = divpt(addpt(screen->r.min, screen->r.max), 2);
		q = divpt(subpt(i->r.max, i->r.min), 2);
		r = (Rectangle){subpt(p, q), addpt(p, q)};
		rlockdisplay(display);
		draw(disp, r, i, nil, i->r.min);
		freeimage(i);
		flushimage(display, 1);
		runlockdisplay(display);
	}
	fprint(2, "readimage: %r\n");
	close(fd);
	goto restart;
}

void
threadmain(int argc, char **argv)
{
	Rune r;
	int jpeg;
	enum { AMOUSE, AKEY, AEND };
	Alt a[] = {
		[AMOUSE] {nil, nil, CHANRCV},
		[AKEY] {nil, &r, CHANRCV},
		[AEND] {nil, nil, CHANEND},
	};

	jpeg = 0;
	ARGBEGIN {
	case 'j':
		jpeg = 1;
		break;
	default: usage();
	} ARGEND;
	
	quotefmtinstall();
	if(argc != 1) usage();
	opencamera(argv[0]);
	
	if(initdraw(nil, nil, "camv") < 0)
		sysfatal("initdraw: %r");
	bg = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, 0xCCCCCCFF);
	screeninit();
	kc = initkeyboard(nil);
	if(kc == nil) sysfatal("initkeyboard: %r");
	mc = initmouse(nil, screen);
	if(mc == nil) sysfatal("initmouse: %r");
	threadcreate(resizethread, nil, mainstacksize);
	proccreate(jpeg ? jpegproc : videoproc, nil, mainstacksize);
	flushimage(display, 1);
	unlockdisplay(display);
	a[AMOUSE].c = mc->c;
	a[AMOUSE].v = &mc->Mouse;
	a[AKEY].c = kc->c;
	for(;;){
		switch(alt(a)){
		case AKEY:
			if(r == 'q' || r == Kdel)
				threadexitsall(nil);
			continue;
		case AMOUSE:
			break;
		default:
			threadexitsall("alt");
		}
		if(mc->buttons == 0)
			continue;
		rlockdisplay(display);
		if((mc->buttons & 4) != 0)
			rmb();
		else if((mc->buttons & 2) != 0)
			mmb();
		flushimage(display, 1);
		runlockdisplay(display);
	}
}
