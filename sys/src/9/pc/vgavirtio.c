/*
 * virtio-gpu (virtio 1.0) as a VGA device.
 * The screen is guest memory backing a 2D resource;
 * flush transfers the rectangle to the host and shows it.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"
#include "../port/error.h"
#include "../port/virtio10.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"
#include "virtiogpu.h"
#include "virgl.h"

enum {
	/* descriptor flags */
	Dnext = 1,
	Dwrite = 2,

	/* device config */
	Gevread = 0,
	Gevclear = 4,
	Gnscanout = 8,
	Gncapset = 12,
	Gconfsz = 16,

	Fvirgl = 1<<0,
	Fedid = 1<<1,

	Res2d = 1,		/* the screen's resource id */
};

typedef struct Vq Vq;
typedef struct Vgpu Vgpu;

struct Vq
{
	int	size;
	Vdesc	*desc;
	Vring	*avail;
	u16int	*availent;
	Vring	*used;
	Vused	*usedent;
	u16int	lastused;
	Vio	notify;
	int	idx;
};

struct Vgpu
{
	Lock;
	Pcidev	*pci;
	Vio	cfg;
	Vio	isr;
	Vio	dev;
	Vio	notify;
	u32int	notifymult;
	ulong	feat[2];
	Vq	ctl;
	int	ok;
	int	busy;		/* a command is on the queue */
	int	ncapset;

	uchar	*fb;		/* screen memory, backing of Res2d */
	ulong	fbsize;
	int	res;		/* Res2d attached to the scanout */
	int	w, h;
	ulong	fmt;
	int	gen;		/* counts the screen's resources */
	int	attached;	/* to the 3D context */
};

static Vgpu gpu;

static int
mkvq(Vq *q, int size)
{
	uchar *p;
	ulong sz;

	sz = PGROUND(sizeof(Vdesc)*size + sizeof(Vring) + sizeof(u16int)*size + sizeof(u16int))
		+ PGROUND(sizeof(Vring) + sizeof(Vused)*size + sizeof(u16int));
	p = mallocalign(sz, BY2PG, 0, 0);
	if(p == nil)
		return -1;
	memset(p, 0, sz);
	q->size = size;
	q->desc = (Vdesc*)p;
	p += sizeof(Vdesc)*size;
	q->avail = (Vring*)p;
	p += sizeof(Vring);
	q->availent = (u16int*)p;
	p = (uchar*)PGROUND((uintptr)p + sizeof(u16int)*size + sizeof(u16int));
	q->used = (Vring*)p;
	p += sizeof(Vring);
	q->usedent = (Vused*)p;
	q->lastused = 0;
	q->avail->flags = 1;	/* no interrupts: we poll, nobody takes them */
	return 0;
}

static int
matchcap(Pcidev *p, int cap, int off, int typ)
{
	int bar;

	if(cap != 9 || pcicfgr8(p, off+3) != typ)
		return 1;
	bar = pcicfgr8(p, off+4);
	if(bar < 0 || bar >= nelem(p->mem) || p->mem[bar].size == 0)
		return 1;
	return 0;
}

static int
vcap(Pcidev *p, int typ)
{
	return pcienumcaps(p, matchcap, typ);
}

static Pcidev*
findgpu(VGAscr *scr)
{
	Pcidev *p;

	p = scr->pci;
	if(p != nil && p->vid == 0x1AF4 && p->did == 0x1050)
		return p;
	return pcimatch(nil, 0x1AF4, 0x1050);
}

/*
 * Reset the device and set up its control queue.
 */
static int
gpuinit(Vgpu *g, Pcidev *p)
{
	int cap, n;

	if(virtiomapregs(p, vcap(p, 1), Vconf_sz, &g->cfg) == nil)
		return -1;
	if(virtiomapregs(p, vcap(p, 3), 0, &g->isr) == nil)
		return -1;
	cap = vcap(p, 2);
	if(virtiomapregs(p, cap, 0, &g->notify) == nil)
		return -1;
	g->notifymult = pcicfgr32(p, cap+16);
	if(virtiomapregs(p, vcap(p, 4), Gconfsz, &g->dev) == nil)
		return -1;
	g->pci = p;
	pcienable(p);
	pcisetbme(p);

	vout8(&g->cfg, Vconf_status, 0);
	while(vin8(&g->cfg, Vconf_status) != 0)
		delay(1);
	vout8(&g->cfg, Vconf_status, Sacknowledge|Sdriver);

	vout32(&g->cfg, Vconf_devfeatsel, 1);
	g->feat[1] = vin32(&g->cfg, Vconf_devfeat) & Fversion1;
	vout32(&g->cfg, Vconf_devfeatsel, 0);
	g->feat[0] = vin32(&g->cfg, Vconf_devfeat) & Fvirgl;
	vout32(&g->cfg, Vconf_drvfeatsel, 1);
	vout32(&g->cfg, Vconf_drvfeat, g->feat[1]);
	vout32(&g->cfg, Vconf_drvfeatsel, 0);
	vout32(&g->cfg, Vconf_drvfeat, g->feat[0]);
	vout8(&g->cfg, Vconf_status, vin8(&g->cfg, Vconf_status)|Sfeaturesok);
	if((vin8(&g->cfg, Vconf_status) & Sfeaturesok) == 0){
		print("virtiogpu: features refused\n");
		return -1;
	}

	vout16(&g->cfg, Vconf_queuesel, 0);
	n = vin16(&g->cfg, Vconf_queuesize);
	if(n == 0 || (n & (n-1)) != 0)
		return -1;
	if(n > 64)
		n = 64;
	vout16(&g->cfg, Vconf_queuesize, n);
	if(mkvq(&g->ctl, n) < 0)
		return -1;
	g->ctl.idx = 0;
	g->ctl.notify = g->notify;
	if(g->notify.type == Vio_port)
		g->ctl.notify.port += g->notifymult * vin16(&g->cfg, Vconf_queuenotifyoff);
	else
		g->ctl.notify.mem += g->notifymult * vin16(&g->cfg, Vconf_queuenotifyoff);
	vout16(&g->cfg, Vconf_queuemsixvect, 0xFFFF);
	vout64(&g->cfg, Vconf_queuedesc, PADDR(g->ctl.desc));
	vout64(&g->cfg, Vconf_queueavail, PADDR(g->ctl.avail));
	vout64(&g->cfg, Vconf_queueused, PADDR(g->ctl.used));
	vout16(&g->cfg, Vconf_queueenable, 1);
	vout8(&g->cfg, Vconf_status, vin8(&g->cfg, Vconf_status)|Sdriverok);

	g->ncapset = vin32(&g->dev, Gncapset);
	g->ok = 1;
	print("virtiogpu: %d scanouts, virgl %s, %d capsets\n",
		vin32(&g->dev, Gnscanout), (g->feat[0] & Fvirgl) ? "yes" : "no", g->ncapset);
	return 0;
}

/*
 * Send one command and wait for its response, one command
 * at a time. A process waits yielding the processor (a 3D
 * command can take long); flush, which can come from print
 * with interrupts off, spins, and gives up after a while.
 * req and resp must be in kernel memory (PADDR).
 */
int
virtiogpucmd(void *req, int nreq, void *resp, int nresp)
{
	Vgpu *g;
	Vq *q;
	int i, canwait;
	ulong t;

	g = &gpu;
	q = &g->ctl;
	canwait = up != nil && islo() && up->nlocks == 0;
	t = MACHP(0)->ticks;
	for(i = 0;; i++){
		if(!g->ok)
			return -1;
		ilock(g);
		if(!g->busy)
			break;
		iunlock(g);
		if(canwait){
			if(TK2MS(MACHP(0)->ticks - t) > 10000)
				return -1;
			sched();
		}else{
			if(i > 1000000)
				return -1;	/* no print: we may be in screenputs */
			microdelay(1);
		}
	}
	g->busy = 1;
	q->desc[0].addr = PADDR(req);
	q->desc[0].len = nreq;
	q->desc[0].flags = Dnext;
	q->desc[0].next = 1;
	q->desc[1].addr = PADDR(resp);
	q->desc[1].len = nresp;
	q->desc[1].flags = Dwrite;
	q->desc[1].next = 0;
	q->availent[q->avail->idx & (q->size-1)] = 0;
	coherence();
	q->avail->idx++;
	coherence();
	vout16(&q->notify, 0, q->idx);
	iunlock(g);
	t = MACHP(0)->ticks;
	for(i = 0; q->used->idx == q->lastused; i++){
		if(canwait ? TK2MS(MACHP(0)->ticks - t) > 10000 : i > 5000000){
			g->ok = 0;	/* the device is gone */
			return -1;
		}
		if(canwait)
			sched();
		else
			microdelay(1);
	}
	q->lastused++;
	coherence();
	ilock(g);
	g->busy = 0;
	iunlock(g);
	return ((u32int*)resp)[0];
}

static void
hdr(u32int *c, u32int type)
{
	memset(c, 0, Ghdr);
	c[0] = type;
}

static int
simple(u32int *c, int n)
{
	u32int r[Ghdr/4];

	if(virtiogpucmd(c, n, r, sizeof r) != Rnodata)
		return -1;
	return 0;
}

static void
rect(u32int *c, Rectangle r)
{
	c[0] = r.min.x;
	c[1] = r.min.y;
	c[2] = Dx(r);
	c[3] = Dy(r);
}

/*
 * Attach memory as a resource's backing, a page at a time,
 * merging pages that are contiguous.
 */
int
virtiogpubacking(int res, void *va, ulong len)
{
	u32int *c;
	uintptr pa, a, e;
	int n, nmax, r;
	ulong l;

	nmax = (len+BY2PG-1)/BY2PG + 1;
	c = malloc(Ghdr+8 + nmax*16);
	if(c == nil)
		return -1;
	hdr(c, Cattachbacking);
	c[Ghdr/4] = res;
	n = 0;
	a = (uintptr)va;
	e = a + len;
	while(a < e){
		l = BY2PG - (a & (BY2PG-1));
		if(l > e-a)
			l = e-a;
		pa = PADDR(a);
		if(n > 0 && *(u64int*)&c[Ghdr/4+2+(n-1)*4] + c[Ghdr/4+2+(n-1)*4+2] == pa)
			c[Ghdr/4+2+(n-1)*4+2] += l;
		else{
			*(u64int*)&c[Ghdr/4+2+n*4] = pa;
			c[Ghdr/4+2+n*4+2] = l;
			c[Ghdr/4+2+n*4+3] = 0;
			n++;
		}
		a += l;
	}
	c[Ghdr/4+1] = n;
	r = simple(c, Ghdr+8 + n*16);
	free(c);
	return r;
}

static int
setscanout(int res, Rectangle r)
{
	u32int c[Ghdr/4+6];

	hdr(c, Csetscanout);
	rect(c+Ghdr/4, r);
	c[Ghdr/4+4] = 0;
	c[Ghdr/4+5] = res;
	return simple(c, sizeof c);
}

static int
unref(int res)
{
	u32int c[Ghdr/4+2];

	hdr(c, Cresunref);
	c[Ghdr/4] = res;
	c[Ghdr/4+1] = 0;
	return simple(c, sizeof c);
}

static ulong
chan2fmt(ulong chan)
{
	switch(chan){
	case XRGB32:	return Fb8g8r8x8;
	case ARGB32:	return Fb8g8r8a8;
	case XBGR32:	return Fr8g8b8x8;
	case ABGR32:	return Fr8g8b8a8;
	}
	return 0;
}

static void
virtioenable(VGAscr *scr)
{
	Pcidev *p;

	scr->paddr = 0;	/* so aux/vga sends linear again */
	if(gpu.ok)
		return;
	p = findgpu(scr);
	if(p == nil)
		error("no virtio-gpu");
	scr->pci = p;
	if(gpuinit(&gpu, p) < 0)
		error("virtio-gpu init failed");
}

/*
 * The screen's memory: guest pages, kept for the life
 * of the system and grown if a bigger screen needs it.
 */
static void
virtiolinear(VGAscr *scr, int size, int)
{
	uchar *fb;

	size = PGROUND(size);
	if(gpu.fb == nil || gpu.fbsize < size){
		fb = mallocalign(size, BY2PG, 0, 0);
		if(fb == nil)
			error("virtio-gpu: no memory for the screen");
		gpu.fb = fb;
		gpu.fbsize = size;
	}
	scr->paddr = PADDR(gpu.fb);
	scr->vaddr = gpu.fb;
	scr->apsize = gpu.fbsize;
}

/*
 * After size: make the screen's resource and show it.
 */
static void
virtiodrawinit(VGAscr *scr)
{
	u32int c[Ghdr/4+4];
	ulong fmt;
	int w, h;

	if(!gpu.ok)
		error("virtio-gpu not ready");
	w = scr->width;
	h = scr->height;
	fmt = chan2fmt(scr->gscreen->chan);
	if(fmt == 0)
		error("virtio-gpu: screen must be 32 bits");
	if(gpu.fb == nil || (ulong)w*h*4 > gpu.fbsize)
		error("virtio-gpu: no screen memory");
	if(gpu.res && w == gpu.w && h == gpu.h && fmt == gpu.fmt)
		return;
	if(gpu.res){
		setscanout(0, ZR);
		unref(Res2d);
		gpu.res = 0;
	}
	hdr(c, Cres2d);
	c[Ghdr/4] = Res2d;
	c[Ghdr/4+1] = fmt;
	c[Ghdr/4+2] = w;
	c[Ghdr/4+3] = h;
	if(simple(c, sizeof c) < 0)
		error("virtio-gpu: resource_create_2d failed");
	if(virtiogpubacking(Res2d, gpu.fb, (ulong)w*h*4) < 0
	|| setscanout(Res2d, Rect(0, 0, w, h)) < 0){
		unref(Res2d);
		error("virtio-gpu: cannot show the screen");
	}
	gpu.res = Res2d;
	gpu.w = w;
	gpu.h = h;
	gpu.fmt = fmt;
	gpu.gen++;
	gpu.attached = 0;
}

static void
virtioflush(VGAscr *scr, Rectangle r)
{
	u32int c[Ghdr/4+8];
	uchar *s, *d;
	int y, n, off;

	if(!gpu.ok || gpu.res == 0)
		return;
	if(rectclip(&r, Rect(0, 0, gpu.w, gpu.h)) == 0)
		return;
	off = r.min.y*gpu.w*4 + r.min.x*4;
	if(vgflushhook != nil && gpu.attached && vgflushhook(r))
		goto show;
	if(scr->gscreendata->bdata+scr->gscreen->zero != gpu.fb){
		/* softscreen: copy to the resource's memory */
		s = scr->gscreendata->bdata + scr->gscreen->zero + off;
		d = gpu.fb + off;
		n = Dx(r)*4;
		for(y = r.min.y; y < r.max.y; y++){
			memmove(d, s, n);
			s += scr->gscreen->width*sizeof(ulong);
			d += gpu.w*4;
		}
	}
	hdr(c, Ctransfer2d);
	rect(c+Ghdr/4, r);
	c[Ghdr/4+4] = off;
	c[Ghdr/4+5] = 0;
	c[Ghdr/4+6] = Res2d;
	c[Ghdr/4+7] = 0;
	simple(c, sizeof c);
show:
	/*
	 * With virgl the scanout's resource keeps row 0 at the top, and
	 * QEMU's GL display (egl-headless, seen on 10.2) updates the rows
	 * mirrored: flush both.
	 */
	if(gpu.feat[0] & Fvirgl)
		combinerect(&r, Rect(r.min.x, gpu.h-r.max.y, r.max.x, gpu.h-r.min.y));
	hdr(c, Cresflush);
	rect(c+Ghdr/4, r);
	c[Ghdr/4+4] = Res2d;
	c[Ghdr/4+5] = 0;
	simple(c, Ghdr+24);
}

VGAdev vgavirtiodev = {
	"virtio",

	virtioenable,
	nil,
	nil,
	virtiolinear,
	virtiodrawinit,
	nil,
	nil,
	nil,
	virtioflush,
};

/*
 * virgl's transport (virgl.h) for virgltri.c: one 3D context,
 * resources backed by kernel memory with stride w*bpp.
 */
enum {
	Ctx = 1,
	Res3d = 2,	/* the first 3D resource */
	Nres = 256,
};

typedef struct Vres Vres;
struct Vres
{
	uchar	*mem;
	int	w, h, bpp;	/* w 0: free */
};

static Vres vres[Nres];	/* vres[Res2d] is the screen's */

int	(*vgflushhook)(Rectangle);
static int vctx;	/* 1 made, -1 failed */

static void
hdrctx(u32int *c, u32int type)
{
	hdr(c, type);
	c[4] = Ctx;
}

static int
mkctx(void)
{
	u32int c[Ghdr/4+18];
	static char name[] = "draw3d";

	if(vctx == 0){
		vctx = -1;
		if(gpu.ok && (gpu.feat[0] & Fvirgl) != 0){
			hdrctx(c, Cctxcreate);
			memset(c+Ghdr/4, 0, 18*4);
			c[Ghdr/4] = sizeof name - 1;
			memmove(c+Ghdr/4+2, name, sizeof name - 1);
			if(simple(c, sizeof c) == 0)
				vctx = 1;
		}
	}
	return vctx;
}

int
vgnewres(int target, int fmt, int bind, int w, int h, int bpp, int levels)
{
	u32int c[Ghdr/4+12];
	Vres *r;
	ulong n;
	int i;

	if(mkctx() < 0)
		return -1;
	for(i = Res3d; i < Nres; i++)
		if(vres[i].w == 0)
			break;
	if(i == Nres)
		return -1;
	r = &vres[i];
	n = (ulong)w*h*bpp;
	if(levels == 0){
		r->mem = mallocalign(PGROUND(n), BY2PG, 0, 0);
		if(r->mem == nil)
			return -1;
		memset(r->mem, 0, n);
	}
	r->w = w;
	r->h = h;
	r->bpp = bpp;
	hdrctx(c, Cres3d);
	c[Ghdr/4] = i;
	c[Ghdr/4+1] = target;
	c[Ghdr/4+2] = fmt;
	c[Ghdr/4+3] = bind;
	c[Ghdr/4+4] = w;
	c[Ghdr/4+5] = h;
	c[Ghdr/4+6] = 1;	/* depth */
	c[Ghdr/4+7] = 1;	/* array size */
	c[Ghdr/4+8] = levels;	/* the last */
	c[Ghdr/4+9] = 0;	/* samples */
	c[Ghdr/4+10] = 0;
	c[Ghdr/4+11] = 0;
	if(simple(c, sizeof c) < 0){
		free(r->mem);
		memset(r, 0, sizeof *r);
		return -1;
	}
	if(r->mem != nil && virtiogpubacking(i, r->mem, n) < 0){
		vgfreeres(i);
		return -1;
	}
	hdrctx(c, Cctxattach);
	c[Ghdr/4] = i;
	c[Ghdr/4+1] = 0;
	if(simple(c, Ghdr+8) < 0){
		vgfreeres(i);
		return -1;
	}
	return i;
}

void
vgfreeres(int i)
{
	if(i < Res3d || i >= Nres || vres[i].w == 0)
		return;
	unref(i);
	free(vres[i].mem);
	memset(&vres[i], 0, sizeof vres[i]);
}

/* 3D's view of the screen's resource, attached to the context */
int
vgscreen(uchar *bdata, int *gen)
{
	u32int c[Ghdr/4+2];

	if(gpu.res == 0 || bdata != gpu.fb || mkctx() < 0)
		return 0;
	if(!gpu.attached){
		hdrctx(c, Cctxattach);
		c[Ghdr/4] = Res2d;
		c[Ghdr/4+1] = 0;
		if(simple(c, Ghdr+8) < 0)
			return 0;
		vres[Res2d].mem = gpu.fb;
		vres[Res2d].w = gpu.w;
		vres[Res2d].h = gpu.h;
		vres[Res2d].bpp = 4;
		gpu.attached = 1;
	}
	*gen = gpu.gen;
	return Res2d;
}

uchar*
vgmem(int i)
{
	return vres[i].mem;
}

static int
transfer(int type, int i, int x, int y, int w, int h)
{
	u32int c[Ghdr/4+12];
	Vres *r;
	uvlong off;

	if(w <= 0 || h <= 0)
		return 0;
	r = &vres[i];
	off = ((uvlong)y*r->w + x)*r->bpp;
	hdrctx(c, type);
	c[Ghdr/4] = x;
	c[Ghdr/4+1] = y;
	c[Ghdr/4+2] = 0;
	c[Ghdr/4+3] = w;
	c[Ghdr/4+4] = h;
	c[Ghdr/4+5] = 1;
	c[Ghdr/4+6] = off;
	c[Ghdr/4+7] = off>>32;
	c[Ghdr/4+8] = i;
	c[Ghdr/4+9] = 0;	/* level */
	c[Ghdr/4+10] = r->w*r->bpp;	/* stride */
	c[Ghdr/4+11] = 0;
	return simple(c, sizeof c);
}

int
vgput(int i, int x, int y, int w, int h)
{
	return transfer(Ctransferto3d, i, x, y, w, h);
}

/* the device answers after the GPU's work and the copy are done */
int
vgget(int i, int x, int y, int w, int h)
{
	return transfer(Ctransferfrom3d, i, x, y, w, h);
}

/* wait until the host has done every command sent so far */
int
vgfence(void)
{
	static uvlong id;
	u32int c[Ghdr/4+2];

	if(mkctx() < 0)
		return -1;
	hdrctx(c, Csubmit3d);
	c[1] = 1;	/* VIRTIO_GPU_FLAG_FENCE: answered when the host is done */
	id++;
	c[2] = id;
	c[3] = id>>32;
	c[Ghdr/4] = 0;
	c[Ghdr/4+1] = 0;
	return simple(c, sizeof c);
}

int
vgsubmit(u32int *cmd, int n)
{
	u32int *c;
	int r;

	if(mkctx() < 0)
		return -1;
	c = malloc(Ghdr+8 + n*4);
	if(c == nil)
		return -1;
	hdrctx(c, Csubmit3d);
	c[Ghdr/4] = n*4;
	c[Ghdr/4+1] = 0;
	memmove(c+Ghdr/4+2, cmd, n*4);
	r = simple(c, Ghdr+8 + n*4);
	free(c);
	return r;
}
