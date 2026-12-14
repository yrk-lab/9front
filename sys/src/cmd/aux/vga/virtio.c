#include <u.h>
#include <libc.h>
#include <bio.h>

#include "pci.h"
#include "vga.h"

/*
 * virtio-gpu: any size, 32 bits; the kernel driver
 * allocates the screen's memory and shows it.
 */
static void
snarf(Vga* vga, Ctlr* ctlr)
{
	if(vga->pci == nil)
		error("%s: vga->pci not set\n", ctlr->name);
	vgactlpci(vga->pci);
	ctlr->flag |= Fsnarf;
}

static void
options(Vga*, Ctlr* ctlr)
{
	ctlr->flag |= Hlinear|Foptions;
}

static void
init(Vga* vga, Ctlr* ctlr)
{
	if(vga->mode->z != 32){
		vga->mode->z = 32;
		vga->mode->chan[0] = 0;
	}
	if(vga->mode->chan[0] == 0)
		strcpy(vga->mode->chan, "x8r8g8b8");
	vga->apz = vga->virtx*vga->virty*4;
	ctlr->flag |= Ulinear|Finit;
}

static void
load(Vga*, Ctlr* ctlr)
{
	ctlr->flag |= Fload;
}

Ctlr virtio = {
	"virtio",			/* name */
	snarf,				/* snarf */
	options,			/* options */
	init,				/* init */
	load,				/* load */
	0,				/* dump */
};
