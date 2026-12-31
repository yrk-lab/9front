#include <u.h>
#include <libc.h>
#include <ctype.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>
#include <bio.h>
#include "usb.h"
#include "uvc.h"
#include "planes.h"
#include "dat.h"
#include "fns.h"

/*
 * Two procs run while a file of frames is open.  Capproc only puts the
 * camera's packets together, as the kernel holds about 30 ms of them.
 * Cvtproc makes the newest frame into what is read, once there is a read
 * for it; frames that no one is in time for are dropped.
 */

enum {
	Stack	= 16*1024,

	/* bits of a payload header's second byte */
	Hfid	= 1<<0,		/* flips from frame to frame */
	Heof	= 1<<1,		/* the frame's last payload */
	Herr	= 1<<6,

	Hdrsz	= 256,		/* room for the text before a frame */
};

static int
planesize(Planes *p)
{
	return p->stride * (p->h+15 & ~15);
}

/* the frame in b as c->kind wants it, into c->out; returns its size */
static int
convert(Cam *c, Buf *b)
{
	Planes *o;
	char *s, *e, *chroma;

	if(c->kind == Kmjpeg){
		memmove(c->out, b->p, b->n);
		return b->n;
	}
	o = &c->pic;
	if(c->fmt->mjpeg){
		if(jpegplanes(b->p, b->n, o) < 0)
			return -1;
	}else
		yuy2planes(b->p, o);
	s = (char*)c->out;
	e = s+Hdrsz;
	if(c->kind != Kyuv){
		s = seprint(s, e, "%11s %11d %11d %11d %11d ", "b8g8r8", 0, 0, o->w, o->h);
		return s-(char*)c->out + planesrgb(o, (uchar*)s);
	}
	if(!c->head){
		c->head = 1;
		chroma = "444";
		if(o->ch != o->h)
			chroma = "420jpeg";
		else if(o->cw != o->w)
			chroma = "422";
		s = seprint(s, e, "YUV4MPEG2 W%d H%d F10000000:%ud Ip A1:1 C%s XCOLORRANGE=%s\n",
			o->w, o->h, GET4(c->pc.dwFrameInterval), chroma, o->full ? "FULL" : "LIMITED");
	}
	s = seprint(s, e, "FRAME Xseq=%lud Xnsec=%lld\n", b->seq, b->time);
	return s-(char*)c->out + planespack(o, (uchar*)s);
}

/*
 * Answers r if there is something to: 1, or -1 for an error. qulock is held.
 * The frames are one stream of bytes, and a read gets those at its offset,
 * up to the end of a frame. So a reader can have several reads waiting,
 * which may arrive here in any order.
 */
static int
answer(Cam *c, Req *r)
{
	vlong o;
	int n;

	if(c->eof){
		c->eof = 0;
		r->ofcall.count = 0;
		return 1;
	}
	if(c->outn == 0)
		return 0;
	o = r->ifcall.offset - c->base;
	if(o < 0){
		werrstr("read of an earlier frame");
		return -1;
	}
	if(o >= c->outn)
		return 0;
	n = c->outn - o;
	if(n > r->ifcall.count)
		n = r->ifcall.count;
	memmove(r->ofcall.data, c->out + o, n);
	r->ofcall.count = n;
	c->left -= n;
	if(c->left <= 0){
		c->base += c->outn;
		c->outn = 0;
		if(c->kind == Kframe)
			c->eof = 1;
	}
	return 1;
}

/* a read that can be answered, out of the queue; qulock is held */
static Req*
answered(Cam *c, char **err)
{
	static char buf[ERRMAX];
	Req *r, **l;
	int n;

	*err = nil;
	for(l = &c->delreq; (r = *l) != nil; l = (Req**)&r->qu.next){
		if(c->err[0] != 0)
			*err = c->err;
		else{
			n = answer(c, r);
			if(n == 0)
				continue;
			if(n < 0){
				rerrstr(buf, sizeof buf);
				*err = buf;
			}
		}
		*l = (Req*)r->qu.next;
		return r;
	}
	return nil;
}

static void
freestream(Cam *c)
{
	int i;

	for(i = 0; i < Nbuf; i++){
		free(c->buf[i].p);
		c->buf[i].p = nil;
	}
	free(c->pic.y);
	c->pic.y = nil;
	free(c->out);
	c->out = nil;
	c->freeb = nil;
	c->ready = nil;
}

static int
mkstream(Cam *c, VSUncompressedFrame *f)
{
	int i, n;
	uint max;
	Planes *o;

	o = &c->pic;
	memset(o, 0, sizeof *o);
	o->w = GET2(f->wWidth);
	o->h = GET2(f->wHeight);
	if(o->w == 0 || o->h == 0){
		werrstr("camera gives no size");
		return -1;
	}
	o->stride = o->w+15 & ~15;
	n = planesize(o);

	c->frsz = o->w*o->h*2;
	if(c->fmt->mjpeg){
		max = GET4(c->pc.dwMaxVideoFrameSize);
		if(max > 2*c->frsz)
			max = 2*c->frsz;
		if(max > c->frsz)
			c->frsz = max;
	}
	o->y = malloc(3*n);
	c->out = malloc(Hdrsz + (c->frsz > 3*n ? c->frsz : 3*n));
	if(o->y == nil || c->out == nil)
		goto Err;
	o->u = o->y + n;
	o->v = o->u + n;
	for(i = 0; i < Nbuf; i++){
		c->buf[i].p = malloc(c->frsz);
		if(c->buf[i].p == nil)
			goto Err;
		c->buf[i].next = c->freeb;
		c->freeb = &c->buf[i];
	}
	c->base = 0;
	c->outn = c->left = 0;
	c->head = 0;
	c->eof = 0;
	c->err[0] = 0;
	return 0;
Err:
	freestream(c);
	return -1;
}

/*
 * From its first marker to its last, and something between them.  Capture
 * dongles send an empty picture where they have no new one, and a few cut
 * short when they start.
 */
static int
wholejpeg(uchar *p, int n)
{
	while(n > 4 && p[n-1] == 0)	/* padding */
		n--;
	return n > 4 && p[0] == 0xFF && p[1] == 0xD8 && p[n-2] == 0xFF && p[n-1] == 0xD9;
}

/* a frame ends in b: if it is whole, it is now the newest; returns what to fill next */
static Buf*
frame(Cam *c, Buf *b, int bad)
{
	Buf *n;

	if(c->fmt->mjpeg){
		if(!wholejpeg(b->p, b->n))
			bad = 1;
	}else if(b->n != c->frsz)
		bad = 1;
	if(bad){
		b->n = 0;
		return b;
	}
	b->time = nsec();
	qlock(&c->qulock);
	n = c->ready;
	if(n == nil){
		n = c->freeb;
		c->freeb = n->next;
	}
	c->ready = b;
	rwakeup(&c->work);
	qunlock(&c->qulock);
	n->n = 0;
	return n;
}

static void
capproc(void *v)
{
	Cam *c;
	Buf *b;
	uchar *buf;
	int n, sz, fid, bad;
	ulong seq;

	c = v;
	threadsetname("capture");
	sz = c->ep->maxpkt * c->ep->ep->ntds;
	buf = emallocz(sz, 0);
	qlock(&c->qulock);
	b = c->freeb;
	c->freeb = b->next;
	qunlock(&c->qulock);
	b->n = 0;
	seq = 0;
	fid = -1;
	bad = 0;
	while(!c->abort){
		n = read(c->ep->dfd, buf, sz);
		if(n < 0)
			break;
		if(n == 0){
			/* usbxhci doesn't wait for packets */
			sleep(1);
			continue;
		}
		if(n < 2 || buf[0] < 2 || buf[0] > n){
			bad = 1;
			continue;
		}
		if((buf[1] & Hfid) != fid){
			/* the last frame had no Heof */
			if(b->n > 0){
				b->seq = seq++;
				b = frame(c, b, bad);
			}
			bad = 0;
			fid = buf[1] & Hfid;
		}
		if(buf[1] & Herr)
			bad = 1;
		n -= buf[0];
		if(n > c->frsz - b->n){
			n = c->frsz - b->n;
			bad = 1;
		}
		memmove(b->p + b->n, buf + buf[0], n);
		b->n += n;
		if((buf[1] & Heof) && b->n > 0){
			b->seq = seq++;
			b = frame(c, b, bad);
			bad = 0;
		}
	}
	free(buf);
	qlock(&c->qulock);
	if(!c->abort)
		rerrstr(c->err, sizeof c->err);
	rwakeup(&c->work);
	qunlock(&c->qulock);

	/* videoclose interrupts us, so be here */
	while(!c->abort)
		sleep(100);
	qlock(&c->qulock);
	c->capturing = 0;
	rwakeup(&c->work);
	qunlock(&c->qulock);
}

static void
cvtproc(void *v)
{
	Cam *c;
	Buf *b;
	Req *r;
	char *err;
	int n;

	c = v;
	threadsetname("convert");
	qlock(&c->qulock);
	while(c->capturing){
		r = answered(c, &err);
		if(r != nil){
			/* may close the file, so not with the lock */
			qunlock(&c->qulock);
			respond(r, err);
			qlock(&c->qulock);
			continue;
		}
		if(c->delreq == nil || c->outn != 0 || c->ready == nil){
			rsleep(&c->work);
			continue;
		}
		b = c->ready;
		c->ready = nil;
		qunlock(&c->qulock);
		n = convert(c, b);
		qlock(&c->qulock);
		b->next = c->freeb;
		c->freeb = b;
		if(n > 0)
			c->outn = c->left = n;
	}
	while((r = c->delreq) != nil){
		c->delreq = (Req*)r->qu.next;
		respond(r, "camera closed");
	}
	qunlock(&c->qulock);

	closedev(c->ep);
	c->ep = nil;
	qlock(&ctllock);
	setalt(c->dev, c->iface);
	qunlock(&ctllock);
	freestream(c);

	qlock(&c->qulock);
	c->active = 0;
	rwakeupall(&c->idle);
	qunlock(&c->qulock);
}

/* the smallest endpoint with room for the payloads the camera asks for */
static Ep*
selbw(Cam *c, Ep *ep)
{
	Ep *best;
	int need, n, min;

	need = GET4(c->pc.dwMaxPayloadTransferSize);
	best = nil;
	min = 0;
	for(; ep != nil; ep = ep->next){
		if(ep->iface->id != c->iface->id || ep->type != Eiso)
			continue;
		n = ep->maxpkt * ep->ntds;
		if(need == 0){
			/* it doesn't say: the largest */
			if(n > min){
				best = ep;
				min = n;
			}
		}else if(n >= need && (best == nil || n < min)){
			best = ep;
			min = n;
		}
	}
	if(best == nil)
		werrstr("no bandwidth for payloads of %d bytes", need);
	return best;
}

/* agree with the camera on c->pc */
static int
probe(Cam *c)
{
	ProbeControl *pc;
	Dev *d;
	int n;

	d = c->dev;
	pc = &c->pc;
	/* its size is that of the camera's version */
	n = 48;
	if(uvcver < 0x150)
		n = 34;
	if(uvcver < 0x110)
		n = 26;

	/* what an earlier answer said is not asked for again */
	memset((uchar*)pc + 8, 0, sizeof *pc - 8);
	PUT2(pc->bmHint, 1);	/* keep the frame interval */
	if(usbcmd(d, 0x21, SET_CUR, VS_PROBE_CONTROL << 8, c->iface->id, (uchar*)pc, n) < n
	|| usbcmd(d, 0xA1, GET_CUR, VS_PROBE_CONTROL << 8, c->iface->id, (uchar*)pc, n) < 26
	|| usbcmd(d, 0x21, SET_CUR, VS_COMMIT_CONTROL << 8, c->iface->id, (uchar*)pc, n) < n)
		return -1;
	return 0;
}

static int
start(Cam *c)
{
	Dev *d;
	Ep *e;
	VSUncompressedFrame *f;

	d = c->dev;
	if(setalt(d, c->iface) < 0 || probe(c) < 0)
		return -1;
	if(getframedesc(c, c->pc.bFormatIndex, c->pc.bFrameIndex, &c->fmt, &f) < 0){
		werrstr("camera wants an unknown format %d,%d", c->pc.bFormatIndex, c->pc.bFrameIndex);
		return -1;
	}
	if(c->kind == Kmjpeg && !c->fmt->mjpeg){
		werrstr("the format is not MJPG");
		return -1;
	}
	if((e = selbw(c, d->usb->ep[c->hdr->bEndpointAddress & Epmax])) == nil)
		return -1;
	if(mkstream(c, f) < 0)
		return -1;
	if(setalt(d, e->iface) < 0)
		goto Err;
	c->ep = openep(d, e);
	if(c->ep == nil)
		goto Err;
	devctl(c->ep, "uframes 1");
	if(opendevdata(c->ep, OREAD) < 0){
		closedev(c->ep);
		c->ep = nil;
		goto Err;
	}
	return 0;
Err:
	freestream(c);
	return -1;
}

int
videoopen(Cam *c, int kind)
{
	char err[ERRMAX];
	int r;

	qlock(&c->qulock);
	while(c->active && c->abort)
		rsleep(&c->idle);
	if(c->active){
		qunlock(&c->qulock);
		werrstr("already in use");
		return -1;
	}
	c->kind = kind;
	qlock(&ctllock);
	r = start(c);
	if(r < 0){
		rerrstr(err, sizeof err);
		setalt(c->dev, c->iface);
		errstr(err, sizeof err);
	}
	qunlock(&ctllock);
	if(r == 0){
		c->abort = 0;
		c->active = 1;
		c->capturing = 1;
	}
	qunlock(&c->qulock);
	if(r < 0)
		return -1;
	c->capid = proccreate(capproc, c, Stack);
	proccreate(cvtproc, c, Stack);
	return 0;
}

/* respond may call this from cvtproc: it can't wait for anything */
void
videoclose(Cam *c)
{
	c->abort = 1;
	threadint(c->capid);
}

void
videoread(Req *r, Cam *c)
{
	Req **l;

	qlock(&c->qulock);
	if(c->delreq == nil && c->err[0] == 0 && answer(c, r) > 0){
		qunlock(&c->qulock);
		respond(r, nil);
		return;
	}
	for(l = &c->delreq; *l != nil; l = (Req**)&(*l)->qu.next)
		;
	r->qu.next = nil;
	*l = r;
	rwakeup(&c->work);
	qunlock(&c->qulock);
}

void
videoflush(Req *r, Cam *c)
{
	Req **l;

	qlock(&c->qulock);
	for(l = &c->delreq; *l != nil && *l != r; l = (Req**)&(*l)->qu.next)
		;
	if(*l != nil)
		*l = (Req*)r->qu.next;
	else
		r = nil;
	qunlock(&c->qulock);
	if(r != nil)
		respond(r, "interrupted");
}
