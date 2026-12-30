/*
 * videofs: draw(3)'s video file for a machine without a decoder, in
 * software. It serves /dev/video/n, for draw connection n, which takes
 * the messages /dev/draw/n/video does; a picture goes to the client's
 * planes through /dev/draw/n/data.
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>
#include <avc.h>
#include "codec.h"

enum {
	Qroot,
	Qvideo,
	Qstream,	/* and the connection's number */

	Head	= 5,	/* size[4] type[1] */
	Maxside	= 128,	/* macroblocks */
	Stack	= 256*1024,
};

typedef struct Stream Stream;
struct Stream
{
	int	data;	/* /dev/draw/n/data */
	long	iounit;
	Channel	*c;	/* of Req*; nil ends it */
	char	err[ERRMAX];	/* it failed: every write's answer */

	uchar	*msg;	/* the message as it comes */
	ulong	nmsg, max;

	int	mbw, mbh, nsurf;	/* once open */
	Codec	*codec;
	uchar	*surf[Avcmaxsurf];
	Codecpic	pic[Avcmaxsurf];	/* what is in each */
	uchar	*load;	/* a 'y' message */

	ulong	frames, bad;
	uvlong	busy;
};

static void
usage(void)
{
	fprint(2, "usage: videofs [-D] [-m mtpt] [-s srvname]\n");
	threadexitsall("usage");
}

static void
fail(Stream *s, char *e)
{
	if(s->err[0] == 0)
		strecpy(s->err, s->err+sizeof s->err, e);
}

/* the dx by dy bytes at p, a row every stride, to plane id */
static int
load(Stream *s, ulong id, uchar *p, int stride, int dx, int dy)
{
	uchar *b;
	int y, n, i, rows;

	b = s->load;
	rows = (s->iounit - (1+4+4*4))/dx;
	if(rows < 1)
		return -1;
	for(y = 0; y < dy; y += n){
		n = dy - y;
		if(n > rows)
			n = rows;
		b[0] = 'y';
		BPLONG(b+1, id);
		BPLONG(b+5, 0);
		BPLONG(b+9, y);
		BPLONG(b+13, dx);
		BPLONG(b+17, y+n);
		for(i = 0; i < n; i++)
			memmove(b+21 + i*dx, p + (y+i)*stride, dx);
		if(write(s->data, b, 21 + n*dx) != 21 + n*dx)
			return -1;
	}
	return 0;
}

/* 'O' mbw[2] mbh[2] nsurf[1] */
static void
openmsg(Stream *s, uchar *p, ulong n)
{
	int i;

	if(s->codec != nil || n != 5){
		fail(s, "bad video message");
		return;
	}
	s->mbw = BGSHORT(p);
	s->mbh = BGSHORT(p+2);
	s->nsurf = p[4];
	if(s->mbw == 0 || s->mbh == 0 || s->mbw > Maxside || s->mbh > Maxside
	|| s->nsurf == 0 || s->nsurf > Avcmaxsurf){
		fail(s, "bad video size");
		return;
	}
	for(i = 0; i < s->nsurf; i++){
		s->surf[i] = mallocz(s->mbw*s->mbh*384, 1);
		if(s->surf[i] == nil){
			fail(s, "no memory");
			return;
		}
		s->pic[i].dx = s->mbw*16;
		s->pic[i].dy = s->mbh*16;
	}
	if((s->codec = codecopen(s->mbw, s->mbh)) == nil)
		fail(s, "no memory");
}

/* 'D' nparam[4] param[nparam] data */
static void
decodemsg(Stream *s, uchar *p, ulong n)
{
	ulong np;
	vlong t;
	char *e;

	if(s->codec == nil || n < 4 || (np = BGLONG(p)) < Avcpicsz || np >= n-4
	|| p[4] >= s->nsurf){
		fail(s, "bad video frame");
		return;
	}
	t = nsec();
	e = codecdecode(s->codec, p+4, np, p+4+np, n-4-np, s->surf[p[4]], &s->pic[p[4]]);
	s->busy += nsec() - t;
	s->frames++;
	if(e != nil)
		fail(s, e);
	if(e != nil || s->pic[p[4]].bad)
		s->bad++;
}

/* 'S' surf[1] yid[4] uid[4] vid[4] x[2] y[2] */
static void
showmsg(Stream *s, uchar *p, ulong n)
{
	uchar *f;
	Codecpic *c;
	int x, y, w, h;

	if(s->codec == nil || n != 17 || p[0] >= s->nsurf){
		fail(s, "bad video frame");
		return;
	}
	f = s->surf[p[0]];
	c = &s->pic[p[0]];
	x = BGSHORT(p+13);
	y = BGSHORT(p+15);
	w = s->mbw*16;
	h = s->mbh*16;
	if((x|y) & 1 || x+c->dx > w || y+c->dy > h){
		fail(s, "bad video frame");
		return;
	}
	if(load(s, BGLONG(p+1), f + y*w + x, w, c->dx, c->dy) < 0
	|| load(s, BGLONG(p+5), f + w*h + (y/2)*(w/2) + x/2, w/2, (c->dx+1)/2, (c->dy+1)/2) < 0
	|| load(s, BGLONG(p+9), f + w*h*5/4 + (y/2)*(w/2) + x/2, w/2, (c->dx+1)/2, (c->dy+1)/2) < 0)
		fail(s, "bad video plane");
}

/*
 * The messages in a write, or its part of one. A frame is decoded
 * after the write that ends with it is answered, so that the client
 * goes on meanwhile; if it fails, the next write says so.
 */
static void
dowrite(Stream *s, Req *r)
{
	uchar *p, *e;
	ulong n, m;

	p = (uchar*)r->ifcall.data;
	e = p + r->ifcall.count;
	while(s->err[0] == 0){
		if(s->nmsg >= Head && (n = BGLONG(s->msg)) == s->nmsg){
			s->nmsg = 0;
			if(s->msg[4] == 'D' && p == e && r != nil){
				r->ofcall.count = r->ifcall.count;
				respond(r, nil);
				r = nil;
			}
			switch(s->msg[4]){
			case 'O':
				openmsg(s, s->msg+Head, n-Head);
				break;
			case 'D':
				decodemsg(s, s->msg+Head, n-Head);
				break;
			case 'S':
				showmsg(s, s->msg+Head, n-Head);
				break;
			}
			continue;
		}
		if(p == e)
			break;
		n = Head;
		if(s->nmsg >= Head)
			n = BGLONG(s->msg);
		m = n - s->nmsg;
		if(m > e-p)
			m = e-p;
		memmove(s->msg + s->nmsg, p, m);
		s->nmsg += m;
		p += m;
		if(s->nmsg == Head){
			n = BGLONG(s->msg);
			if(n <= Head || n > s->max && s->msg[4] != 'D' || strchr("ODS", s->msg[4]) == nil)
				fail(s, "bad video message");
			else if(n > s->max){
				/* no macroblock takes more than 400 bytes */
				if(n > s->mbw*s->mbh*400 + 64*1024 + Avcparamsz
				|| (s->msg = realloc(s->msg, n)) == nil)
					fail(s, "bad video frame");
				s->max = n;
			}
		}
	}
	if(r != nil){
		r->ofcall.count = r->ifcall.count;
		respond(r, s->err[0] != 0 ? s->err : nil);
	}
}

static void
streamproc(void *a)
{
	Stream *s;
	Req *r;
	char buf[128];
	int i;

	s = a;
	threadsetname("stream");
	while((r = recvp(s->c)) != nil){
		if(r->ifcall.type == Twrite){
			dowrite(s, r);
			continue;
		}
		snprint(buf, sizeof buf, "h264 frames %lud bad %lud busy %llud\n",
			s->frames, s->bad, s->busy);
		readstr(r, buf);
		respond(r, nil);
	}
	if(s->codec != nil)
		codecclose(s->codec);
	for(i = 0; i < nelem(s->surf); i++)
		free(s->surf[i]);
	close(s->data);
	chanfree(s->c);
	free(s->load);
	free(s->msg);
	free(s);
}

static void
fsattach(Req *r)
{
	r->fid->qid = (Qid){Qroot, 0, QTDIR};
	r->ofcall.qid = r->fid->qid;
	respond(r, nil);
}

static char*
fswalk1(Fid *f, char *name, Qid *q)
{
	char *e;
	ulong n;

	switch(f->qid.path){
	case Qroot:
		if(strcmp(name, "..") == 0)
			break;
		if(strcmp(name, "video") != 0)
			return "file does not exist";
		f->qid = (Qid){Qvideo, 0, QTDIR};
		break;
	case Qvideo:
		if(strcmp(name, "..") == 0){
			f->qid = (Qid){Qroot, 0, QTDIR};
			break;
		}
		n = strtoul(name, &e, 10);
		if(e == name || *e != 0 || n > 1<<30)
			return "file does not exist";
		f->qid = (Qid){Qstream+n, 0, QTFILE};
		break;
	default:
		return "not a directory";
	}
	*q = f->qid;
	return nil;
}

static void
fillstat(Dir *d, uvlong path)
{
	memset(d, 0, sizeof *d);
	d->qid.path = path;
	d->uid = estrdup9p(getuser());
	d->gid = estrdup9p(d->uid);
	d->muid = estrdup9p("");
	d->atime = d->mtime = time(0);
	if(path >= Qstream){
		d->name = smprint("%llud", path-Qstream);
		d->mode = 0600;
	}else{
		d->name = estrdup9p(path == Qroot ? "/" : "video");
		d->mode = DMDIR|0500;
		d->qid.type = QTDIR;
	}
}

static int
rootgen(int i, Dir *d, void*)
{
	if(i != 0)
		return -1;
	fillstat(d, Qvideo);
	return 0;
}

static void
fsstat(Req *r)
{
	fillstat(&r->d, r->fid->qid.path);
	respond(r, nil);
}

static void
fsopen(Req *r)
{
	Stream *s;
	char name[64];

	if(r->fid->qid.type & QTDIR){
		respond(r, r->ifcall.mode == OREAD ? nil : "permission denied");
		return;
	}
	snprint(name, sizeof name, "/dev/draw/%llud/data", r->fid->qid.path-Qstream);
	s = emalloc9p(sizeof *s);
	memset(s, 0, sizeof *s);
	if((s->data = open(name, ORDWR|OCEXEC)) < 0){
		free(s);
		responderror(r);
		return;
	}
	s->iounit = iounit(s->data);
	if(s->iounit <= 0)
		s->iounit = 8192;
	s->load = emalloc9p(s->iounit);
	s->max = 64;
	s->msg = emalloc9p(s->max);
	s->c = chancreate(sizeof(Req*), 16);
	r->fid->aux = s;
	proccreate(streamproc, s, Stack);
	respond(r, nil);
}

static void
fsio(Req *r)
{
	Stream *s;

	if(r->fid->qid.type & QTDIR){
		if(r->fid->qid.path == Qroot)
			dirread9p(r, rootgen, nil);
		else
			r->ofcall.count = 0;
		respond(r, nil);
		return;
	}
	s = r->fid->aux;
	sendp(s->c, r);
}

static void
fsdestroyfid(Fid *f)
{
	Stream *s;

	if((s = f->aux) != nil)
		sendp(s->c, nil);
}

static Srv fs = {
	.attach	= fsattach,
	.walk1	= fswalk1,
	.stat	= fsstat,
	.open	= fsopen,
	.read	= fsio,
	.write	= fsio,
	.destroyfid	= fsdestroyfid,
};

void
threadmain(int argc, char **argv)
{
	char *mtpt, *srv;

	mtpt = "/dev";
	srv = nil;
	ARGBEGIN{
	case 'D':
		chatty9p++;
		break;
	case 'm':
		mtpt = EARGF(usage());
		break;
	case 's':
		srv = EARGF(usage());
		break;
	default:
		usage();
	}ARGEND
	if(argc != 0)
		usage();
	threadpostmountsrv(&fs, srv, mtpt, MAFTER);
	threadexits(nil);
}
