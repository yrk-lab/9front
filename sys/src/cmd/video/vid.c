/*
 * A stream of the draw device's video file (draw(3)), for hwdec and
 * video: frames in as the parser reads them, pictures out in three
 * plane images.
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <avc.h>
#include <h264.h>
#include "vid.h"

static int	vfd;
static int	mbw, mbh;	/* the stream's frame size; 0 not open yet */

/* a software decoder of our own, which ends when we do */
static void
startfs(void)
{
	int pid;

	rfork(RFNAMEG);
	switch(pid = rfork(RFPROC|RFFDG)){
	case -1:
		return;
	case 0:
		execl("/bin/videofs", "videofs", nil);
		_exits("exec");
	}
	while(waitpid() != pid)
		;
}

/* the hardware's file, or videofs's if it runs, or else run it */
void
vidinit(void)
{
	char hw[64], sw[64];

	snprint(hw, sizeof hw, "/dev/draw/%d/video", display->dirno);
	snprint(sw, sizeof sw, "/dev/video/%d", display->dirno);
	if((vfd = open(hw, ORDWR)) >= 0 || (vfd = open(sw, ORDWR)) >= 0)
		return;
	startfs();
	if((vfd = open(sw, ORDWR)) < 0)
		sysfatal("no video decoder: %r");
}

static void
send(uchar *m, long n)
{
	if(write(vfd, m, n) != n)
		sysfatal("video: %r");
}

/* decode the frame avcdecode read from the k bytes at p */
void
viddecode(Avc *a, uchar *p, ulong k)
{
	static uchar m[5+4+Avcparamsz];
	int n;

	if(mbw == 0){
		mbw = a->pic.mbw;
		mbh = a->pic.mbh;
		BPLONG(m, 5+5);
		m[4] = 'O';
		BPSHORT(m+5, mbw);
		BPSHORT(m+7, mbh);
		m[9] = a->dpbsize+1;
		send(m, 5+5);
	}else if(a->pic.mbw != mbw || a->pic.mbh != mbh)
		sysfatal("the frame size changes");
	n = avcpack(a, m+5+4);
	BPLONG(m, 5+4+n+k);
	m[4] = 'D';
	BPLONG(m+5, n);
	send(m, 5+4+n);
	send(p, k);
}

/* put the frame in surf in the planes, made if there are none */
void
vidshow(Avc *a, int surf, Image *plane[3])
{
	uchar m[5+17];
	Rectangle r;
	Avcsps *s;
	int i;

	s = a->cur;
	if(plane[0] == nil){
		r = Rect(0, 0, s->mbw*16 - s->crop[0]-s->crop[1], s->mbh*16 - s->crop[2]-s->crop[3]);
		plane[0] = allocimage(display, r, GREY8, 0, DNofill);
		r.max = Pt((r.max.x+1)/2, (r.max.y+1)/2);
		plane[1] = allocimage(display, r, GREY8, 0, DNofill);
		plane[2] = allocimage(display, r, GREY8, 0, DNofill);
		if(plane[0] == nil || plane[1] == nil || plane[2] == nil)
			sysfatal("no memory for the planes: %r");
		flushimage(display, 0);		/* the video file is to know them */
	}
	BPLONG(m, sizeof m);
	m[4] = 'S';
	m[5] = surf;
	for(i = 0; i < 3; i++)
		BPLONG(m+6+4*i, plane[i]->id);
	BPSHORT(m+18, s->crop[0]);
	BPSHORT(m+20, s->crop[2]);
	send(m, sizeof m);
}

/* frames a second; 25 if the stream does not say */
double
vidrate(Avc *a)
{
	double r;

	r = 0;
	if(a->cur->tick != 0)
		r = a->cur->timescale/(2.0*a->cur->tick);
	if(r < 1 || r > 240)
		r = 25;
	return r;
}

/* yuvdraw's flags for the stream's colours */
int
vidflags(Avc *a)
{
	Avcsps *s;
	int f;

	s = a->cur;
	f = 0;
	if(s->fullrange)
		f |= Yfull;
	if(s->matrix == 1 || s->matrix == 2 && s->mbh*16 >= 720)
		f |= Ybt709;
	return f;
}

/* the stream's counts, as text */
void
vidstats(void)
{
	char s[128];
	long n;

	n = pread(vfd, s, sizeof s - 1, 0);
	if(n > 0){
		s[n] = 0;
		print("%s", s);
	}
}
