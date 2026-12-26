/*
 * The interrupt of an Intel chipset's SMBus controller, for
 * mousewait (see mouse(3)): a laptop's touch pad on that bus is
 * driven by a user program, which does the transfers itself, by
 * #P/iob, so the ports are not claimed here.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/error.h"
#include "../port/pci.h"

enum {
	/* pci configuration */
	Pcihcfg	= 0x40,
		Hosten	= 1<<0,
		Smien	= 1<<1,		/* interrupts go to the firmware */

	/* ports */
	Hststs	= 0x00,
		Intr	= 1<<1,		/* a transfer is done */
		Errs	= 7<<2,		/* or failed */
		Done	= 1<<7,
	Slvsts	= 0x10,
		Notify	= 1<<0,		/* a device wants attention */
	Slvcmd	= 0x11,
		Notifyen = 1<<0,
};

static Pcidev	*pci;
static int	port;

static void
smbintr(Ureg*, void*)
{
	int s, a;

	/* the line is shared */
	s = inb(port+Hststs) & (Intr|Errs|Done);
	a = inb(port+Slvsts) & Notify;
	if((s & (Intr|Errs)) == 0)
		s = 0;
	if(s == 0 && a == 0)
		return;
	if(s != 0)
		outb(port+Hststs, s);
	if(a != 0)
		outb(port+Slvsts, a);
	mouseattention(s, a);
}

static void
smbenable(void)
{
	Pcidev *p;

	for(p = nil; p = pcimatch(p, 0x8086, 0);)
		if(p->ccrb == 0x0c && p->ccru == 0x05)
			break;
	if(p == nil || (p->mem[4].bar & 1) == 0
	|| (pcicfgr8(p, Pcihcfg) & (Hosten|Smien)) != Hosten)
		error("no SMBus controller");
	port = p->mem[4].bar & ~31;
	if(port == 0)
		error("no SMBus controller");
	pcienable(p);
	pci = p;
	intrenable(p->intl, smbintr, nil, p->tbdf, "mousesmb");
	outb(port+Slvsts, Notify);
	outb(port+Slvcmd, inb(port+Slvcmd) | Notifyen);
}

static void
smbdisable(void)
{
	outb(port+Slvcmd, inb(port+Slvcmd) & ~Notifyen);
	intrdisable(pci->intl, smbintr, nil, pci->tbdf, "mousesmb");
}

static Mousewait smbwait = {
	smbenable,
	smbdisable,
};

void
mousesmblink(void)
{
	mousewait = &smbwait;
}
