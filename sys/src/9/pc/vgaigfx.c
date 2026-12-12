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

static uintptr
igfxcuralloc(Pcidev *pci, void *mmio, int apsize)
{
	int n;
	u32int pa, *buf, *p, *e;

	buf = mallocalign(64*64*4, BY2PG, 0, 0);
	if(buf == nil){
		print("igfx: no memory for cursor image\n");
		return 0;
	}
	n = (apsize > 128*MB ? 128*1024 : apsize/1024) / 4 - 4;
	p = (u32int*)((uchar*)mmio + pci->mem[0].size/2) + n;
	*(u32int*)((uchar*)mmio + 0x2170) = 0;	/* flush write buffers */
	for(e=p+4, pa=PADDR(buf); p<e; p++, pa+=1<<12)
		*p = pa | 1;
	*(u32int*)((uchar*)mmio + 0x2170) = 0;	/* flush write buffers */
	return (uintptr)n << 12;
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

enum {
	/* blitter command streamer ring buffer (BCS_RINGBUF) */
	Rtail	= 0x22030/4,
	Rhead,
	Rstart,
	Rctl,

	Ringsz	= 4096,		/* one page, as aux/vga sets it up */
};

extern void (*blitbusy)(char*, int);

static uvlong bltticks;	/* the blitter's busy time, in fastticks */

/* #i/gpu's line for the blitter */
static void
igfxbltbusy(char *buf, int n)
{
	snprint(buf, n, "blit %llud\n", fastticks2ns(bltticks));
}

static int
igfxblt(VGAscr *scr, u32int *cmd, int n)
{
	u32int *mmio, *ring;
	int i, t;
	uvlong t0;

	mmio = (u32int*)scr->mmio;
	ring = (u32int*)((uchar*)scr->vaddr + (mmio[Rstart] & ~0xFFF));
	t = (mmio[Rtail] & 0x1FFFF8) / 4;
	if(t + n + 10 >= Ringsz/4){
		while(t < Ringsz/4)
			ring[t++] = 0;		/* MI_NOOP */
		t = 0;
	}
	for(i = 0; i < n; i++)
		ring[t++] = cmd[i];

	/* the flush, with fence writes bypassed around it */
	ring[t++] = 0x22<<23 | 1;	/* MI_LOAD_REGISTER_IMM */
	ring[t++] = 0x2209C;		/* BCS_MI_MODE */
	ring[t++] = 0x00020002;		/* bypass fence write */
	ring[t++] = 0x26<<23 | 1;	/* MI_FLUSH_DW, no post-sync write */
	ring[t++] = 0;
	ring[t++] = 0;
	ring[t++] = 0x22<<23 | 1;	/* MI_LOAD_REGISTER_IMM */
	ring[t++] = 0x2209C;
	ring[t++] = 0x00020000;		/* normal fence writes */
	ring[t++] = 1<<22;		/* MI_NOOP with NOP_ID, needed after the last flush */

	coherence();
	t0 = fastticks(nil);
	mmio[Rtail] = t*4;
	for(i = 0; i < 1000000; i++)
		if((mmio[Rhead] & 0x1FFFFC) == t*4){
			/* the wait is the blit: the CPU waits for each */
			bltticks += fastticks(nil) - t0;
			return 1;
		}

	iprint("igfx: blitter timeout: head %#ux tail %#ux ctl %#ux\n",
		mmio[Rhead], mmio[Rtail], mmio[Rctl]);
	scr->fill = nil;
	scr->scroll = nil;
	return 0;
}

static int
igfxfill(VGAscr *scr, Rectangle r, ulong color)
{
	u32int cmd[6];

	if(Dx(r)*Dy(r) < 4096)
		return 0;
	cmd[0] = 2<<29 | 0x50<<22 | 3<<20 | 4;	/* XY_COLOR_BLT, all 4 channels */
	cmd[1] = 3<<24 | 0xF0<<16 | scr->pitch;	/* 32 bit, PATCOPY, pitch in bytes */
	cmd[2] = r.min.y<<16 | r.min.x;
	cmd[3] = r.max.y<<16 | r.max.x;
	cmd[4] = 0;				/* screen at graphics address 0 */
	cmd[5] = color;
	return igfxblt(scr, cmd, nelem(cmd));
}

static int
igfxscroll(VGAscr *scr, Rectangle r, Rectangle sr)
{
	u32int cmd[8];

	if(Dx(r)*Dy(r) < 4096)
		return 0;
	cmd[0] = 2<<29 | 0x53<<22 | 3<<20 | 6;	/* XY_SRC_COPY_BLT, all 4 channels */
	cmd[1] = 3<<24 | 0xCC<<16 | scr->pitch;	/* 32 bit, SRCCOPY */
	cmd[2] = r.min.y<<16 | r.min.x;
	cmd[3] = r.max.y<<16 | r.max.x;
	cmd[4] = 0;
	cmd[5] = sr.min.y<<16 | sr.min.x;
	cmd[6] = scr->pitch;
	cmd[7] = 0;
	return igfxblt(scr, cmd, nelem(cmd));
}

static void
igfxdrawinit(VGAscr *scr)
{
	u32int *mmio, start;

	scr->blank = igfxblank;

	// aux/vga enables the blitter's ring when it knows how to
	mmio = (u32int*)scr->mmio;
	if(mmio == nil || scr->gscreen->depth != 32)
		return;
	start = mmio[Rstart] & ~0xFFF;
	if((mmio[Rctl] & 0x1FF001) != 1
	|| start < scr->pitch*scr->height
	|| start + Ringsz > scr->apsize)
		return;
	scr->fill = igfxfill;
	scr->scroll = igfxscroll;
	blitbusy = igfxbltbusy;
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
	case 0x0126:	/* Sandy Bridge HD Graphics 3000 */
		if(pipe > 2)
			return nil;
		break;
	case 0x2592:	/* GM915 */
	case 0x2a42:	/* X200 */
	case 0x29a2:	/* 82P965/G965 HECI desktop */
	case 0x2a02:	/* CF-R7 */
	case 0x0102:	/* Sndy Bridge */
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

static int
igfxcurmove(VGAscr* scr, Point p)
{
	int i, x, y;
	u32int *r;

	for(i=0; i<NPIPE; i++){
		if((r = igfxcurregs(scr, i)) != nil){
			x = p.x + scr->offset.x;
			if(x < 0) x = -x | 0x8000;
			y = p.y + scr->offset.y;
			if(y < 0) y = -y | 0x8000;
			r[CURPOS] = (y << 16) | x;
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
	igfxcurmove(scr, ZP);

	for(i=0; i<NPIPE; i++){
		if((r = igfxcurregs(scr, i)) != nil){
			r[CURCTL] = (r[CURCTL] & ~(3<<28 | 1<<5)) | (i<<28) | 7;
			r[CURBASE] = scr->storage;
		}
	}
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
