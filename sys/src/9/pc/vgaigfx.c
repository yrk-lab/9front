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
 * Gen3 (915, 945): the GTT is not in the registers' BAR, and the
 * cursor is read from a physical address, not a graphics one.
 */
static int
isgen3(Pcidev *pci)
{
	switch(pci->did){
	case 0x2582:	/* 915G */
	case 0x2592:	/* 915GM */
	case 0x2772:	/* 945G */
	case 0x27a2:	/* 945GM */
	case 0x27ae:	/* 945GME */
		return 1;
	}
	return 0;
}

/* Gen8 and later (Broadwell, Skylake): entries in the GTT are 64 bits wide */
static int
isgen8(Pcidev *pci)
{
	switch(pci->did){
	case 0x1616:	/* Broadwell HD 5500 */
	case 0x1916:	/* Skylake HD 520 */
	case 0x3185:	/* Gemini Lake UHD 600 */
		return 1;
	}
	return 0;
}

/* those whose panel hangs off a transcoder of its own, eDP, not its pipe's */
static int
hasedp(Pcidev *pci)
{
	switch(pci->did){
	case 0x0412:	/* Haswell HD Graphics 4600 */
	case 0x041a:
	case 0x0a16:	/* Haswell HD Graphics 4400 */
	case 0x0a06:
	case 0x1616:	/* Broadwell HD 5500 */
	case 0x1916:	/* Skylake HD 520 */
		return 1;
	}
	return 0;
}

/*
 * size bytes for the display to read, in pages of their own: the cursor's
 * image, say. A page in the first megabyte is no good: Sandy Bridge's
 * display was seen to scan the video BIOS there, not the page, so keep
 * allocating until one lies above it.
 */
static void*
dispbuf(ulong size)
{
	void *buf, *low[8];
	int i, n;

	for(n=0; n<nelem(low); n++){
		buf = mallocalign(size, BY2PG, 0, 0);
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

/*
 * The firmware fills the GTT only for its picture and some memory after
 * it; the rest holds what was there at power on. On a Skylake half of
 * those entries were valid, nearly all leading to no memory, one of them
 * next to the cursor's image. The display and the engines read ahead,
 * past the end of what they are given, and such a read may stop the
 * whole machine. So have all entries from the firmware's last lead to a
 * page of zeros, up to those igfxtri.c looks after.
 */
static void
gttfill8(Pcidev *pci, void *mmio)
{
	uvlong *gtt, pa;
	ulong i, n;
	void *p;

	gtt = (uvlong*)((uchar*)mmio + pci->mem[0].size/2);
	n = (MB<<(pcicfgr16(pci, 0x50)>>6 & 3)) / sizeof(gtt[0]);	/* GGC: the table's size */
	if(n > 1024*MB/BY2PG)
		n = 1024*MB/BY2PG;
	pa = gtt[0];
	if((pa & 1) == 0)
		return;
	for(i = 1; i < n && gtt[i] == pa + ((uvlong)i<<12); i++)
		;
	if((p = dispbuf(BY2PG)) == nil){
		print("igfx: no memory to fill the GTT\n");
		return;
	}
	memset(p, 0, BY2PG);
	for(; i < n; i++)
		gtt[i] = PADDR(p) | 1;
	USED(gtt[0]);	/* posted: read one back */
	*(u32int*)((uchar*)mmio + 0x101008) = 1;	/* flush the GTT's TLB */
}

static uintptr
igfxcuralloc(Pcidev *pci, void *mmio, int apsize)
{
	int i, n, wide;
	uvlong pa, e;
	void *buf;
	uchar *gtt;

	if(isgen3(pci)){
		if((buf = dispbuf(64*64*4)) == nil){
			print("igfx: no memory for cursor image\n");
			return 0;
		}
		return PADDR(buf);
	}
	n = (apsize > 128*MB ? 128*1024 : apsize/1024) / 4 - 4;
	gtt = (uchar*)mmio + pci->mem[0].size/2;
	wide = isgen8(pci);
	pa = (wide ? ((uvlong*)gtt)[0] : ((u32int*)gtt)[0]) & ~0xFFFULL;

	/*
	 * the firmware maps stolen memory linearly into the aperture:
	 * if that reaches its last 16K, the image can stay there.
	 */
	for(i=0; i<4; i++){
		e = wide ? ((uvlong*)gtt)[n+i] : ((u32int*)gtt)[n+i];
		if((e & 1) == 0 || (e & ~0xFFFULL) != pa + ((uvlong)(n+i)<<12))
			break;
	}
	if(i == 4)
		return (uintptr)n << 12;

	buf = dispbuf(64*64*4);
	if(buf == nil){
		print("igfx: no memory for cursor image\n");
		return 0;
	}
	pa = PADDR(buf);
	if(wide){
		for(i=0; i<4; i++, pa+=1<<12)
			((uvlong*)gtt)[n+i] = pa | 1;
		*(u32int*)((uchar*)mmio + 0x101008) = 1;	/* flush the GTT's TLB */
		return (uintptr)n << 12;
	}
	*(u32int*)((uchar*)mmio + 0x2170) = 0;	/* flush write buffers */
	for(i=0; i<4; i++, pa+=1<<12)
		((u32int*)gtt)[n+i] = pa | 1;
	*(u32int*)((uchar*)mmio + 0x2170) = 0;	/* flush write buffers */
	return (uintptr)n << 12;
}

/*
 * Monitors plugged in or out, on Sandy and Ivy Bridge's PCH
 * (Cougar/Panther Point) and Skylake's: its hotplug detect raises the display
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
	Gen8master	= 0x44200/4,	/* Gen8 on: the top of the interrupts */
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
	Gen8pch	= 1<<23,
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

/* the PCH's hotplug bits, cleared, as display numbers */
static ulong
hpdports(u32int *r)
{
	u32int sde;
	ulong ports;
	int i;

	sde = r[Sdeiir];
	r[Pchhp] = r[Pchhp];
	r[Sdeiir] = sde;
	ports = 0;
	for(i=0; i<nelem(hpdbits); i++)
		if(sde & hpdbits[i].bit)
			ports |= 1<<hpdbits[i].port;
	return ports;
}

static void
igfxintr8(Ureg*, void *a)
{
	VGAscr *scr;
	u32int *r, iir;
	ulong ports;

	scr = a;
	r = (u32int*)scr->mmio;
	iir = r[Gen8master];
	if((iir & ~Master) == 0)
		return;
	r[Gen8master] = 0;
	ports = 0;
	if(iir & Gen8pch)
		ports = hpdports(r);
	r[Gen8master] = Master;
	if(ports != 0)
		vgaevent(ports);
}

static void
igfxintr(Ureg*, void *a)
{
	VGAscr *scr;
	u32int *r, de, iir;
	ulong ports;

	scr = a;
	r = (u32int*)scr->mmio;
	de = r[Deier];
	r[Deier] = de & ~Master;
	iir = r[Deiir];
	ports = 0;
	if(iir & hpdpch)
		ports = hpdports(r);
	r[Gtiir] = r[Gtiir];
	r[Pmiir] = r[Pmiir];
	r[Deiir] = iir;
	r[Deier] = de;
	if(ports != 0)
		vgaevent(ports);
}

/* the interrupt enables of everything but the PCH: GT, pipes, port, misc, power unit */
static ulong ier8[] = {
	0x4430C, 0x4431C, 0x4432C, 0x4433C, 0x4440C, 0x4441C, 0x4442C,
	0x4444C, 0x4446C, 0x444EC,
};

static void
igfxhotplug8(VGAscr *scr)
{
	Pcidev *p;
	u32int *r, sde;
	int i;

	p = scr->pci;
	r = (u32int*)scr->mmio;
	sde = 0;
	for(i=1; i<nelem(hpdbits); i++)	/* no VGA port */
		sde |= hpdbits[i].bit;
	r[Gen8master] = 0;
	for(i=0; i<nelem(ier8); i++)
		r[ier8[i]/4] = 0;
	r[Pchhp] |= Hpden;
	r[Sdeimr] = ~sde;
	r[Sdeier] = sde;
	r[Sdeiir] = ~0;
	pcisetbme(p);		/* an MSI is a write of its own */
	intrenable(p->intl, igfxintr8, scr, p->tbdf, "igfx");
	vgahotplug = 1;
	r[Gen8master] = Master;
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
	case 0x1910:	/* Skylake */
		igfxhotplug8(scr);	/* it has MSI, and no line */
		return;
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
	pcisetbme(p);		/* an MSI is a write of its own; a warm start turns it off */
	intrenable(p->intl, igfxintr, scr, p->tbdf, "igfx");
	vgahotplug = 1;
	r[Deier] = Master | hpdpch;
}

static int igfxblankleft(Point);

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
		if(isgen8(p))
			gttfill8(p, scr->mmio);
		scr->storage = igfxcuralloc(p, scr->mmio, scr->apsize);
	}
	igfxhotplug(scr);
	blankleft = igfxblankleft;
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
	case 0x27a2:	/* GM945 */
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

	case 0x1916:	/* SKL */
		/* the light alone: a DisplayPort panel without power needs its link trained again */
		if(blank)
			scr->mmio[0xC7204/4] &= ~0x4;
		else
			scr->mmio[0xC7204/4] |= 0x4;
		return;
	}

	/* toggle PP_CONTROL backlight & power state */
	if(blank)
		scr->mmio[off/4] &= ~0x5;
	else
		scr->mmio[off/4] |= 0x5;
}

/*
 * the panel's light is pulsed by the PCH: the period and how much of
 * it is lit, which Sandy Bridge's PCH takes from the CPU's side
 */
static int
igfxbrightness(VGAscr *scr, int pct)
{
	u32int v, max, duty;

	duty = 0xC8254/4;
	if(scr->pci->did == 0x0126)
		duty = 0x48254/4;
	max = scr->mmio[0xC8254/4]>>16;
	if(max == 0)
		return 0;
	v = scr->mmio[duty];
	if(pct > 0){
		v = (v & ~0xFFFF) | (max*pct + 50)/100;
		scr->mmio[duty] = v;
	}
	return ((v & 0xFFFF)*100 + max/2) / max;
}

enum {
	/* blitter command streamer ring buffer (BCS_RINGBUF) */
	Rtail	= 0x22030/4,
	Rhead,
	Rstart,
	Rctl,

	Ringsz	= 4096,		/* one page, as aux/vga sets it up */
};

/*
 * The GPU's clock. Nothing else asks the PCU for more than the lowest
 * (RPn: 650 MHz on Sandy Bridge's HD 3000, where the top, RP0, is
 * 1300), and the 3D engine draws about a sixth slower then. Ask for RP0
 * while the GPU draws, and RPn again once nothing was sent for
 * Clkidle ms. Sandy and Ivy Bridge (GEN6_RPNSWREQ); Skylake counts in
 * thirds of 50 MHz, at bit 23.
 */
enum {
	Rpnswreq	= 0xA008/4,	/* frequency request, 50 MHz units at bit 25 */
	Rpcap	= 0x145998/4,	/* GEN6_RP_STATE_CAP: RP0 7:0, RPn 23:16 */
	Clkidle	= 100,
};

static struct {
	u32int	*mmio;
	u32int	lo, hi;		/* the requests for RPn, RP0 */
	int	fast;		/* RP0 asked for */
	int	used;		/* something sent since the last tick */
} clk;

/* the GPU is sent work */
void
igfxclkup(void)
{
	if(clk.mmio == nil)
		return;
	clk.used = 1;
	if(!clk.fast){
		clk.fast = 1;
		clk.mmio[Rpnswreq] = clk.hi;
	}
}

static void
clktick(void)
{
	if(clk.fast && !clk.used){
		clk.fast = 0;
		clk.mmio[Rpnswreq] = clk.lo;
	}
	clk.used = 0;
}

static void
clkinit(VGAscr *scr)
{
	u32int cap;
	int skl;

	skl = scr->pci->did == 0x1916;
	if(clk.mmio != nil || (scr->pci->did>>8) != 0x01 && !skl)
		return;
	cap = ((u32int*)scr->mmio)[Rpcap];
	clk.hi = cap & 0xFF;
	clk.lo = cap>>16 & 0xFF;
	if(clk.lo == 0 || clk.hi < clk.lo)
		return;
	clk.lo = skl ? clk.lo*3<<23 : clk.lo<<25;
	clk.hi = skl ? clk.hi*3<<23 : clk.hi<<25;
	clk.mmio = (u32int*)scr->mmio;
	addclock0link(clktick, Clkidle);
}

/*
 * Blits are queued, not waited for: memsyncall has memdraw call
 * memsynchook before it touches an image, which waits for them if it
 * is the screen (bltsync, or igfxtri's igfxsync). After a flush before
 * and after it, each blit stores the GPU's TIMESTAMP to its slot in a
 * page of ours, for vgactl's gpubusy, then a word that tells the CPU
 * it is done.
 */
enum {
	Nbq	= 32,		/* blits in flight */
	Minblt	= 128*128,	/* pixels: smaller ones the CPU does as fast (Sandy Bridge) */
};

static struct {
	VGAscr	*scr;
	int	wide;		/* Gen9: 64-bit addresses */
	u32int	*ts;		/* 4 words a slot: start, end timestamps (low words), done; ~0 till written */
	ulong	tsga;		/* its graphics address */
	int	pend[Nbq];
	int	npend;
	int	slot;		/* the next blit's */
	uvlong	busy;		/* ticks */
} bq;

/* account the blits done; how many are not */
int
igfxbltpending(void)
{
	u32int *s;
	int k;

	if(bq.npend == 0)
		return 0;
	for(k = 0; k < Nbq; k++){
		s = bq.ts + 4*k;
		if(bq.pend[k] && s[2] != ~0){
			if(s[0] != ~0 && s[1] != ~0)
				bq.busy += s[1] - s[0];
			bq.pend[k] = 0;
			bq.npend--;
		}
	}
	return bq.npend;
}

/* wait for blit slot k, or every blit if k < 0 */
static void
bltwait1(int k)
{
	int i;
	u32int *mmio;

	for(i = 0; i < 10000000; i++){
		igfxbltpending();
		if(k < 0 ? bq.npend == 0 : !bq.pend[k])
			return;
		if((i & 1023) == 1023 && islo())
			sched();
	}
	mmio = (u32int*)bq.scr->mmio;
	iprint("igfx: blitter timeout: head %#ux tail %#ux ctl %#ux\n",
		mmio[Rhead], mmio[Rtail], mmio[Rctl]);
	bq.scr->fill = nil;
	bq.scr->scroll = nil;
	memset(bq.pend, 0, sizeof bq.pend);
	bq.npend = 0;
}

void
igfxbltwait(void)
{
	bltwait1(-1);
}

/* memsynchook while igfxtri has not set its own */
static void
bltsync(Memimage *i, Rectangle, int)
{
	if(i == nil || ishwimage(i))
		igfxbltwait();
	if(igfxbltpending() == 0)
		memsyncall = 0;
}

/*
 * vgactl's gpubusy: the blitter's time. Its reader has no lock, so it
 * leaves the accounting to those who draw.
 */
static uvlong
igfxbltbusy(void)
{
	uvlong b;
	u32int *s;
	int k;

	b = bq.busy;
	for(k = 0; k < Nbq; k++){
		s = bq.ts + 4*k;
		if(bq.pend[k] && s[2] != ~0 && s[0] != ~0 && s[1] != ~0)
			b += s[1] - s[0];
	}
	return bq.wide ? b*1000/12 : b*80;	/* 12 MHz, 80 ns a tick */
}

/* a flush, with fence writes bypassed around it; then the timestamp to ga */
static int
bltflush(u32int *ring, int t, ulong ga)
{
	if(bq.wide){
		ring[t++] = 0x26<<23 | 2;	/* MI_FLUSH_DW, no post-sync write */
		ring[t++] = 0;
		ring[t++] = 0;
		ring[t++] = 0;
		ring[t++] = 0x24<<23 | 1<<22 | 2;	/* MI_STORE_REGISTER_MEM, global GTT */
		ring[t++] = 0x22358;		/* BCS_TIMESTAMP, its low word */
		ring[t++] = ga;
		ring[t++] = 0;
		return t;
	}
	ring[t++] = 0x22<<23 | 1;	/* MI_LOAD_REGISTER_IMM */
	ring[t++] = 0x2209C;		/* BCS_MI_MODE */
	ring[t++] = 0x00020002;		/* bypass fence write */
	ring[t++] = 0x26<<23 | 1;	/* MI_FLUSH_DW, no post-sync write */
	ring[t++] = 0;
	ring[t++] = 0;
	ring[t++] = 0x22<<23 | 1;	/* MI_LOAD_REGISTER_IMM */
	ring[t++] = 0x2209C;
	ring[t++] = 0x00020000;		/* normal fence writes */
	ring[t++] = 0x24<<23 | 1<<22 | 1;	/* MI_STORE_REGISTER_MEM, global GTT */
	ring[t++] = 0x2358;		/* TIMESTAMP, its low word: BCS_TIMESTAMP reads 0 */
	ring[t++] = ga;
	return t;
}

/* v to ga */
static int
bltstore(u32int *ring, int t, ulong ga, u32int v)
{
	ring[t++] = 0x20<<23 | 1<<22 | 2;	/* MI_STORE_DATA_IMM, global GTT */
	if(!bq.wide)
		ring[t++] = 0;
	ring[t++] = ga;
	if(bq.wide)
		ring[t++] = 0;
	ring[t++] = v;
	return t;
}

static int
igfxblt(VGAscr *scr, u32int *cmd, int n)
{
	u32int *mmio, *ring, *s;
	int i, t, k;

	mmio = (u32int*)scr->mmio;
	ring = (u32int*)((uchar*)scr->vaddr + (mmio[Rstart] & ~0xFFF));
	k = bq.slot;
	if(bq.pend[k])
		bltwait1(k);
	t = (mmio[Rtail] & 0x1FFFF8) / 4;
	if(t + n + 34 >= Ringsz/4){
		igfxbltwait();		/* the head is past what we overwrite */
		while(t < Ringsz/4)
			ring[t++] = 0;		/* MI_NOOP */
		t = 0;
	}
	if(scr->fill == nil)
		return 0;		/* timed out */
	s = bq.ts + 4*k;
	s[0] = s[1] = s[2] = s[3] = ~0;
	t = bltflush(ring, t, bq.tsga + 16*k);
	for(i = 0; i < n; i++)
		ring[t++] = cmd[i];
	t = bltflush(ring, t, bq.tsga + 16*k + 4);
	t = bltstore(ring, t, bq.tsga + 16*k + 8, k);
	ring[t++] = 1<<22;		/* MI_NOOP with NOP_ID, needed after the last flush */
	if(t & 1)
		ring[t++] = 0;		/* the tail on 8 bytes */

	coherence();
	mmio[Rtail] = t*4;
	bq.pend[k] = 1;
	bq.npend++;
	bq.slot = (k + 1) % Nbq;
	igfxclkup();
	if(memsynchook == nil)
		memsynchook = bltsync;
	memsyncall = 1;
	return 1;
}

/* the screen's graphics address, 0 */
static u32int*
scraddr(u32int *p)
{
	*p++ = 0;
	if(bq.wide)
		*p++ = 0;
	return p;
}

static int
igfxfill(VGAscr *scr, Rectangle r, ulong color)
{
	u32int cmd[7], *p;

	if(Dx(r)*Dy(r) < Minblt)
		return 0;
	p = cmd;
	*p++ = 2<<29 | 0x50<<22 | 3<<20 | 4+bq.wide;	/* XY_COLOR_BLT, all 4 channels */
	*p++ = 3<<24 | 0xF0<<16 | scr->pitch;	/* 32 bit, PATCOPY, pitch in bytes */
	*p++ = r.min.y<<16 | r.min.x;
	*p++ = r.max.y<<16 | r.max.x;
	p = scraddr(p);
	*p++ = color;
	return igfxblt(scr, cmd, p-cmd);
}

static int
igfxscroll(VGAscr *scr, Rectangle r, Rectangle sr)
{
	u32int cmd[10], *p;

	if(Dx(r)*Dy(r) < Minblt)
		return 0;
	p = cmd;
	*p++ = 2<<29 | 0x53<<22 | 3<<20 | 6+2*bq.wide;	/* XY_SRC_COPY_BLT, all 4 channels */
	*p++ = 3<<24 | 0xCC<<16 | scr->pitch;	/* 32 bit, SRCCOPY */
	*p++ = r.min.y<<16 | r.min.x;
	*p++ = r.max.y<<16 | r.max.x;
	p = scraddr(p);
	*p++ = sr.min.y<<16 | sr.min.x;
	*p++ = scr->pitch;
	p = scraddr(p);
	return igfxblt(scr, cmd, p-cmd);
}

/*
 * The timestamp page: the page of graphics memory after the ring,
 * in the aperture like it. A page of kernel memory mapped in the GTT
 * was missed on every other boot: after a kexec the blitter's TLB
 * kept the old kernel's page there.
 */
static int
bltinit(VGAscr *scr, u32int start)
{
	if(start + 2*Ringsz > scr->apsize)
		return -1;
	bq.ts = (u32int*)((uchar*)scr->vaddr + start + Ringsz);
	bq.tsga = start + Ringsz;
	bq.scr = scr;
	return 0;
}

/* i915tri.c: fills and scrolls on Gen3's one ring, if this is Gen3 */
int	(*i915drawinit)(VGAscr*);

static void
igfxdrawinit(VGAscr *scr)
{
	u32int *mmio, start;

	scr->blank = igfxblank;
	if(scr->mmio != nil && (scr->pci->did == 0x1916 || scr->pci->did == 0x0126))
		scr->brightness = igfxbrightness;
	if(i915drawinit != nil && scr->mmio != nil && i915drawinit(scr))
		return;

	// aux/vga enables the blitter's ring when it knows how to
	mmio = (u32int*)scr->mmio;
	if(mmio == nil)
		return;
	clkinit(scr);
	bq.wide = scr->pci->did == 0x1916;
	if(scr->gscreen->depth != 32 || isgen8(scr->pci) && !bq.wide)
		return;
	start = mmio[Rstart] & ~0xFFF;
	if((mmio[Rctl] & 0x1FF001) != 1
	|| start < scr->pitch*scr->height
	|| start + Ringsz > scr->apsize)
		return;
	if(bltinit(scr, start) < 0)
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

enum {
	CURCTL = 0,
	CURBASE,
	CURPOS,

	NPIPE = 4,
};

static u32int*	igfxcurregs(VGAscr*, int);

static Lock curlock;	/* the cursor registers: moves come without drawlock */
static int curup;

static void
curload(VGAscr* scr, Cursor* curs)
{
	uchar set, clr;
	u32int *p, *r;
	int i, j;

	if(scr->storage == 0)
		return;
	if(isgen3(scr->pci))
		p = KADDR(scr->storage);
	else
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
	if(isgen3(scr->pci)){
		wbinvd();	/* the display reads memory, not the CPU's cache */
		for(i=0; i<NPIPE; i++)	/* and takes the image when the base is written */
			if((r = igfxcurregs(scr, i)) != nil && (r[CURCTL] & 7) != 0)
				r[CURBASE] = scr->storage;
	}
}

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
	case 0x1916:	/* Skylake HD 520 */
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
	case 0x27a2:	/* GM945: its panel is on pipe B */
	case 0x27ae:	/* GME945 */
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
	if(pipe == 3)	/* the panel's transcoder, on pipe A */
		pipe = 0;
	v = scr->mmio[(0x6001c | pipe*0x1000)/4];
	return Pt((v>>16 & 0xFFF) + 1, (v & 0xFFF) + 1);
}

static Point
igfxplaneorg(VGAscr* scr, int pipe)
{
	u32int o, stride, off;

	if(pipe == 3 && scr->pci->did == 0x1916)	/* the panel's transcoder, on pipe A */
		pipe = 0;
	if(scr->mmio == nil || pipe > 2)
		return ZP;
	o = pipe*0x1000;
	stride = scr->mmio[(0x70188 | o)/4];
	switch(scr->pci->did){
	case 0x1916:	/* PLANE_CTL and PLANE_OFFSET: y, x */
		if((scr->mmio[(0x70180 | o)/4] & 1<<31) == 0)
			return ZP;
		off = scr->mmio[(0x701a4 | o)/4];
		return Pt(off & 0x1FFF, off>>16 & 0x1FFF);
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
	if(on && isgen3(scr->pci))	/* 64×64 ARGB: seen to work, unlike AND/XOR */
		r[CURCTL] = (r[CURCTL] & ~(3<<28 | 0x3F)) | (i<<28) | 0x27;
	else if(on && scr->pci->did == 0x1916)	/* 64×64 ARGB; no pipe select */
		r[CURCTL] = 0x27;
	else if(on)
		r[CURCTL] = (r[CURCTL] & ~(3<<28 | 1<<5)) | (i<<28) | 7;
	else
		r[CURCTL] &= ~(1<<5 | 7);
	r[CURBASE] = scr->storage;	/* arm */
}

static int
curmove(VGAscr* scr, Point p)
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
			/* Gen3 takes a new position when the base is written */
			if(isgen3(scr->pci) && (r[CURCTL] & 7) != 0)
				r[CURBASE] = scr->storage;
		}
	}
	return 0;
}

/*
 * For devdraw's vblank file: the monitor is the pipe that scans the
 * screen from org; the first, of a mirror's two.
 */
static int
igfxblankleft(Point org)
{
	VGAscr *scr;
	u32int *r, *t;
	int i, l;

	scr = &vgascreen[0];
	if(scr->mmio == nil)
		return -1;
	for(i=0; i<NPIPE && i<3; i++){
		r = (u32int*)scr->mmio + i*0x1000/4;
		t = r;
		if((t[0x70008/4] & 1<<31) == 0 && i == 0 && hasedp(scr->pci))
			t = (u32int*)scr->mmio + 0xF000/4;	/* the panel's, on pipe A */
		if((t[0x70008/4] & 1<<31) == 0 || !eqpt(igfxplaneorg(scr, i), org))
			continue;
		l = (t[0x60010/4] & 0x1FFF) + 1;	/* VBLANK_x's start */
		l -= r[0x70000/4] & 0x1FFF;		/* PIPExDSL, 0 is the picture's first */
		if(l <= 0)
			l += (t[0x6000C/4]>>16 & 0x1FFF) + 1;	/* VTOTAL_x */
		return l;
	}
	return -1;
}

static void
igfxcurenable(VGAscr* scr)
{
	int i;

	igfxenable(scr);
	lock(&curlock);
	curload(scr, &cursor);
	for(i=0; i<NPIPE; i++){
		curorg[i] = igfxplaneorg(scr, i);
		cursz[i] = igfxpipesize(scr, i);
		curon[i] = -1;
	}
	curup = 1;
	curmove(scr, ZP);
	unlock(&curlock);
}

static void
igfxcurload(VGAscr* scr, Cursor* curs)
{
	lock(&curlock);
	curload(scr, curs);
	unlock(&curlock);
}

/* also without drawlock: a move that comes after the cursor is off does nothing */
static int
igfxcurmove(VGAscr* scr, Point p)
{
	lock(&curlock);
	if(curup)
		curmove(scr, p);
	unlock(&curlock);
	return 0;
}

static void
igfxcurdisable(VGAscr* scr)
{
	u32int *r;
	int i;

	lock(&curlock);
	curup = 0;
	for(i=0; i<NPIPE; i++){
		if((r = igfxcurregs(scr, i)) != nil){
			r[CURCTL] &= ~(1<<5 | 7);
			r[CURBASE] = 0;
		}
	}
	unlock(&curlock);
}

VGAcur vgaigfxcur = {
	"igfxhwgc",
	igfxcurenable,
	igfxcurdisable,
	igfxcurload,
	igfxcurmove,
	1,	/* curlock covers it, not drawlock */
};

/*
 * Test: a square of colour on the screen itself, by plain writes that
 * take no lock, so that a photo of a frozen screen tells how far each
 * processor came.
 */
void
hangpaint(int n, u32int c)
{
	VGAscr *scr;
	u32int *p;
	int x, y;

	scr = &vgascreen[0];
	if(scr->mmio == nil || scr->vaddr == nil || scr->bpp != 4 || n > 16)
		return;
	for(y = 0; y < 12; y++){
		p = (u32int*)((uchar*)scr->vaddr + (scr->height-16+y)*scr->pitch) + 16*(n+1);
		for(x = 0; x < 12; x++)
			p[x] = c;
	}
	coherence();
}
