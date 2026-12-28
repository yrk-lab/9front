#include <u.h>
#include <libc.h>
#include <thread.h>
#include <draw.h>
#include <bio.h>
#include <mouse.h>
#include <keyboard.h>

Screen *scr;
Image *disp;
Mousectl *mc;
Keyboardctl *kc;
int ctlfd;
char *videoname, *yuvname;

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
	fprint(2, "usage: %s cam-device\n", argv0);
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

/* show the yuv file until it ends; -1 if that is not possible */
int
playyuv(void)
{
	Biobufhdr b;
	Video v;
	Rectangle sr;
	uchar *buf, *p;
	char *s;
	int i, n, fd;
	enum { Bufsz = 128*1024 };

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
	sr = Rect(0, 0, v.w<<16, v.h<<16);	/* yuvdraw's are 16.16 */
	n = v.w*v.h + 2*v.cw*v.ch;
	p = emalloc(n);
	while((s = Brdstr(&b, '\n', 1)) != nil){
		free(s);
		if(Bread(&b, p, n) != n)
			break;
		rlockdisplay(display);
		loadimage(v.plane[0], v.plane[0]->r, p, v.w*v.h);
		loadimage(v.plane[1], v.plane[1]->r, p + v.w*v.h, v.cw*v.ch);
		loadimage(v.plane[2], v.plane[2]->r, p + v.w*v.h + v.cw*v.ch, v.cw*v.ch);
		yuvdraw(disp, fit(v.w, v.h), v.plane[0], v.plane[1], v.plane[2], sr, v.flags);
		flushimage(display, 1);
		runlockdisplay(display);
	}
	fprint(2, "%s: %s: %r\n", argv0, yuvname);
	lockdisplay(display);
	for(i = 0; i < 3; i++)
		freeimage(v.plane[i]);
	unlockdisplay(display);
	free(p);
	free(buf);
	close(fd);
	return 0;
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
	enum { AMOUSE, AKEY, AEND };
	Alt a[] = {
		[AMOUSE] {nil, nil, CHANRCV},
		[AKEY] {nil, &r, CHANRCV},
		[AEND] {nil, nil, CHANEND},
	};

	ARGBEGIN {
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
	proccreate(videoproc, nil, mainstacksize);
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
