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

char user[] = "cam";

Cam *cams;
int nunit;
VCUnit **unit;
Iface **unitif;

int uvcver;
QLock ctllock;

int debug;

int
getframedesc(Cam *c, int i, int j, Format **fp, VSUncompressedFrame **gp)
{
	Format *f;

	if(i >= c->nformat) return -1;
	f = c->format[i];
	if(f == nil) return -1;
	if(j >= f->nframe) return -1;
	if(f->frame[j] == nil) return -1;
	if(fp != nil) *fp = f;
	if(gp != nil) *gp = f->frame[j];
	return 0;
}

/* YUY2's GUID; the other uncompressed formats are not for us */
static uchar yuy2[16] = {
	0x59, 0x55, 0x59, 0x32, 0x00, 0x00, 0x10, 0x00,
	0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71,
};

static Format*
addformat(Cam *c, int i)
{
	Format *f;

	if(i >= c->nformat){
		c->format = realloc(c->format, (i + 1) * sizeof(void *));
		if(c->format == nil)
			sysfatal("realloc: %r");
		memset(c->format + c->nformat, 0, (i + 1 - c->nformat) * sizeof(void *));
		c->nformat = i + 1;
	}
	f = emallocz(sizeof(Format), 1);
	c->format[i] = f;
	if(c->pc.bFormatIndex == 0)
		c->pc.bFormatIndex = i;
	return f;
}

static void
addframe(Format *f, VSUncompressedFrame *g)
{
	int i, n;

	/* a range is three intervals */
	n = g->bLength < 26 ? 0 : g->bFrameIntervalType == 0 ? 3 : g->bFrameIntervalType;
	if(n == 0 || g->bLength < 26+4*n)
		return;
	i = g->bFrameIndex;
	if(i >= f->nframe){
		f->frame = realloc(f->frame, (i + 1) * sizeof(void *));
		if(f->frame == nil)
			sysfatal("realloc: %r");
		memset(f->frame + f->nframe, 0, (i + 1 - f->nframe) * sizeof(void *));
		f->nframe = i + 1;
	}
	f->frame[i] = g;
}

static void
parsevcdesc(Dev *dev, Desc *d)
{
	VCDescriptor *vdp;
	VSUncompressedFormat *u;
	static Cam *cam;
	static Format *format;
	int i;

	if(d == nil || d->iface == nil) return;
	vdp = (VCDescriptor *) &d->data;
	if(vdp->bDescriptorType != 0x24) return;
	if(Class(d->iface->csp) != CC_VIDEO) return;
	switch(Subclass(d->iface->csp)){
	case SC_VIDEOSTREAMING:
		switch(vdp->bDescriptorSubtype){
		case VS_INPUT_HEADER:
			format = nil;
			cam = emallocz(sizeof(Cam), 1);
			cam->dev = dev;
			cam->iface = d->iface;
			cam->hdr = (VSInputHeader *) vdp;
			cam->work.l = cam->idle.l = &cam->qulock;
			cam->next = cams;
			cams = cam;
			break;
		case VS_FORMAT_UNCOMPRESSED:
			format = nil;
			u = (VSUncompressedFormat*)vdp;
			if(cam == nil || u->bLength < 27 || memcmp(u->guidFormat, yuy2, sizeof yuy2) != 0)
				break;
			format = addformat(cam, u->bFormatIndex);
			strcpy(format->name, "YUY2");
			format->bpp = u->bBitsPerPixel;
			format->defframe = u->bDefaultFrameIndex;
			break;
		case VS_FORMAT_MJPEG:
			format = nil;
			if(cam == nil || vdp->bLength < 11)
				break;
			format = addformat(cam, ((VSMJPEGFormat*)vdp)->bFormatIndex);
			strcpy(format->name, "MJPG");
			format->mjpeg = 1;
			format->defframe = ((VSMJPEGFormat*)vdp)->bDefaultFrameIndex;
			break;
		case VS_FORMAT_MPEG2TS:
		case VS_FORMAT_DV:
		case VS_FORMAT_FRAME_BASED:
		case VS_FORMAT_STREAM_BASED:
		case VS_FORMAT_H264:
		case VS_FORMAT_VP8:
			format = nil;
			break;
		case VS_FRAME_UNCOMPRESSED:
		case VS_FRAME_MJPEG:
			if(format != nil)
				addframe(format, (VSUncompressedFrame*)vdp);
			break;
		}
		break;
	case SC_VIDEOCONTROL:
		switch(vdp->bDescriptorSubtype){
		case VC_HEADER:
			if(vdp->bLength >= 5)
				uvcver = GET2(((VCHeader*)vdp)->bcdUVC);
			break;
		case VC_INPUT_TERMINAL:
		case VC_OUTPUT_TERMINAL:
		case VC_SELECTOR_UNIT:
		case VC_PROCESSING_UNIT:
		case VC_ENCODING_UNIT:
		case VC_EXTENSION_UNIT:
			i = ((VCUnit*)vdp)->bUnitID;
			if(i >= nunit){
				unit = realloc(unit, (i + 1) * sizeof(void *));
				unitif = realloc(unitif, (i + 1) * sizeof(Iface *));
				memset(unit + nunit, 0, (i + 1 - nunit) * sizeof(void *));
				memset(unitif + nunit, 0, (i + 1 - nunit) * sizeof(void *));
				nunit = i + 1;
			}
			unit[i] = (void*)vdp;
			unitif[i] = d->iface;
			break;
		}
		break;
	}
}

static void
createfiles(File *root, char *devname, Cam *c)
{
	char buf[512];
	File *d;
	int i;
	
	snprint(buf, sizeof(buf), "cam%s.%d", devname, c->iface->id);
	d = createfile(root, buf, user, DMDIR|0555, c);
	c->ctlfile = createfile(d, "ctl", user, 0666, c);
	c->formatsfile = createfile(d, "formats", user, 0444, c);
	c->videofile = createfile(d, "video", user, 0444, c);
	c->framefile = createfile(d, "frame", user, 0444, c);
	c->yuvfile = createfile(d, "yuv", user, 0444, c);
	for(i = 0; i < c->nformat; i++)
		if(c->format[i] != nil && c->format[i]->mjpeg){
			c->mjpegfile = createfile(d, "mjpeg", user, 0444, c);
			break;
		}
	c->descfile = createfile(d, "desc", user, 0444, c);
}

static char *
formatread(Cam *c)
{
	int i, j, k;
	Fmt fmt;
	Format *f;
	VSUncompressedFrame *g;
	
	fmtstrinit(&fmt);
	for(i = 0; i < c->nformat; i++){
		f = c->format[i];
		if(f == nil) continue;
		for(j = 0; j < f->nframe; j++){
			if((g = f->frame[j]) == nil) continue;
			fmtprint(&fmt, "%dx%d", GET2(g->wWidth), GET2(g->wHeight));
			if(f->bpp != 0)
				fmtprint(&fmt, "x%d", f->bpp);
			fmtprint(&fmt, "-%s ", f->name);
			if(g->bFrameIntervalType == 0)
				fmtprint(&fmt, "%.2f-%.2f\n", 10e6 / (u32int)GET4(g->dwFrameInterval[0]), 10e6 / (u32int)GET4(g->dwFrameInterval[1]));
			else
				for(k = 0; k < g->bFrameIntervalType; k++)
					fmtprint(&fmt, "%.2f%c", 10e6 / (u32int)GET4(g->dwFrameInterval[k]), k == g->bFrameIntervalType - 1 ? '\n' : ',');
		}
	}
	return fmtstrflush(&fmt);
}

static char *
descread(Cam *c)
{
	Fmt fmt;
	int i;
	Usbdev *ud;
	Desc *d;
	VCDescriptor *vdp;

	ud = c->dev->usb;
	fmtstrinit(&fmt);
	for(i = 0; i < nelem(ud->ddesc); i++){
		d = ud->ddesc[i];
		if(d == nil) continue;
		vdp = (VCDescriptor *) &d->data;
		if(vdp->bDescriptorType != 0x24) continue;
		if(Class(d->iface->csp) != CC_VIDEO) continue;
		printDescriptor(&fmt, d->iface, vdp);
	}
	printProbeControl(&fmt, &c->pc);
	return fmtstrflush(&fmt);
}

typedef struct ReadState ReadState;
struct ReadState {
	int len;
	char *buf;
};

static void
strread(Req *req, char *str, int len)
{
	ReadState *rs;
	
	if(req->fid->aux != nil){
		free(((ReadState*)req->fid->aux)->buf);
		free(req->fid->aux);
		req->fid->aux = nil;
	}
	if(str == nil)
		return;
	rs = emallocz(sizeof(ReadState), 1);
	rs->len = len < 0 ? strlen(str) : len;
	rs->buf = str;
	req->fid->aux = rs;
}

/* the kind of frames that f gives, or -1 */
static int
framekind(File *f)
{
	Cam *c;

	if(f == nil || f->aux == nil)
		return -1;
	c = f->aux;
	if(f == c->videofile)
		return Kvideo;
	if(f == c->framefile)
		return Kframe;
	if(f == c->yuvfile)
		return Kyuv;
	if(f == c->mjpegfile)
		return Kmjpeg;
	return -1;
}

static void
fsread(Req *req)
{
	File *f;
	Cam *c;
	ReadState *rs;

	if(req->fid == nil || req->fid->file == nil || req->fid->file->aux == nil){
		respond(req, "the front fell off");
		return;
	}
	f = req->fid->file;
	c = f->aux;
	if(framekind(f) >= 0){
		videoread(req, c);
		return;
	}
	if(req->fid->aux == nil || req->ifcall.offset == 0)
		if(f == c->formatsfile)
			strread(req, formatread(c), -1);
		else if(f == c->ctlfile){
			qlock(&ctllock);
			strread(req, ctlread(c), -1);
			qunlock(&ctllock);
		}else if(f == c->descfile)
			strread(req, descread(c), -1);
	if((rs = req->fid->aux) == nil){
		respond(req, "the front fell off");
		return;
	}
	readbuf(req, rs->buf, rs->len);
	respond(req, nil);
}

static void
fswrite(Req *req)
{
	File *f;
	Cam *c;
	char *s;
	int n;

	if(req->fid == nil || req->fid->file == nil || req->fid->file->aux == nil){
err:		respond(req, "the front fell off");
		return;
	}
	f = req->fid->file;
	c = f->aux;
	if(f != c->ctlfile)
		goto err;
	for(n = 0; n < req->ifcall.count; n++)
		if(req->ifcall.data[n] == '\n')
			break;
	s = emallocz(n+1, 0);
	memcpy(s, req->ifcall.data, n);
	s[n] = 0;
	werrstr("invalid argument");
	qlock(&ctllock);
	n = ctlwrite(c, s);
	qunlock(&ctllock);
	if(n < 0)
		responderror(req);
	else{
		req->ofcall.count = req->ifcall.count;
		respond(req, nil);
	}
	free(s);
}

static void
fsdestroyfid(Fid *fid)
{
	ReadState *rs;

	if(fid->omode == -1)
		return;
	rs = fid->aux;
	if(rs != nil){
		free(rs->buf);
		free(rs);
	}
	if(framekind(fid->file) >= 0)
		videoclose(fid->file->aux);
}

static void
fsopen(Req *req)
{
	int kind;

	if((req->ofcall.qid.type & QTDIR) != 0){
		respond(req, nil);
		return;
	}
	if(req->fid == nil || req->fid->file == nil || req->fid->file->aux == nil){
		respond(req, "the front fell off");
		return;
	}
	kind = framekind(req->fid->file);
	if(kind >= 0 && videoopen(req->fid->file->aux, kind) < 0){
		responderror(req);
		return;
	}
	respond(req, nil);
}

static void
fsflush(Req *req)
{
	if(req->oldreq->ifcall.type == Tread && framekind(req->oldreq->fid->file) >= 0)
		videoflush(req->oldreq, req->oldreq->fid->file->aux);
	respond(req, nil);
}

static void
usage(void)
{
	fprint(2, "usage: %s [-d] devid\n", argv0);
	threadexits("usage");
}

static Srv fs = {
	.open = fsopen,
	.read = fsread,
	.write = fswrite,
	.flush = fsflush,
	.destroyfid = fsdestroyfid,
};

void
threadmain(int argc, char* argv[])
{
	int i;
	Dev *d;
	Usbdev *ud;
	char buf[512];
	Cam *c;
	Format *f;
	VSUncompressedFrame *g;

	ARGBEGIN{
	case 'd':
		debug++;
		break;
	default:
		usage();
	}ARGEND;
	if(argc != 1)
		usage();
	d = getdev(*argv);
	if(d == nil)
		sysfatal("getdev: %r");
	ud = d->usb;
	for(i = 0; i < nelem(ud->ddesc); i++)
		parsevcdesc(d, ud->ddesc[i]);
	if(cams == nil)
		sysfatal("no input streams");
	for(c = cams; c != nil; c = c->next){
		if(c->nformat == 0)
			continue;
		f = c->format[c->pc.bFormatIndex];
		c->pc.bFrameIndex = f->defframe;
		if(getframedesc(c, c->pc.bFormatIndex, c->pc.bFrameIndex, nil, &g) == 0)
			PUT4(c->pc.dwFrameInterval, GET4(g->dwDefaultFrameInterval));
	}
	fs.tree = alloctree(user, "usb", DMDIR|0555, nil);
	for(c = cams; c != nil; c = c->next)
		createfiles(fs.tree->root, d->hname, c);
	snprint(buf, sizeof buf, "%d.cam", d->id);
	threadpostsharesrv(&fs, nil, "usb", buf);
	threadexits(nil);
}
