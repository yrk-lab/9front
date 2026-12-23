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

/*
 * The cursor image's pages. A page in the first megabyte is no good:
 * Sandy Bridge's display was seen to scan the video BIOS there, not
 * the page, so keep allocating until one lies above it.
 */
static void*
curbuf(void)
{
	void *buf, *low[8];
	int i, n;

	for(n=0; n<nelem(low); n++){
		buf = mallocalign(64*64*4, BY2PG, 0, 0);
		if(buf == nil || PADDR(buf) >= MB)
			break;
		low[n] = buf;
	}
	for(i=0; i<n; i++)
		free(low[i]);
	if(buf != nil && PADDR(buf) < MB){
		free(buf);
		buf = nil;
	}
	return buf;
}

static uintptr
igfxcuralloc(Pcidev *pci, void *mmio, int apsize)
{
	int i, n;
	u32int pa, *buf, *gtt, *p, *e;

	n = (apsize > 128*MB ? 128*1024 : apsize/1024) / 4 - 4;
	gtt = (u32int*)((uchar*)mmio + pci->mem[0].size/2);
	p = gtt + n;

	/*
	 * the firmware maps stolen memory linearly into the aperture:
	 * if that reaches its last 16K, the image can stay there.
	 */
	for(i=0; i<4; i++)
		if((p[i] & 1) == 0 || (p[i] & ~0xFFF) != (gtt[0] & ~0xFFF) + ((n+i)<<12))
			break;
	if(i == 4)
		return (uintptr)n << 12;

	buf = curbuf();
	if(buf == nil){
		print("igfx: no memory for cursor image\n");
		return 0;
	}
	*(u32int*)((uchar*)mmio + 0x2170) = 0;	/* flush write buffers */
	for(e=p+4, pa=PADDR(buf); p<e; p++, pa+=1<<12)
		*p = pa | 1;
	*(u32int*)((uchar*)mmio + 0x2170) = 0;	/* flush write buffers */
	return (uintptr)n << 12;
}

/*
 * Monitors plugged in or out, on Sandy and Ivy Bridge's PCH
 * (Cougar/Panther Point): its hotplug detect raises the display
 * engine's PCH event, which reaches us as the device's interrupt.
 * Only that is unmasked; vgaevent tells #v/vgaevent's reader which
 * connectors changed, numbered as aux/vga's displays.
 */
enum {
	Deimr	= 0x44004/4,
	Deiir	= 0x44008/4,
	Deier	= 0x4400C/4,
	Gtiir	= 0x44018/4,
	Gtier	= 0x4401C/4,
	Pmiir	= 0x44028/4,
	Pmier	= 0x4402C/4,
	Sdeimr	= 0xC4004/4,
	Sdeiir	= 0xC4008/4,
	Sdeier	= 0xC400C/4,
	Pchhp	= 0xC4030/4,	/* PCH_PORT_HOTPLUG: enables, status (write 1 to clear) */
	Adpa	= 0xE1100/4,	/* PCH DAC: CRT hotplug detection lives here */

	Master	= 1<<31,
	Hpden	= 1<<4 | 1<<12 | 1<<20,	/* ports B, C, D detect enable */
	/* CRT detect on, as Linux sets it: period 128, warm-up 10 ms, sample 4 s, voltage 50 */
	Crthp	= 1<<23 | 1<<22 | 1<<21 | 1<<20 | 1<<18,
	Crthpmask	= 0x7F<<17,
};

/* SDE bit (CPT), aux/vga display number - 1 */
static struct {
	u32int	bit;
	int	port;
} hpdbits[] = {
	1<<19,	0,	/* crt (vga) */
	1<<21,	3,	/* port b */
	1<<22,	4,	/* port c */
	1<<23,	5,	/* port d */
};

static u32int hpdpch;	/* DE's PCH event bit */

static void
igfxintr(Ureg*, void *a)
{
	VGAscr *scr;
	u32int *r, de, iir, sde;
	ulong ports;
	int i;

	scr = a;
	r = (u32int*)scr->mmio;
	de = r[Deier];
	r[Deier] = de & ~Master;
	iir = r[Deiir];
	ports = 0;
	if(iir & hpdpch){
		sde = r[Sdeiir];
		r[Pchhp] = r[Pchhp];
		r[Sdeiir] = sde;
		for(i=0; i<nelem(hpdbits); i++)
			if(sde & hpdbits[i].bit)
				ports |= 1<<hpdbits[i].port;
	}
	r[Gtiir] = r[Gtiir];
	r[Pmiir] = r[Pmiir];
	r[Deiir] = iir;
	r[Deier] = de;
	if(ports != 0)
		vgaevent(ports);
}

static void
igfxhotplug(VGAscr *scr)
{
	Pcidev *p;
	u32int *r, sde;
	int i;

	p = scr->pci;
	switch(p->did & 0xFFF0){
	case 0x0100:	/* Sandy Bridge */
	case 0x0110:
	case 0x0120:
		hpdpch = 1<<21;
		break;
	case 0x0150:	/* Ivy Bridge */
	case 0x0160:
		hpdpch = 1<<28;
		break;
	default:
		return;
	}
	if(p->intl == 0 || p->intl == 0xFF)
		return;
	r = (u32int*)scr->mmio;
	sde = 0;
	for(i=0; i<nelem(hpdbits); i++)
		sde |= hpdbits[i].bit;

	/* everything masked but the PCH's hotplug */
	r[Deier] = 0;
	r[Gtier] = 0;
	r[Pmier] = 0;
	r[Pchhp] |= Hpden;
	r[Adpa] = (r[Adpa] & ~Crthpmask) | Crthp;
	r[Sdeimr] = ~sde;
	r[Sdeier] = sde;
	r[Sdeiir] = ~0;
	r[Gtiir] = ~0;
	r[Pmiir] = ~0;
	r[Deiir] = ~0;
	r[Deimr] = ~hpdpch;
	intrenable(p->intl, igfxintr, scr, p->tbdf, "igfx");
	vgahotplug = 1;
	r[Deier] = Master | hpdpch;
}

static void
igfxenable(VGAscr* scr)
{
	Pcidev *p;
	
	if(scr->mmio != nil)
		return;
	p = scr->pci;
	if(p == nil)
		return;
	if(p->mem[0].bar & 1)
		return;
	scr->mmio = vmap(p->mem[0].bar&~0x0F, p->mem[0].size);
	if(scr->mmio == nil)
		return;
	addvgaseg("igfxmmio", p->mem[0].bar&~0x0F, p->mem[0].size);
	if(scr->paddr == 0)
		vgalinearpci(scr);
	if(scr->apsize){
		addvgaseg("igfxscreen", scr->paddr, scr->apsize);
		scr->storage = igfxcuralloc(p, scr->mmio, scr->apsize);
	}
	igfxhotplug(scr);
	scr->softscreen = 1;
}

static void
igfxblank(VGAscr *scr, int blank)
{
	u32int off;

	switch(scr->pci->did){
	default:
		return;

	case 0x2a02:	/* GM965 */
	case 0x27a2:	/* GM45 */
	case 0x2a42:	/* GM45 */
	case 0x2592:	/* GM915 */
		off = 0x61204;
		break;

	case 0x0102:	/* ILK */
	case 0x0046:	/* ILK/ARD */
	case 0x0126:	/* SNB */
	case 0x0166:	/* IVB */
	case 0x0a16:	/* HSW */
	case 0x1616:	/* BDW */
		off = 0xC7204;
		break;
	}

	/* toggle PP_CONTROL backlight & power state */
	if(blank)
		scr->mmio[off/4] &= ~0x5;
	else
		scr->mmio[off/4] |= 0x5;
}

static void
igfxdrawinit(VGAscr *scr)
{
	scr->blank = igfxblank;
}

VGAdev vgaigfxdev = {
	"igfx",
	igfxenable,
	nil,
	nil,
	nil,
	igfxdrawinit,
};

static void
igfxcurload(VGAscr* scr, Cursor* curs)
{
	uchar set, clr;
	u32int *p;
	int i, j;

	if(scr->storage == 0)
		return;
	p = (u32int*)((uchar*)scr->vaddr + scr->storage);
	memset(p, 0, 64*64*4);
	for(i=0;i<32;i++) {
		set = curs->set[i];
		clr = curs->clr[i];
		for(j=0x80; j; j>>=1){
			if((set|clr)&j)
				*p++ = (0xFF<<24) | (set&j ? 0x000000 : 0xFFFFFF);
			else
				*p++ = 0;
		}
		if(i & 1)
			p += 64-16;
	}
	scr->offset = curs->offset;
}

enum {
	CURCTL = 0,
	CURBASE,
	CURPOS,

	NPIPE = 4,
};

static u32int*
igfxcurregs(VGAscr* scr, int pipe)
{
	u32int o;

	if(scr->mmio == nil || scr->storage == 0)
		return nil;
	o = pipe == 3 ? 0xf000 : pipe*0x1000;
	/* check PIPExCONF if enabled */
	if((scr->mmio[(0x70008 | o)/4] & (1<<31)) == 0)
		return nil;
	switch(scr->pci->did){
	case 0x0412:	/* Haswell HD Graphics 4600 */
	case 0x0a16:	/* Haswell HD Graphics 4400 */
	case 0x0a06:
	case 0x1616:	/* Broadwell HD 5500 */
		if(pipe > 3)
			return nil;
		if(pipe == 3)
			o = 0;
		break;
	case 0x0166:	/* Ivy Bridge */
	case 0x0152:	/* Core-i3 */
		if(pipe > 2)
			return nil;
		break;
	case 0x2592:	/* GM915 */
	case 0x2a42:	/* X200 */
	case 0x29a2:	/* 82P965/G965 HECI desktop */
	case 0x2a02:	/* CF-R7 */
	case 0x0102:	/* Sndy Bridge */
	case 0x0126:	/* Sandy Bridge HD Graphics 3000: B's at 0x700c0 */
		if(pipe > 1)
			return nil;
		o = pipe*0x40;
		break;
	default:
		if(pipe > 0)
			return nil;
	}
	return (u32int*)((uchar*)scr->mmio + (0x70080 + o));
}

/*
 * Where pipe's plane starts scanning the screen: the origin of its
 * part in an extended screen (aux/vga sets planes at offsets in one
 * framebuffer at GTT 0), ZP for a whole or mirrored screen.
 */
static Point curorg[NPIPE];
static Point igfxplaneorg(VGAscr*, int);
static Point cursz[NPIPE];	/* pipe's size; 0: cursor always on */
static int curon[NPIPE];	/* pipe's cursor plane on, -1 unknown */

/* an extended screen's pipe's size (PIPExSRC); ZP for one screen or a mirror */
static Point
igfxpipesize(VGAscr* scr, int pipe)
{
	u32int v;

	if(eqpt(igfxplaneorg(scr, 0), ZP) && eqpt(igfxplaneorg(scr, 1), ZP)
	&& eqpt(igfxplaneorg(scr, 2), ZP))
		return ZP;
	v = scr->mmio[(0x6001c | pipe*0x1000)/4];
	return Pt((v>>16 & 0xFFF) + 1, (v & 0xFFF) + 1);
}

static Point
igfxplaneorg(VGAscr* scr, int pipe)
{
	u32int o, stride, off;

	if(scr->mmio == nil || pipe > 2)
		return ZP;
	o = pipe*0x1000;
	stride = scr->mmio[(0x70188 | o)/4];
	switch(scr->pci->did){
	case 0x2582:	/* 915 and 945: DSPxADDR alone */
	case 0x2592:
	case 0x2772:
	case 0x27a2:
	case 0x27ae:
		off = scr->mmio[(0x70184 | o)/4];
		break;
	case 0x2a42:	/* gen4 and later linear: DSPxSURF + DSPxLINOFF */
	case 0x29a2:
	case 0x2a02:
	case 0x0102:
	case 0x0126:
	case 0x0166:
	case 0x0152:
		off = scr->mmio[(0x7019c | o)/4] + scr->mmio[(0x70184 | o)/4];
		break;
	default:
		return ZP;
	}
	if(stride == 0 || off >= stride*scr->height)
		return ZP;
	return Pt(off%stride / 4, off/stride);
}

/*
 * A cursor plane left on wholly outside its pipe (another monitor's
 * part of an extended screen) starves the plane: the pipe shows
 * black below some line. So each pipe's cursor is on only while
 * the cursor is on that pipe.
 */
static void
igfxcurshow(VGAscr* scr, u32int *r, int i, int on)
{
	if(curon[i] == on)
		return;
	curon[i] = on;
	if(on)
		r[CURCTL] = (r[CURCTL] & ~(3<<28 | 1<<5)) | (i<<28) | 7;
	else
		r[CURCTL] &= ~(1<<5 | 7);
	r[CURBASE] = scr->storage;	/* arm */
}

static int
igfxcurmove(VGAscr* scr, Point p)
{
	int i, x, y;
	u32int *r;

	for(i=0; i<NPIPE; i++){
		if((r = igfxcurregs(scr, i)) != nil){
			x = p.x + scr->offset.x - curorg[i].x;
			y = p.y + scr->offset.y - curorg[i].y;
			if(cursz[i].x > 0 && (x <= -64 || y <= -64 || x >= cursz[i].x || y >= cursz[i].y)){
				igfxcurshow(scr, r, i, 0);
				continue;
			}
			if(x < 0) x = -x | 0x8000;
			if(y < 0) y = -y | 0x8000;
			r[CURPOS] = (y << 16) | x;
			igfxcurshow(scr, r, i, 1);
		}
	}
	return 0;
}

static void
igfxcurenable(VGAscr* scr)
{
	u32int *r;
	int i;

	igfxenable(scr);
	igfxcurload(scr, &cursor);
	for(i=0; i<NPIPE; i++){
		curorg[i] = igfxplaneorg(scr, i);
		cursz[i] = igfxpipesize(scr, i);
		curon[i] = -1;
	}
	igfxcurmove(scr, ZP);
}

static void
igfxcurdisable(VGAscr* scr)
{
	u32int *r;
	int i;

	for(i=0; i<NPIPE; i++){
		if((r = igfxcurregs(scr, i)) != nil){
			r[CURCTL] &= ~(1<<5 | 7);
			r[CURBASE] = 0;
		}
	}
}

VGAcur vgaigfxcur = {
	"igfxhwgc",
	igfxcurenable,
	igfxcurdisable,
	igfxcurload,
	igfxcurmove,
};
