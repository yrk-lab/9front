/*
 * Booting a PC firmware image (such as SeaBIOS) instead of a kernel,
 * and the QEMU style firmware configuration device (fw_cfg) that
 * passes files such as the memory map and option ROMs to it.
 */
#include <u.h>
#include <libc.h>
#include <thread.h>
#include "dat.h"
#include "fns.h"

char *biosfile;
static vlong biossize;
static Region *biosreg;

enum {
	BIOSMAX = 256*1024,
	BIOSLOW = 128*1024,	/* part also visible below 1 MB */
};

/* called before the guest memory is allocated */
void
biosregions(void)
{
	Dir *d;

	d = dirstat(biosfile);
	if(d == nil)
		sysfatal("bios: %r");
	biossize = d->length;
	free(d);
	if(biossize <= 0 || biossize > BIOSMAX || biossize % BY2PG != 0)
		sysfatal("bios: %s: size %lld not a multiple of %d up to %d", biosfile, biossize, BY2PG, BIOSMAX);
	/* the whole image is also at the top of the 32-bit address space */
	if(sizeof(uintptr) > 4)
		biosreg = mkregion(0x100000000ULL - biossize, 0x100000000ULL, REGALLOC|REGRX);
}

/* rset keeps the register name, so the names must stay */
static char *segreg[][4] = {
	{"cs", "csbase", "cslimit", "csperm"},
	{"ds", "dsbase", "dslimit", "dsperm"},
	{"es", "esbase", "eslimit", "esperm"},
	{"fs", "fsbase", "fslimit", "fsperm"},
	{"gs", "gsbase", "gslimit", "gsperm"},
	{"ss", "ssbase", "sslimit", "ssperm"},
};

static void
realseg(int s, u16int sel, int perm)
{
	rset(segreg[s][0], sel);
	rset(segreg[s][1], sel << 4);
	rset(segreg[s][2], 0xffff);
	rset(segreg[s][3], perm);
}

static void fwcfge820(void);

void
loadbios(void)
{
	uchar *img, *p;
	vlong low;
	int fd, i;

	img = emalloc(biossize);
	fd = open(biosfile, OREAD);
	if(fd < 0)
		sysfatal("bios: %r");
	if(readn(fd, img, biossize) != biossize)
		sysfatal("bios: short read: %r");
	close(fd);
	if(biosreg != nil)
		memmove(biosreg->v, img, biossize);
	low = biossize < BIOSLOW ? biossize : BIOSLOW;
	p = gptr(0x100000 - low, low);
	if(p == nil)
		sysfatal("bios: no memory below 1 MB");
	memmove(p, img + biossize - low, low);
	free(img);

	/* processor state after reset: real mode, at f000:fff0 */
	rset("cr0real", 0);
	rset("efer", 0);
	realseg(0, 0xf000, 0x9b);
	for(i = 1; i < nelem(segreg); i++)
		realseg(i, 0, 0x93);
	rset("gdtrbase", 0);
	rset("gdtrlimit", 0xffff);
	rset("idtrbase", 0);
	rset("idtrlimit", 0x3ff);
	rset(RPC, 0xfff0);
	rset(RSP, 0);
	rset(RFLAGS, 2);
	rset(RDX, 0x600);

	fwcfge820();
	acpiinit();
}

/*
 * Host bridge looking like the one of QEMU's i440FX machine, so that
 * SeaBIOS uses its QEMU code paths.  The shadow RAM controls (PAM,
 * 0x59-0x5f) are kept but have no effect: RAM below 1 MB is always
 * readable and writable.  After reset they read as zero, so SeaBIOS
 * copies itself from the image at the top of 4 GB.
 */
static u8int pam[8];

static int
pamread(PCIDev *, u8int addr, u32int *val)
{
	if(addr != 0x58 && addr != 0x5c)
		return 0;
	*val = GET32(pam, addr - 0x58);
	return 1;
}

static int
pamwrite(PCIDev *, u8int addr, u32int val, u32int mask)
{
	u32int v;

	if(addr != 0x58 && addr != 0x5c)
		return 0;
	v = GET32(pam, addr - 0x58);
	PUT32(pam, addr - 0x58, v & ~mask | val & mask);
	return 1;
}

/*
 * The device specific registers of the PIIX3 functions (0x40-0xff),
 * kept so that what is written reads back.  SeaBIOS sets IDETIM
 * (0x40, 0x42; bit 15 is IDE decode enable) and the PIRQ routing
 * (0x60-0x63; bit 7 set is routing disabled) and an operating system
 * reads them back: Windows XP's PIIX IDE driver reads IDETIM to see
 * whether a channel is enabled.  Without storage they all read zero:
 * both channels off, PIRQs routed to irq 0.  The reset values are
 * those of QEMU's PIIX3.
 */
static u8int piixisacfg[256], piixidecfg[256];

static int
piixcfgread(PCIDev *d, u8int addr, u32int *val)
{
	u8int *r;

	if(addr < 0x40)
		return 0;
	r = (d->bdf & 0x700) == 0 ? piixisacfg : piixidecfg;
	*val = GET32(r, addr & 0xfc);
	return 1;
}

static int
piixcfgwrite(PCIDev *d, u8int addr, u32int val, u32int mask)
{
	u8int *r;
	u32int v;

	if(addr < 0x40)
		return 0;
	r = (d->bdf & 0x700) == 0 ? piixisacfg : piixidecfg;
	v = GET32(r, addr & 0xfc);
	PUT32(r, addr & 0xfc, v & ~mask | val & mask);
	if(r == piixisacfg && (addr & 0xfc) == 0x60)
		pciirqupdate();
	return 1;
}

/* the irq PIRQ link n (A-D) is routed to; 0 is none */
int
piixirq(int n)
{
	u8int r;

	r = piixisacfg[0x60 + (n & 3)];
	return (r & 0x80) != 0 ? 0 : r & 15;
}

void
bioshostbridge(void)
{
	PCIDev *d;

	d = mkpcidev(BDF(0,0,0), 0x12378086, 0x06000002, 0);
	d->subid = 0x11001af4;
	d->cfgread = pamread;
	d->cfgwrite = pamwrite;
	/*
	 * PIIX3 ISA bridge and IDE function, so that firmware and
	 * operating systems find the IDE controller on PCI.
	 * The IDE function is in legacy mode (ports 0x1f0/0x170,
	 * irq 14/15) with bus master dma.
	 */
	memset(piixisacfg + 0x60, 0x80, 4);	/* PIRQRC A-D: routing disabled */
	piixisacfg[0x69] = 0x02;	/* TOM: top of memory 1 MB */
	piixisacfg[0x70] = 0x80;	/* MBIRQ0: disabled */
	piixisacfg[0x76] = 0x0c;	/* MBDMA0, 1: disabled */
	piixisacfg[0x77] = 0x0c;
	piixisacfg[0x78] = 0x02;	/* PCSC */
	piixisacfg[0xa0] = 0x08;	/* SMICNTL */
	piixisacfg[0xa8] = 0x0f;	/* SMIREQ */
	d = mkpcidev(BDF(0,1,0), 0x70008086, 0x06010000, 0);
	d->cfgread = piixcfgread;
	d->cfgwrite = piixcfgwrite;
	d = mkpcidev(BDF(0,1,1), 0x70108086, 0x01018000, 0);
	d->cfgread = piixcfgread;
	d->cfgwrite = piixcfgwrite;
	mkpcibar(d, 1, 0, 16, idebmio, nil);
	/* the bus master registers are bar 4 */
	d->bar[4] = d->bar[0];
	d->bar[4].busnext = d->bar[4].busprev = &d->bar[4];
	memset(&d->bar[0], 0, sizeof(PCIBar));
	d->bar[0].d = d;
	d->bar[0].busnext = d->bar[0].busprev = &d->bar[0];
}

/*
 * fw_cfg, the traditional I/O port interface:
 * 0x510 selects an item (16 bit), 0x511 reads its bytes in order.
 */
typedef struct FWItem FWItem;
struct FWItem {
	char name[56];
	uchar *data;
	u32int size;
};

enum {
	FWSIG = 0x00,
	FWID = 0x01,
	FWNBCPUS = 0x05,
	FWMAXCPUS = 0x0f,
	FWDIR = 0x19,
	FWFILE0 = 0x20,
	FWFILEMAX = 64,
};

static FWItem fwfile[FWFILEMAX];
static int nfwfile;
static uchar *fwdir;
static u32int fwdirsz;
static u16int fwsel;
static uchar *fwdata;
static u32int fwsize, fwoff;

void
fwcfgadd(char *name, uchar *data, u32int size)
{
	FWItem *f;

	if(nfwfile >= FWFILEMAX)
		sysfatal("fw_cfg: too many files");
	if(strlen(name) >= sizeof(f->name))
		sysfatal("fw_cfg: name too long: %s", name);
	f = &fwfile[nfwfile++];
	strcpy(f->name, name);
	f->data = data;
	f->size = size;
	free(fwdir);
	fwdir = nil;
}

/* -f name=file */
void
fwcfgfile(char *arg)
{
	char *name, *fn;
	uchar *data;
	vlong size;
	Dir *d;
	int fd;

	name = strdup(arg);
	fn = strchr(name, '=');
	if(fn == nil)
		sysfatal("fw_cfg: %s: want name=file", arg);
	*fn++ = 0;
	fd = open(fn, OREAD);
	if(fd < 0)
		sysfatal("fw_cfg: %r");
	d = dirfstat(fd);
	if(d == nil)
		sysfatal("fw_cfg: %r");
	size = d->length;
	free(d);
	if(size > 64*1024*1024)
		sysfatal("fw_cfg: %s: too large", fn);
	data = emalloc(size + 1);
	if(readn(fd, data, size) != size)
		sysfatal("fw_cfg: %s: short read: %r", fn);
	close(fd);
	fwcfgadd(name, data, size);
}

/* RAM layout for the firmware, from the regions reported as free */
static void
fwcfge820(void)
{
	Region *r;
	uchar *e, *p;
	int n;

	n = 0;
	for(r = mmap; r != nil; r = r->next)
		if((r->type & 0xf00) == REGFREE)
			n++;
	e = emalloc(n * 20);
	p = e;
	for(r = mmap; r != nil; r = r->next){
		if((r->type & 0xf00) != REGFREE)
			continue;
		PUT64(p, 0, r->start);
		PUT64(p, 8, r->end - r->start);
		PUT32(p, 16, 1);
		p += 20;
	}
	fwcfgadd("etc/e820", e, n * 20);
}

static void
mkfwdir(void)
{
	FWItem *f;
	uchar *p;
	int i;

	fwdirsz = 4 + 64 * nfwfile;
	fwdir = emalloc(fwdirsz);
	p = fwdir;
	p[0] = nfwfile >> 24;
	p[1] = nfwfile >> 16;
	p[2] = nfwfile >> 8;
	p[3] = nfwfile;
	p += 4;
	for(i = 0; i < nfwfile; i++){
		f = &fwfile[i];
		p[0] = f->size >> 24;
		p[1] = f->size >> 16;
		p[2] = f->size >> 8;
		p[3] = f->size;
		p[4] = FWFILE0 + i >> 8;
		p[5] = FWFILE0 + i;
		strcpy((char*)p + 8, f->name);
		p += 64;
	}
}

static void
fwselect(u16int sel)
{
	static uchar sig[4] = {'Q', 'E', 'M', 'U'};
	static uchar id[4] = {1, 0, 0, 0};	/* traditional interface only */
	static uchar ncpus[2] = {1, 0};

	fwsel = sel;
	fwoff = 0;
	fwdata = nil;
	fwsize = 0;
	switch(sel){
	case FWSIG: fwdata = sig; fwsize = sizeof(sig); return;
	case FWID: fwdata = id; fwsize = sizeof(id); return;
	case FWNBCPUS:
	case FWMAXCPUS: fwdata = ncpus; fwsize = sizeof(ncpus); return;
	case FWDIR:
		if(fwdir == nil)
			mkfwdir();
		fwdata = fwdir;
		fwsize = fwdirsz;
		return;
	}
	if(sel >= FWFILE0 && sel < FWFILE0 + nfwfile){
		fwdata = fwfile[sel - FWFILE0].data;
		fwsize = fwfile[sel - FWFILE0].size;
	}
}

u32int
fwcfgio(int isin, u16int port, u32int val, int sz, void *)
{
	u32int v;
	int i;

	switch(isin << 16 | port){
	case 0x510:
		fwselect(val);
		return 0;
	case 0x10510:
		return fwsel;
	case 0x10511:
		v = 0;
		for(i = 0; i < sz; i++)
			if(fwoff < fwsize)
				v |= fwdata[fwoff++] << 8 * i;
		return v;
	}
	return iowhine(isin, port, val, sz, "fw_cfg");
}
