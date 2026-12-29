/*
 * VGA controller
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"
#include "../port/video.h"

extern int (*gputri)(Memtriparam*, Rectangle, Point);

uvlong (*gpubusy)(void);
extern int gpu2d;
extern ulong gpu2ddraws, gpu2dcalls, gpuyuvs;
uvlong (*blitbusy)(void);

enum {
	Qdir,
	Qvgactl,
	Qvgaevent,
};

static Dirtab vgadir[] = {
	".",		{ Qdir, 0, QTDIR },	0,	0550,
	"vgactl",	{ Qvgactl, 0 },		0,	0660,
	"vgaevent",	{ Qvgaevent, 0 },	0,	0440,
};

/*
 * Monitors plugged in or out. A driver that takes its chip's
 * hotplug interrupt sets vgahotplug and calls vgaevent with the
 * connectors (bit N = aux/vga's display N+1) that changed; a read
 * of vgaevent blocks until there are some, then returns them as
 * "ports 0x..." and clears them. Without vgahotplug the read fails,
 * so a watcher knows to poll instead.
 */
int vgahotplug;

static struct {
	Lock	lk;
	Rendez	r;
	ulong	ports;
} vev;

void
vgaevent(ulong ports)
{
	ilock(&vev.lk);
	vev.ports |= ports;
	iunlock(&vev.lk);
	wakeup(&vev.r);
}

static int
vgahasevent(void*)
{
	return vev.ports != 0;
}

static long
vgaeventread(void *a, long n)
{
	char buf[32];
	ulong ports;

	if(!vgahotplug)
		error("no hotplug interrupt");
	sleep(&vev.r, vgahasevent, nil);
	ilock(&vev.lk);
	ports = vev.ports;
	vev.ports = 0;
	iunlock(&vev.lk);
	snprint(buf, sizeof buf, "ports %#lux\n", ports);
	return readstr(0, a, n, buf);
}

enum {
	CMactualsize,
	CMbrightness,
	CMdrawinit,
	CMhwaccel,
	CMhwblank,
	CMhwgc,
	CMlinear,
	CMpalettedepth,
	CMsize,
	CMtextmode,
	CMtype,
	CMsoftscreen,
	CMhwdraw,
	CMpcidev,
	CMtilt,
	CMbootcons,
	CMdpi,
	CMdisplay,
	CMsamesize,
};

static Cmdtab vgactlmsg[] = {
	CMactualsize,	"actualsize",	2,
	CMbrightness,	"brightness",	2,
	CMdrawinit,	"drawinit",	1,
	CMhwaccel,	"hwaccel",	2,
	CMhwdraw,	"hwdraw",	2,
	CMhwblank,	"hwblank",	2,
	CMhwgc,		"hwgc",		2,
	CMlinear,	"linear",	0,
	CMpalettedepth,	"palettedepth",	2,
	CMsize,		"size",		3,
	CMtextmode,	"textmode",	1,
	CMtype,		"type",		2,
	CMsoftscreen,	"softscreen",	2,
	CMpcidev,	"pcidev",	2,
	CMtilt,		"tilt",		2,
	CMbootcons,	"bootcons",	2,
	CMdpi,		"dpi",		2,
	CMdisplay,	"display",	0,
	CMsamesize,	"samesize",	2,
};

/* the mouse keeps to the monitors' parts of an extended screen (devmouse.c) */
extern Rectangle mousedisp[4];
extern int nmousedisp;
extern int dispdpi[4];	/* devdraw.c */
extern int dispsubpix[4];

/* the stripes' order as the picture has it on a tilted panel; 0 if they lie across */
static int
tiltsub(int sub, int tilt)
{
	if(sub == 0 || tilt & 1)
		return 0;
	if(tilt == 2)
		return sub == Subrgb ? Subbgr : Subrgb;
	return sub;
}

static void
setmousedisp(VGAscr *scr)
{
	int i;

	nmousedisp = 0;
	for(i=0; i<scr->ndisp && i<nelem(mousedisp); i++){
		mousedisp[i] = scr->disp[i];
		dispdpi[i] = scr->dispdpi[i];
		dispsubpix[i] = tiltsub(scr->dispsub[i], scr->tilt);
	}
	drawsubpix = i > 0 ? dispsubpix[0] : 0;
	/* the whole screen on one: nothing to keep the mouse in */
	if(i == 1 && (scr->tilt != 0 || eqrect(scr->disp[0], Rect(0, 0, scr->width, scr->height))))
		i = 0;
	nmousedisp = i;
}

static void
vgareset(void)
{
	Pcidev *pci;
	VGAscr *scr;

	/* reserve the 'standard' vga registers */
	if(ioalloc(0x2b0, 0x2df-0x2b0+1, 0, "vga") < 0)
		panic("vga ports already allocated");
	if(ioalloc(0x3c0, 0x3da-0x3c0+1, 0, "vga") < 0)
		panic("vga ports already allocated");

	/* find graphics card pci device */
	scr = &vgascreen[0];
	scr->pci = pci = nil;
	while((pci = pcimatch(pci, 0, 0)) != nil){
		if(pci->ccrb == Pcibcdisp){
			scr->pci = pci;
			break;
		}
	}

	conf.monitor = 1;
}

static void
vgashutdown(void)
{
	VGAscr *scr;

	scr = &vgascreen[0];
	if(scr->cur && scr->cur->disable)
		scr->cur->disable(scr);
}

static Chan*
vgaattach(char* spec)
{
	if(*spec && strcmp(spec, "0"))
		error(Enodev);
	return devattach('v', spec);
}

Walkqid*
vgawalk(Chan* c, Chan *nc, char** name, int nname)
{
	return devwalk(c, nc, name, nname, vgadir, nelem(vgadir), devgen);
}

static int
vgastat(Chan* c, uchar* dp, int n)
{
	return devstat(c, dp, n, vgadir, nelem(vgadir), devgen);
}

static Chan*
vgaopen(Chan* c, int omode)
{
	return devopen(c, omode, vgadir, nelem(vgadir), devgen);
}

static void
vgaclose(Chan*)
{
}

static long
vgaread(Chan* c, void* a, long n, vlong off)
{
	char *p, *s, *e;
	VGAscr *scr;
	ulong offset = off;
	int i;
	char chbuf[30];

	switch((ulong)c->qid.path){

	case Qdir:
		return devdirread(c, a, n, vgadir, nelem(vgadir), devgen);

	case Qvgaevent:
		return vgaeventread(a, n);

	case Qvgactl:
		scr = &vgascreen[0];

		s = smalloc(READSTR);
		if(waserror()){
			free(s);
			nexterror();
		}
		p = s, e = s+READSTR;
		p = seprint(p, e, "type %s\n",
			scr->dev != nil ? scr->dev->name : "cga");
		if(scr->gscreen != nil) {
			Rectangle r;

			p = seprint(p, e, "size %dx%dx%d %s\n",
				scr->width, scr->height, scr->gscreen->depth,
				chantostr(chbuf, scr->gscreen->chan));
			r = actualscreensize(scr);
			if(scr->width != r.max.x || scr->height != r.max.y)
				p = seprint(p, e, "actualsize %dx%d\n", r.max.x, r.max.y);
			if(drawdpi > 0)
				p = seprint(p, e, "dpi %d\n", drawdpi);
			p = seprint(p, e, "tilt %s\n", tiltstr[scr->tilt]);
			for(i=0; i<scr->ndisp; i++){
				p = seprint(p, e, "display %d %d %d %d",
					scr->disp[i].min.x, scr->disp[i].min.y,
					scr->disp[i].max.x, scr->disp[i].max.y);
				p = seprint(p, e, " %d %s\n", scr->dispdpi[i],
					scr->dispsub[i] == Subrgb ? "rgb" :
					scr->dispsub[i] == Subbgr ? "bgr" : "-");
			}
			p = seprint(p, e, "samesize %s\n", samesize ? "on" : "off");
		}
		p = seprint(p, e, "hwgc %s\n",
			scr->cur != nil ? scr->cur->name : "off");
		p = seprint(p, e, "hwaccel %s\n", hwaccel ? "on" : "off");
		p = seprint(p, e, "hwdraw %s\n", gpu2d ? "on" : "off");
		if(gpu2dcalls != 0)
			p = seprint(p, e, "gpudraw 'd' %lud calls %lud\n",
				gpu2ddraws, gpu2dcalls);
		if(gpuyuvs != 0)
			p = seprint(p, e, "gpuyuv 'V' %lud\n", gpuyuvs);
		if(gpubusy != nil || blitbusy != nil || videodev != nil)
			p = seprint(p, e, "gpubusy render %llud blit %llud video %llud\n",
				gpubusy != nil ? gpubusy() : 0,
				blitbusy != nil ? blitbusy() : 0,
				videodev != nil ? videodev->busy : 0);
		p = seprint(p, e, "hwblank %s\n", hwblank ? "on" : "off");
		if(scr->brightness != nil)
			p = seprint(p, e, "brightness %d\n", scr->brightness(scr, 0));
		p = seprint(p, e, "addr p 0x%.8llux v %#p size %#ux\n",
			scr->paddr, scr->vaddr, scr->apsize);
		p = seprint(p, e, "softscreen %s\n", scr->softscreen ? "on" : "off");
		USED(p);
		n = readstr(offset, a, n, s);
		poperror();
		free(s);

		return n;

	default:
		error(Egreg);
		break;
	}
}

static char Ebusy[] = "vga already configured";
static char Enoscreen[] = "set the screen size first";

static int sizeset;	/* a size since the screen was last drawn anew */

static void
vgactl(VGAscr *scr, Cmdbuf *cb)
{
	int align, size, tilt, z, i, n;
	Rectangle r;
	char *chanstr, *p;
	ulong chan;
	Cmdtab *ct;
	extern VGAdev *vgadev[];
	extern VGAcur *vgacur[], vgasoftcur;

	ct = lookupcmd(cb, vgactlmsg, nelem(vgactlmsg));
	switch(ct->index){
	case CMhwgc:
		if(scr->gscreen == nil)
			error(Enoscreen);
		if(strcmp(cb->f[1], "off") == 0){
			qlock(&drawlock);
			cursoroff();
			if(scr->cur){
				if(scr->cur->disable)
					scr->cur->disable(scr);
				scr->cur = nil;
			}
			qunlock(&drawlock);
			return;
		}
		for(i = 0; vgacur[i]; i++){
			if(strcmp(cb->f[1], vgacur[i]->name))
				continue;
			qlock(&drawlock);
			cursoroff();
			if(scr->cur && scr->cur->disable)
				scr->cur->disable(scr);
			scr->cur = vgacur[i];
			if(gpucur != nil && hwaccel && scr->cur == &vgasoftcur)
				scr->cur = gpucur;	/* as vgavesa has none */
			if(scr->cur->enable)
				scr->cur->enable(scr);
			hwpointer = movepointer;
			cursoron();
			qunlock(&drawlock);
			return;
		}
		break;

	case CMpcidev:
		if(cb->nf == 2){
			Pcidev *p;

			if((p = pcimatchtbdf(strtoul(cb->f[1], 0, 16))) != nil)
				scr->pci = p;
		} else
			error(Ebadarg);
		return;

	case CMtype:
		for(i = 0; vgadev[i]; i++){
			if(strcmp(cb->f[1], vgadev[i]->name))
				continue;
			/*
			 * the type it is already: aux/vga sets it even to print
			 * (-p), and taking the card's drawing away here would
			 * leave it to memdraw until the next drawinit
			 */
			if(scr->dev == vgadev[i])
				return;
			if(scr->dev){
				qlock(&drawlock);
				scr->fill = nil;
				scr->scroll = nil;
				scr->blank = nil;
				scr->brightness = nil;
				hwblank = 0;
				hwaccel = 0;
				qunlock(&drawlock);
				if(scr->dev->disable)
					scr->dev->disable(scr);
			}
			scr->dev = vgadev[i];
			if(scr->dev->enable)
				scr->dev->enable(scr);
			return;
		}
		break;

	case CMtextmode:
		screeninit();
		bootscreenconf(nil);
		return;

	case CMsize:
		r.min = ZP;
		r.max.x = strtoul(cb->f[1], &p, 0);
		if(*p)
			p++;
		r.max.y = strtoul(p, &p, 0);
		if(*p)
			p++;
		z = strtoul(p, &p, 0);
		if(badrect(r))
			error(Ebadarg);
		chanstr = cb->f[2];
		if((chan = strtochan(chanstr)) == 0)
			error("bad channel");
		if(chantodepth(chan) != z)
			error("depth, channel do not match");
		qlock(&drawlock);
		deletescreenimage();
		setscreensize(scr, r.max.x, r.max.y, z, chan, scr->tilt);
		scr->ndisp = 0;
		setmousedisp(scr);
		sizeset = 1;	/* drawinit draws the screen anew */
		qunlock(&drawlock);
		return;

	case CMdisplay:
		/*
		 * the monitors' rectangles in an extended screen, four
		 * numbers each (minx miny maxx maxy), or five with each
		 * one's dpi (0: not known), or six with the order of its
		 * stripes too, rgb, bgr or - (not known), which no other
		 * count has sixth; none: one monitor
		 */
		n = 4;
		if(cb->nf > 6 && subpixorder(cb->f[6]) >= 0)
			n = 6;
		else if(cb->nf > 1 && (cb->nf-1) % 5 == 0)	/* never a count of fours for up to 4 */
			n = 5;
		if((cb->nf-1) % n != 0 || (cb->nf-1)/n > nelem(scr->disp))
			error(Ebadarg);
		if(scr->gscreen == nil)
			error(Enoscreen);
		for(i=0; i<(cb->nf-1)/n; i++){
			r.min.x = strtol(cb->f[1+n*i], nil, 0);
			r.min.y = strtol(cb->f[2+n*i], nil, 0);
			r.max.x = strtol(cb->f[3+n*i], nil, 0);
			r.max.y = strtol(cb->f[4+n*i], nil, 0);
			if(badrect(r) || r.min.x < 0 || r.min.y < 0
			|| r.max.x > scr->width || r.max.y > scr->height)
				error(Ebadarg);
			if(n >= 5 && ((z = strtol(cb->f[5+n*i], nil, 0)) < 0 || z > 2000))
				error(Ebadarg);
			if(n == 6 && subpixorder(cb->f[6+n*i]) < 0)
				error(Ebadarg);
		}
		/* only what programs draw for changed: they are told, by a resize */
		z = scr->ndisp == (cb->nf-1)/n;
		for(i=0; i<(cb->nf-1)/n; i++){
			r = scr->disp[i];
			scr->disp[i].min.x = strtol(cb->f[1+n*i], nil, 0);
			scr->disp[i].min.y = strtol(cb->f[2+n*i], nil, 0);
			scr->disp[i].max.x = strtol(cb->f[3+n*i], nil, 0);
			scr->disp[i].max.y = strtol(cb->f[4+n*i], nil, 0);
			scr->dispdpi[i] = n >= 5 ? strtol(cb->f[5+n*i], nil, 0) : 0;
			scr->dispsub[i] = n == 6 ? subpixorder(cb->f[6+n*i]) : 0;
			if(!eqrect(r, scr->disp[i]))
				z = 0;
		}
		scr->ndisp = (cb->nf-1)/n;
		setmousedisp(scr);
		qlock(&drawlock);
		vgabootdpi(scr);	/* the boot screen's logo on each */
		z = z && drawscreenused();
		qunlock(&drawlock);
		if(z)
			mouseresize();
		return;

	case CMactualsize:
		if(scr->gscreen == nil)
			error(Enoscreen);
		r.min = ZP;
		r.max.x = strtoul(cb->f[1], &p, 0);
		if(*p)
			p++;
		r.max.y = strtoul(p, nil, 0);
		if(badrect(r))
			error(Ebadarg);
		if(r.max.x > scr->width || r.max.y > scr->height)
			error("physical screen bigger than virtual");
		qlock(&drawlock);
		deletescreenimage();
		setactualsize(scr, r);
		goto Resized;
	
	case CMpalettedepth:
		z = strtoul(cb->f[1], &p, 0);
		if(z != 8 && z != 6)
			error(Ebadarg);
		scr->palettedepth = z;
		return;

	case CMsoftscreen:
		if(strcmp(cb->f[1], "on") == 0)
			scr->softscreen = 1;
		else if(strcmp(cb->f[1], "off") == 0)
			scr->softscreen = 0;
		else
			break;
		if(0){
	case CMtilt:
			for(tilt = 0; tilt < nelem(tiltstr); tilt++)
				if(strcmp(cb->f[1], tiltstr[tilt]) == 0)
					break;
		} else {
			tilt = scr->tilt;
		}
		if(scr->gscreen == nil)
			return;
		qlock(&drawlock);
		r = actualscreensize(scr);
		chan = scr->gscreen->chan;
		z = scr->gscreen->depth;
		deletescreenimage();
		setscreensize(scr, scr->width, scr->height, z, chan, tilt);
		setmousedisp(scr);
		setactualsize(scr, r);
		/* no break */
	Init:
		if(scr->gscreen == nil){
			qunlock(&drawlock);
			error(Enoscreen);
		}
		if(scr->dev && scr->dev->drawinit)
			scr->dev->drawinit(scr);
		hwblank = scr->blank != nil;
		/* on if the card fills or scrolls, or a GPU draws 'T' (gputri) */
		hwaccel = scr->fill != nil || scr->scroll != nil || gputri != nil;
		if(ct->index == CMdrawinit && !sizeset){
			/*
			 * the screen is as it was: only the card's drawing
			 * is set up again, and what the window system drew
			 * is left
			 */
			qunlock(&drawlock);
			return;
		}
	Resized:
		sizeset = 0;
		vgascreenwin(scr);
		resetscreenimage();
		qunlock(&drawlock);
		return;

	case CMdrawinit:
		qlock(&drawlock);
		goto Init;

	case CMlinear:
		if(cb->nf!=2 && cb->nf!=3)
			error(Ebadarg);
		size = strtoul(cb->f[1], 0, 0);
		if(cb->nf == 2)
			align = 0;
		else
			align = strtoul(cb->f[2], 0, 0);
		if(screenaperture(scr, size, align) < 0)
			error("not enough free address space");
		return;

	case CMbootcons:
		qlock(&drawlock);
		if(waserror()){
			qunlock(&drawlock);
			nexterror();
		}
		vgabootcons(scr, cb->f[1]);
		poperror();
		qunlock(&drawlock);
		return;

	case CMdpi:
		z = strtoul(cb->f[1], &p, 0);
		if(*p || z < 0 || z > 2000)
			error(Ebadarg);
		qlock(&drawlock);
		drawdpi = z;	/* programs see it at their next getwindow */
		vgabootdpi(scr);
		qunlock(&drawlock);
		return;

	case CMsamesize:
		if(strcmp(cb->f[1], "on") == 0)
			z = 1;
		else if(strcmp(cb->f[1], "off") == 0)
			z = 0;
		else
			break;
		if(samesize != z){
			samesize = z;
			qlock(&drawlock);
			vgabootdpi(scr);
			qunlock(&drawlock);
			mouseresize();	/* the window system lays out again */
		}
		return;

	case CMhwaccel:
		if(strcmp(cb->f[1], "on") == 0)
			hwaccel = 1;
		else if(strcmp(cb->f[1], "off") == 0)
			hwaccel = 0;
		else
			break;
		return;
	
	case CMhwdraw:
		if(strcmp(cb->f[1], "on") == 0)
			gpu2d = 1;
		else if(strcmp(cb->f[1], "off") == 0)
			gpu2d = 0;
		else
			break;
		return;

	case CMbrightness:
		if(scr->brightness == nil)
			error("no brightness control");
		z = strtoul(cb->f[1], &p, 0);
		if(*p || z < 1 || z > 100)
			error(Ebadarg);
		scr->brightness(scr, z);
		return;

	case CMhwblank:
		if(strcmp(cb->f[1], "on") == 0)
			hwblank = 1;
		else if(strcmp(cb->f[1], "off") == 0)
			hwblank = 0;
		else
			break;
		return;
	}

	cmderror(cb, "bad VGA control message");
}

static long
vgawrite(Chan* c, void* a, long n, vlong off)
{
	ulong offset = off;
	Cmdbuf *cb;

	switch((ulong)c->qid.path){

	case Qdir:
		error(Eperm);

	case Qvgactl:
		if(offset || n >= READSTR)
			error(Ebadarg);
		cb = parsecmd(a, n);
		if(waserror()){
			free(cb);
			nexterror();
		}
		vgactl(&vgascreen[0], cb);
		poperror();
		free(cb);
		return n;

	default:
		error(Egreg);
		break;
	}
}

Dev vgadevtab = {
	'v',
	"vga",

	vgareset,
	devinit,
	vgashutdown,
	vgaattach,
	vgawalk,
	vgastat,
	vgaopen,
	devcreate,
	vgaclose,
	vgaread,
	devbread,
	vgawrite,
	devbwrite,
	devremove,
	devwstat,
};
