#include <u.h>
#include <libc.h>
#include <thread.h>
#include "dat.h"
#include "fns.h"

/*
 * ACPI for firmware boots (-b).  The tables reach the firmware the way
 * QEMU hands them to SeaBIOS: fw_cfg files etc/acpi/tables and
 * etc/acpi/rsdp plus a linker script, etc/table-loader, that says where
 * to put them and which pointers and checksums to patch.  The MADT
 * describes the local APIC and the IOAPIC of apic.c; the 8259s are there
 * too (PCAT_COMPAT), for guests that keep to them.
 *
 * The fixed hardware is a PIIX4-like power management block at 0xb000:
 * PM1 event and control registers and the PM timer.  Entering S5
 * (soft off) ends vmx.
 */

extern uchar dsdtaml[];
extern int dsdtamllen;

enum {
	PMBASE = 0xb000,
	PM1STS = 0,
	PM1EN = 2,
	PM1CNT = 4,
	PMTMR = 8,
	SCIIRQ = 9,

	/* linker script */
	LDALLOC = 1,
	LDPOINTER = 2,
	LDCHECKSUM = 3,
	ZONEHIGH = 1,
	ZONEFSEG = 2,
	LDENTRY = 128,
	LDNAME = 56,

	FADTLEN = 116,
	FACSLEN = 64,
	MADTLEN = 44 + 8 + 12 + 10 + 10 + 6,
	RSDTLEN = 36 + 2*4,
	RSDPLEN = 20,
};

static char tablesfile[] = "etc/acpi/tables";
static char rsdpfile[] = "etc/acpi/rsdp";

static u16int pm1sts, pm1en, pm1cnt = 1;	/* SCI_EN: always in ACPI mode */

static uchar *loader;
static int nloader;

static uchar *
ldentry(u32int cmd)
{
	uchar *p;

	loader = realloc(loader, (nloader + 1) * LDENTRY);
	if(loader == nil)
		sysfatal("acpi: %r");
	p = loader + nloader++ * LDENTRY;
	memset(p, 0, LDENTRY);
	PUT32(p, 0, cmd);
	return p;
}

static void
ldalloc(char *file, u32int align, int zone)
{
	uchar *p;

	p = ldentry(LDALLOC);
	strncpy((char*)p + 4, file, LDNAME);
	PUT32(p, 4 + LDNAME, align);
	p[4 + LDNAME + 4] = zone;
}

/* the 4-byte field at dst:off holds an offset into src; add src's address */
static void
ldpointer(char *dst, char *src, u32int off)
{
	uchar *p;

	p = ldentry(LDPOINTER);
	strncpy((char*)p + 4, dst, LDNAME);
	strncpy((char*)p + 4 + LDNAME, src, LDNAME);
	PUT32(p, 4 + 2*LDNAME, off);
	p[4 + 2*LDNAME + 4] = 4;
}

static void
ldchecksum(char *file, u32int off, u32int start, u32int len)
{
	uchar *p;

	p = ldentry(LDCHECKSUM);
	strncpy((char*)p + 4, file, LDNAME);
	PUT32(p, 4 + LDNAME, off);
	PUT32(p, 4 + LDNAME + 4, start);
	PUT32(p, 4 + LDNAME + 8, len);
}

static void
header(uchar *p, char *sig, u32int len, int rev)
{
	memmove(p, sig, 4);
	PUT32(p, 4, len);
	p[8] = rev;
	p[9] = 0;	/* checksum: patched by the firmware */
	memmove(p + 10, "9FRONT", 6);
	memmove(p + 16, "VMX     ", 8);
	PUT32(p, 24, 1);
	memmove(p + 28, "9VMX", 4);
	PUT32(p, 32, 1);
}

void
acpiinit(void)
{
	uchar *t, *p, *rsdp;
	u32int facs, dsdt, fadt, madt, rsdt, len;

	facs = 0;
	dsdt = facs + FACSLEN;
	fadt = dsdt + (dsdtamllen + 3 & ~3);
	madt = fadt + FADTLEN;
	rsdt = madt + (MADTLEN + 3 & ~3);
	len = rsdt + RSDTLEN;
	t = emalloc(len);
	memset(t, 0, len);

	/* FACS: no checksum, 64-byte aligned (the file is) */
	p = t + facs;
	memmove(p, "FACS", 4);
	PUT32(p, 4, FACSLEN);

	memmove(t + dsdt, dsdtaml, dsdtamllen);

	/* FADT, revision 1 */
	p = t + fadt;
	header(p, "FACP", FADTLEN, 1);
	PUT32(p, 36, facs);	/* FIRMWARE_CTRL */
	PUT32(p, 40, dsdt);	/* DSDT */
	p[44] = 0;	/* INT_MODEL: 8259s */
	PUT16(p, 46, SCIIRQ);
	PUT32(p, 48, 0);	/* SMI_CMD: none, always in ACPI mode */
	PUT32(p, 56, PMBASE + PM1STS);	/* PM1a_EVT_BLK */
	PUT32(p, 64, PMBASE + PM1CNT);	/* PM1a_CNT_BLK */
	PUT32(p, 76, PMBASE + PMTMR);	/* PM_TMR_BLK */
	p[88] = 4;	/* PM1_EVT_LEN */
	p[89] = 2;	/* PM1_CNT_LEN */
	p[91] = 4;	/* PM_TMR_LEN */
	PUT16(p, 96, 0xfff);	/* P_LVL2_LAT: no C2 */
	PUT16(p, 98, 0xfff);	/* P_LVL3_LAT: no C3 */
	p[108] = 0x32;	/* CENTURY in the RTC */
	/* WBINVD, PROC_C1, PWR_BUTTON (a control method device), no SLP_BUTTON, TMR_VAL_EXT */
	PUT32(p, 112, 1<<0 | 1<<2 | 1<<4 | 1<<5 | 1<<8);

	/* MADT */
	p = t + madt;
	header(p, "APIC", MADTLEN, 1);
	PUT32(p, 36, 0xfee00000);	/* local APIC address */
	PUT32(p, 40, 1);	/* PCAT_COMPAT: there are 8259s */
	p += 44;
	p[0] = 0; p[1] = 8;	/* processor local APIC */
	p[2] = 0;	/* ACPI processor id */
	p[3] = 0;	/* APIC id */
	PUT32(p, 4, 1);	/* enabled */
	p += 8;
	p[0] = 1; p[1] = 12;	/* IOAPIC */
	p[2] = 1;	/* id */
	PUT32(p, 4, 0xfec00000);
	PUT32(p, 8, 0);	/* first GSI */
	p += 12;
	p[0] = 2; p[1] = 10;	/* interrupt source override */
	p[2] = 0;	/* ISA */
	p[3] = 0;	/* IRQ0, the PIT, */
	PUT32(p, 4, 2);	/* is on pin 2 */
	PUT16(p, 8, 0);	/* conforming */
	p += 10;
	p[0] = 2; p[1] = 10;
	p[2] = 0;
	p[3] = SCIIRQ;
	PUT32(p, 4, SCIIRQ);
	PUT16(p, 8, 0xd);	/* level, active high: nothing drives the line, so it idles low */
	p += 10;
	p[0] = 4; p[1] = 6;	/* local APIC NMI */
	p[2] = 0xff;	/* all processors */
	PUT16(p, 3, 0);	/* conforming */
	p[5] = 1;	/* LINT1 */

	p = t + rsdt;
	header(p, "RSDT", RSDTLEN, 1);
	PUT32(p, 36, fadt);
	PUT32(p, 40, madt);

	rsdp = emalloc(RSDPLEN);
	memset(rsdp, 0, RSDPLEN);
	memmove(rsdp, "RSD PTR ", 8);
	memmove(rsdp + 9, "9FRONT", 6);
	rsdp[15] = 0;	/* ACPI 1.0 */
	PUT32(rsdp, 16, rsdt);

	ldalloc(tablesfile, 64, ZONEHIGH);
	ldalloc(rsdpfile, 16, ZONEFSEG);
	ldpointer(tablesfile, tablesfile, fadt + 36);
	ldpointer(tablesfile, tablesfile, fadt + 40);
	ldchecksum(tablesfile, fadt + 9, fadt, FADTLEN);
	ldchecksum(tablesfile, madt + 9, madt, MADTLEN);
	ldpointer(tablesfile, tablesfile, rsdt + 36);
	ldpointer(tablesfile, tablesfile, rsdt + 40);
	ldchecksum(tablesfile, rsdt + 9, rsdt, RSDTLEN);
	ldpointer(rsdpfile, tablesfile, 16);
	ldchecksum(rsdpfile, 8, 0, RSDPLEN);

	fwcfgadd(tablesfile, t, len);
	fwcfgadd(rsdpfile, rsdp, RSDPLEN);
	fwcfgadd("etc/table-loader", loader, nloader * LDENTRY);
}

/* the PM timer: 3.579545 MHz, 32 bits */
static u32int
pmtimer(void)
{
	uvlong ns;

	ns = nanosec();
	return ns / 1000000000 * 3579545 + ns % 1000000000 * 3579545 / 1000000000;
}

u32int
pmio(int isin, u16int port, u32int val, int sz, void *)
{
	int off;

	if(biosfile == nil)
		return iowhine(isin, port, val, sz, "acpi pm");
	off = port - PMBASE;
	if(isin)
		switch(off){
		case PM1STS: return sz == 4 ? pm1sts | pm1en << 16 : pm1sts;
		case PM1EN: return pm1en;
		case PM1CNT: return pm1cnt;
		case PMTMR: return pmtimer();
		default: return 0;
		}
	switch(off){
	case PM1STS:
		pm1sts &= ~val;	/* write 1 to clear */
		if(sz == 4)
			pm1en = val >> 16;
		return 0;
	case PM1EN:
		pm1en = val;
		return 0;
	case PM1CNT:
		pm1cnt = val & ~(1<<13) | 1;
		if((val & 1<<13) != 0 && (val >> 10 & 7) == 0){
			/* SLP_EN with SLP_TYP 0: S5, as _S5 in dsdt.asl says */
			vmerror("acpi: power off");
			threadexitsall(nil);
		}
		return 0;
	}
	return 0;
}
