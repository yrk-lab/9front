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

static int igfxcuron;	/* between curenable and curdisable */
static u32int igfxcurctl[NPIPE];	/* each pipe's CURCTL with the cursor on */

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
 * The part of the screen pipe i shows: one pipe each on its own part
 * of a wide screen (aux/vga's extend), or both on all of it (one, or
 * a mirror).  The plane starts DSPxLINOFF bytes into the screen,
 * DSPxSTRIDE bytes a row (gen4 on; gen3 keeps an address there).
 */
static Rectangle
igfxpiperect(VGAscr *scr, int i)
{
	u32int o, src, off, stride;
	Rectangle r;

	o = i == 3 ? 0xf000 : i*0x1000;
	src = scr->mmio[(0x6001c | o)/4];
	r.min = ZP;
	r.max = Pt((src>>16 & 0xFFF) + 1, (src & 0xFFF) + 1);
	switch(scr->pci->did){
	case 0x2582:	/* 915G */
	case 0x2592:	/* 915GM */
	case 0x2772:	/* 945G */
	case 0x27a2:	/* 945GM */
	case 0x27ae:	/* 945GME */
		return r;
	}
	off = scr->mmio[(0x70184 | o)/4];
	stride = scr->mmio[(0x70188 | o)/4];
	if(stride == 0)
		return r;
	return rectaddpt(r, Pt(off%stride / 4, off/stride));
}

static int
igfxcurmove(VGAscr* scr, Point p)
{
	int i, x, y, on;
	Rectangle pr;
	u32int *r;

	for(i=0; i<NPIPE; i++){
		if((r = igfxcurregs(scr, i)) != nil){
			pr = igfxpiperect(scr, i);
			/*
			 * on a pipe that shows another part of the screen,
			 * the cursor plane goes off: the hardware is not
			 * to scan it out entirely off its picture
			 */
			on = rectXrect(Rpt(addpt(p, scr->offset), addpt(p, addpt(scr->offset, Pt(64, 64)))), pr);
			if(!on){
				if(r[CURCTL] & 7){
					r[CURCTL] &= ~(1<<5 | 7);
					r[CURBASE] = scr->storage;	/* arm */
				}
				continue;
			}
			x = p.x - pr.min.x + scr->offset.x;
			if(x < 0) x = -x | 0x8000;
			y = p.y - pr.min.y + scr->offset.y;
			if(y < 0) y = -y | 0x8000;
			r[CURPOS] = (y << 16) | x;
			if((r[CURCTL] & 7) == 0 && igfxcuron && igfxcurctl[i] != 0){
				r[CURCTL] = igfxcurctl[i];
				r[CURBASE] = scr->storage;	/* arm */
			}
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
		if((r = igfxcurregs(scr, i)) != nil){
			r[CURCTL] = (r[CURCTL] & ~(3<<28 | 1<<5)) | (i<<28) | 7;
			r[CURBASE] = scr->storage;
			igfxcurctl[i] = r[CURCTL];
		}
	}
	igfxcuron = 1;
	igfxcurmove(scr, ZP);
}

static void
igfxcurdisable(VGAscr* scr)
{
	u32int *r;
	int i;

	igfxcuron = 0;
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
