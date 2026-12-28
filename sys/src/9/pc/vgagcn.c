/*
 * The cursor of AMD GCN 1 cards (display engine 6), where the video
 * BIOS set the mode and vgavesa shows it: one plane, 64 by 64 pixels,
 * over the picture. Registers as in Linux's radeon_cursor.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/pci.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"

enum {
	/* bytes; the other controllers' are at crtc[] */
	GrphAddr	= 0x6810,
	GrphAddrhi	= 0x681c,
	CurControl	= 0x6998,
		CurOn		= 1<<0,
		CurPremult	= 2<<8,
		CurUrgent	= 4<<24,	/* as the BIOS leaves it */
	CurAddr		= 0x699c,
	CurSize		= 0x69a0,
	CurAddrhi	= 0x69a4,
	CurPos		= 0x69a8,
	CurHot		= 0x69ac,
	CurUpdate	= 0x69b8,
		CurLock		= 1<<16,
	CrtcControl	= 0x6e70,
		CrtcOn		= 1<<0,
	HdpFlush	= 0x5480,

	Side		= 64,
	Curbytes	= Side*Side*4,
};

extern VGAcur vgasoftcur;

static ulong crtc[] = { 0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00 };

static struct {
	u32int	*mmio;
	ulong	off;		/* the controller that is on */
} gcn;

#define	REG(r)	gcn.mmio[(gcn.off+(r))/4]

static Pcidev*
gcncard(void)
{
	Pcidev *p;

	for(p = nil; (p = pcimatch(p, 0x1002, 0)) != nil;)
		if(p->ccrb == Pcibcdisp && p->did >= 0x6780 && p->did <= 0x679f)
			return p;	/* Tahiti */
	return nil;
}

static void
gcncurload(VGAscr *scr, Cursor *curs)
{
	u32int *p;
	uchar set, clr;
	int i, j;

	if(scr->storage == 0)
		return;
	p = (u32int*)((uchar*)scr->vaddr + scr->storage);
	memset(p, 0, Curbytes);
	for(i = 0; i < 32; i++){
		set = curs->set[i];
		clr = curs->clr[i];
		for(j = 0x80; j != 0; j >>= 1)
			*p++ = set&j ? 0xFF000000 : clr&j ? 0xFFFFFFFF : 0;
		if(i & 1)
			p += Side-16;
	}
	scr->offset = curs->offset;
	coherence();
	gcn.mmio[HdpFlush/4] = 1;
}

static int
gcncurmove(VGAscr *scr, Point p)
{
	Point hot;

	if(scr->storage == 0)
		return 1;
	/* past the left and top edges the image starts further in */
	p = addpt(p, scr->offset);
	hot = ZP;
	if(p.x < 0){
		hot.x = -p.x;
		p.x = 0;
	}
	if(p.y < 0){
		hot.y = -p.y;
		p.y = 0;
	}
	REG(CurUpdate) |= CurLock;
	REG(CurPos) = p.x<<16 | p.y;
	REG(CurHot) = hot.x<<16 | hot.y;
	REG(CurUpdate) &= ~CurLock;
	return 0;
}

static void
gcncurdisable(VGAscr *scr)
{
	if(scr->storage == 0)
		return;
	REG(CurControl) = CurUrgent;
	scr->storage = 0;
}

/* the controller that shows the screen's memory, or -1 */
static int
gcndisplay(VGAscr *scr)
{
	Pcidev *p;
	int i;

	if((p = gcncard()) == nil || p->mem[2].size == 0)
		return -1;
	if(scr->paddr != (p->mem[0].bar&~0xF) || scr->apsize < 16*MB)
		return -1;
	if(gcn.mmio == nil && (gcn.mmio = vmap(p->mem[2].bar&~0xF, p->mem[2].size)) == nil)
		return -1;
	for(i = 0; i < nelem(crtc); i++)
		if(gcn.mmio[(crtc[i]+CrtcControl)/4] & CrtcOn)
			return i;
	return -1;
}

static void
gcncurenable(VGAscr *scr)
{
	uvlong a;
	int i;

	scr->storage = 0;
	if((i = gcndisplay(scr)) < 0){
		scr->cur = &vgasoftcur;
		scr->cur->enable(scr);
		return;
	}
	gcn.off = crtc[i];
	/* the image: at the end of what is mapped of the card's memory */
	scr->storage = scr->apsize - Curbytes & ~(BY2PG-1);
	a = REG(GrphAddr) | (uvlong)REG(GrphAddrhi)<<32;
	a += scr->storage;	/* the screen starts where the mapping does */
	gcncurload(scr, &cursor);
	REG(CurUpdate) |= CurLock;
	REG(CurAddrhi) = a>>32;
	REG(CurAddr) = a;
	REG(CurSize) = (Side-1)<<16 | Side-1;
	REG(CurControl) = CurUrgent | CurPremult | CurOn;
	REG(CurUpdate) &= ~CurLock;
	gcncurmove(scr, ZP);
}

VGAcur vgagcncur = {
	"gcnhwgc",
	gcncurenable,
	gcncurdisable,
	gcncurload,
	gcncurmove,
};
