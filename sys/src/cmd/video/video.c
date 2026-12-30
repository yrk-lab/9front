/*
 * video: plays a film, an MP4 file with H.264 in it or a raw H.264
 * byte stream, in the window: decoded by the draw device's video file
 * and drawn with 'V', so that no pixel passes through here. An MP4
 * file's AAC sound plays too, and the picture keeps to its time.
 *
 *	video [-1v] [-b box] [-r rate] file
 *
 * It fills the window, keeping its shape, and plays over and over; -1
 * plays once. -b plays in a part of the window, minx miny maxx maxy in
 * the screen's coordinates, for the program whose window it is: that has
 * the mouse and keyboard, and ends this with a note. -r gives the frames
 * a second, if a raw stream says none or the wrong number. -v prints the
 * times at the end. Space pauses, q or Del quits.
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <event.h>
#include <avc.h>
#include <h264.h>
#include "vid.h"
#include "mp4.h"
#include "src.h"
#include "sound.h"

static Src	src;
static Avc	a;
static Image	*plane[3];
static Rectangle	where;
static Rectangle	box;		/* where to play, if not in all of the window */
static int	flags;
static double	rate;
static vlong	when[Avcmaxsurf];	/* each surface's time in the film */
static int	begun;
static vlong	base;		/* when the film's time was 0 */
static vlong	at;		/* the last frame's time in it */
static int	waiting;	/* the picture in the planes is not shown yet */
static int	paused;
static int	nshown, nlate;
static Vblank	last;		/* the last blank waited for */
static vlong	decoding, drawing, began, idle;

static void
usage(void)
{
	fprint(2, "usage: video [-1v] [-b 'minx miny maxx maxy'] [-r rate] file\n");
	exits("usage");
}

/* the picture to the screen, to show at a flush or at once (Vblank's held) */
static void
paint(void)
{
	yuvdraw(screen, where, plane[0], plane[1], plane[2],
		Rect(0, 0, Dx(plane[0]->r)<<16, Dy(plane[0]->r)<<16), flags);
	flushimage(display, 0);
}

static void
redraw(void)
{
	paint();
	flushimage(display, 1);
}

/*
 * a window of our own over the box, as getwindow would cover all of the
 * window we were started in
 */
static void
boxwindow(void)
{
	Image *win;
	Screen *s;
	char name[64];
	int fd, n;

	display = initdisplay(nil, nil, nil);
	if(display == nil)
		sysfatal("initdisplay: %r");
	fd = open("/dev/winname", OREAD);
	if(fd < 0)
		sysfatal("open /dev/winname: %r");
	n = read(fd, name, sizeof name - 1);
	close(fd);
	if(n <= 0)
		sysfatal("read /dev/winname: %r");
	name[n] = 0;
	win = namedimage(display, name);
	if(win == nil)
		sysfatal("%s: %r", name);
	display->screenimage = win;	/* allocwindow looks at it */
	s = allocscreen(win, display->black, 0);
	if(s == nil)
		sysfatal("allocscreen: %r");
	screen = allocwindow(s, box, Refnone, DBlack);
	if(screen == nil)
		sysfatal("allocwindow: %r");
	display->screenimage = screen;
}

static void
place(void)
{
	Rectangle r;
	int w, h;

	r = screen->r;
	w = Dx(r);
	h = (vlong)w*Dy(plane[0]->r)/Dx(plane[0]->r);
	if(h > Dy(r)){
		h = Dy(r);
		w = (vlong)h*Dx(plane[0]->r)/Dy(plane[0]->r);
	}
	if(w < 1)
		w = 1;
	if(h < 1)
		h = 1;
	where.min.x = r.min.x + (Dx(r)-w)/2;
	where.min.y = r.min.y + (Dy(r)-h)/2;
	where.max = addpt(where.min, Pt(w, h));
	draw(screen, r, display->black, nil, ZP);
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0)
		sysfatal("getwindow: %r");
	if(plane[0] != nil){
		place();
		redraw();
	}
}

static void
done(void)
{
	double t;

	t = (nsec() - began - idle)/1e9;
	if(began != 0 && nshown > 0 && t > 0){
		print("%d frames, %.1f a second, %d late\n", nshown, nshown/t, nlate);
		print("decoding %.2f ms, drawing %.2f ms a frame\n",
			decoding/1e6/nshown, drawing/1e6/nshown);
	}
}

/* what the mouse and keyboard say; waits while paused */
static void
events(int verbose)
{
	Event e;
	vlong t;

	if(Dx(box) > 0)
		return;
	t = nsec();
	while(paused || ecanread(Emouse|Ekeyboard)){
		if(event(&e) != Ekeyboard)
			continue;
		switch(e.kbdc){
		case ' ':
			paused = !paused;
			soundpause(paused);
			break;
		case 'q':
		case 0x7F:
			if(verbose)
				done();
			exits(nil);
		}
	}
	t = nsec() - t;
	idle += t;
	base += t;
}

/*
 * Wait for the vertical blank nearest the time a frame is due, t in
 * the film, or the next if that has passed: a picture drawn at any
 * other time tears. 0 if it is too late to show it.
 */
static int
pace(vlong t)
{
	static vlong period;
	Vblank b;
	vlong now, due, heard, off;

	now = nsec();
	if(!begun){
		soundstart(src.mp4);
		now = nsec();
		base = now - t;
	}
	heard = soundtime();
	if(heard >= 0){
		off = now - heard - base;
		if(!begun || off > 200000000 || off < -200000000)
			base += off;
		else
			base += off/16;		/* the sound's time comes in steps */
	}
	begun = 1;
	due = base + t;
	if(now - due > 1e9/rate){	/* a whole frame */
		nlate++;
		if(heard >= 0)
			return 0;
		base = now - t;		/* do not hurry after it */
	}else for(;;){
		if(waitvblank(display, &b) < 0){
			now = due - nsec();
			if(now > 0)
				sleep(now/1000000);
			break;
		}
		if(b.msc == last.msc+1)	/* not if the window changed monitors */
			period = b.ust - last.ust;
		last = b;
		if(b.ust + period/2 >= due)
			break;
	}
	return 1;
}

/* the first picture is there: its rate, colours and place */
static void
first(void)
{
	if(rate <= 0){
		rate = vidrate(&a);
		if(src.mp4 != nil)
			rate = srcrate(&src);
	}
	flags = Ysmooth|vidflags(&a);
	yuvdraw(screen, ZR, plane[0], plane[1], plane[2], ZR, flags);	/* nothing, to see if it can */
	if(flushimage(display, 0) < 0)
		sysfatal("this kernel draws no video: %r");
	place();
	began = nsec();
}

/* show the picture in the planes, if it has not been, when it is due */
static void
present(int verbose)
{
	vlong t;
	int held;

	if(!waiting)
		return;
	waiting = 0;
	if(began == 0)
		first();
	events(verbose);
	/*
	 * Where drawing is held back until a flush it is done
	 * before the blank: it takes longer than the blank does.
	 */
	held = last.held;
	if(held){
		t = nsec();
		paint();
		drawing += nsec() - t;
	}
	if(!pace(at))
		return;
	t = nsec();
	if(!held)
		paint();
	flushimage(display, 1);
	drawing += nsec() - t;
}

/*
 * The pictures the last frame brought, to the planes one by one. The
 * last stays there until the next frame is on its way to the decoder,
 * which then works while this one is drawn and waits for its time.
 */
static void
shows(int verbose)
{
	vlong t;
	int i;

	for(i = 0; i < a.nshow; i++){
		present(verbose);
		t = nsec();
		vidshow(&a, a.show[i], plane);
		decoding += nsec() - t;
		at = begun? at + (vlong)(1e9/rate): 0;
		if(when[a.show[i]] != -1)
			at = when[a.show[i]];
		nshown++;
		waiting = 1;
	}
}

void
main(int argc, char **argv)
{
	uchar *p;
	long n;
	ulong k;
	int r, once, verbose;
	vlong t, w;
	char *f[4];

	once = verbose = 0;
	ARGBEGIN{
	case '1':
		once = 1;
		break;
	case 'b':
		if(tokenize(EARGF(usage()), f, 4) != 4)
			usage();
		box = Rect(atoi(f[0]), atoi(f[1]), atoi(f[2]), atoi(f[3]));
		if(badrect(box))
			usage();
		break;
	case 'r':
		rate = atof(EARGF(usage()));
		if(rate < 1 || rate > 240)
			usage();
		break;
	case 'v':
		verbose = 1;
		break;
	default:
		usage();
	}ARGEND
	if(argc != 1)
		usage();
	if(srcopen(&src, argv[0]) < 0)
		sysfatal("%s: %r", argv[0]);
	if(Dx(box) > 0)
		boxwindow();
	else if(initdraw(nil, nil, "video") < 0)
		sysfatal("initdraw: %r");
	vidinit();
	if(Dx(box) == 0)
		einit(Emouse|Ekeyboard);
	atexit(soundstop);
	do{
		n = nshown;
		begun = 0;
		srcrewind(&src);
		for(;;){
			t = nsec();
			if(!srcnext(&src, &p, &k, &w))
				break;
			r = avcdecode(&a, p, k);
			if(r > 0){
				when[a.pic.surf] = w;
				viddecode(&a, p, k);
			}
			decoding += nsec() - t;
			if(r < 0){
				fprint(2, "video: %s\n", a.err);
				continue;
			}
			present(verbose);
			shows(verbose);
		}
		a.nshow = 0;
		avcflush(&a);
		shows(verbose);
		present(verbose);
		t = base + at + 1e9/rate - nsec();	/* the last frame's turn */
		if(begun && t > 0)
			sleep(t/1000000);
	}while(!once && nshown > n);
	if(verbose)
		done();
	exits(nil);
}
