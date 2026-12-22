#include <u.h>
#include <libc.h>
#include <thread.h>
#include "dat.h"
#include "fns.h"

/*
 * A local APIC and an IOAPIC for the one virtual cpu.
 *
 * The local APIC sits at 0xfee00000, the IOAPIC at 0xfec00000; both are
 * regions without memory behind them, so every access traps and comes
 * here through x86access.  While the local APIC is enabled (APIC base
 * MSR bit 11) the 8259s reach the cpu only through LINT0 in ExtINT
 * mode, and not at all while it is software-disabled (SVR bit 8 clear),
 * as on real hardware; it starts in virtual wire mode (enabled, LINT0
 * ExtINT, LINT1 NMI), as a BIOS leaves it.  With the APIC disabled in
 * the MSR the 8259s are wired straight to the cpu.
 *
 * IOAPIC pins follow the ISA IRQ numbers, except that IRQ0 (the PIT)
 * is on pin 2, as the MADT's interrupt source override says.  The lines
 * are electrical levels, as irqline gets them (PCI lines are active
 * low), so the redirection entry's polarity decides what asserted is.
 *
 * Only fixed delivery to this cpu is done; INIT, SIPI and NMI are
 * ignored, and the timer has no TSC-deadline mode.
 */

enum {
	LAPICBASE = 0xfee00000,
	IOAPICBASE = 0xfec00000,
	NPIN = 24,

	/* local APIC registers */
	LID = 0x20,
	LVER = 0x30,
	LTPR = 0x80,
	LAPR = 0x90,
	LPPR = 0xa0,
	LEOI = 0xb0,
	LRRD = 0xc0,
	LLDR = 0xd0,
	LDFR = 0xe0,
	LSVR = 0xf0,
	LISR = 0x100,
	LTMR = 0x180,
	LIRR = 0x200,
	LESR = 0x280,
	LCMCI = 0x2f0,
	LICRLO = 0x300,
	LICRHI = 0x310,
	LTIMER = 0x320,
	LTHERM = 0x330,
	LPERF = 0x340,
	LLINT0 = 0x350,
	LLINT1 = 0x360,
	LERROR = 0x370,
	LTICR = 0x380,
	LTCCR = 0x390,
	LTDCR = 0x3e0,

	LVTMASK = 1<<16,
	LVTLEVEL = 1<<15,
	LVTPERIODIC = 1<<17,

	SVRENABLE = 1<<8,

	/* the timer counts the bus clock, this many ns a tick */
	BUSNS = 10,

	/* IOAPIC redirection entries */
	RMASK = 1<<16,
	RLEVEL = 1<<15,
	RREMOTE = 1<<14,
	RLOW = 1<<13,
};

typedef struct Lapic Lapic;
struct Lapic {
	uvlong base;	/* IA32_APIC_BASE */
	u32int id, tpr, ldr, dfr, svr, esr;
	u32int icrlo, icrhi;
	u32int lvt[7];	/* cmci timer therm perf lint0 lint1 error */
	u32int ticr, tdcr;
	u32int isr[8], irr[8], tmr[8];
	u32int posted[8];	/* given to the cpu since the last ack */
	u32int again[8];	/* came once more after that */
	vlong tstart;	/* when the count was loaded */
	vlong tnext;	/* next expiry, or -1 */
};
static Lapic lapic;

typedef struct Ioapic Ioapic;
struct Ioapic {
	u32int sel;
	u32int id;
	u32int lo[NPIN], hi[NPIN];
	u32int lines;	/* electrical level of each pin */
};
static Ioapic ioapic;

/*
 * Hyper-V's assist word: bit 0 set says that the guest need not tell the
 * end of the interrupt, clearing the bit will do.  We set it before the
 * cpu gets the interrupt, as the guest may be done with it before we hear
 * that it was taken.
 */
static u32int *assist;
static int assisted;	/* the bit was set, and what became of it is not known yet */
static int assistend = -1;	/* this vector is over, though we have not heard that it was taken */
enum { ANO, AOFFER, AACK };

static void isrdone(void);
static void bitset(u32int*, int, int);

static int picout, picvec;	/* what the 8259s present */
static int irqsrc;	/* who gave irqactive: 0 nobody, 1 the 8259s, 2 the local APIC */

/*
 * See whether the guest has ended the interrupt by the assist word, and if
 * not, take the bit back: it has to tell, as something waits for the end.
 */
static void
unassist(void)
{
	u32int w;
	int a;

	a = assisted;
	if(a == ANO)
		return;
	assisted = ANO;
	do{
		w = *assist;
		if((w & 1) == 0){
			if(a == AACK)
				isrdone();
			else{
				/* the same vector may come again before the ack */
				assistend = irqactive;
				bitset(lapic.irr, irqactive, 0);
				irqactive = -1;
				irqsrc = 0;
			}
			return;
		}
	}while(!acasl((Along*)assist, w, w & ~1));
}

enum { LVTCMCI, LVTTIMER, LVTTHERM, LVTPERF, LVTLINT0, LVTLINT1, LVTERROR };

static int
lapicon(void)
{
	return (lapic.base & 1<<11) != 0 && (lapic.svr & SVRENABLE) != 0;
}

static int
bitget(u32int *a, int v)
{
	return a[v >> 5] >> (v & 31) & 1;
}

static void
bitset(u32int *a, int v, int on)
{
	if(on)
		a[v >> 5] |= 1 << (v & 31);
	else
		a[v >> 5] &= ~(1 << (v & 31));
}

/* highest set vector in a 256-bit array, or -1 */
static int
bithigh(u32int *a)
{
	int i, j;

	for(i = 7; i >= 0; i--)
		if(a[i] != 0)
			for(j = 31; j >= 0; j--)
				if((a[i] >> j & 1) != 0)
					return i * 32 + j;
	return -1;
}

static u32int
lapicppr(void)
{
	int isrv;

	isrv = bithigh(lapic.isr);
	if(isrv < 0)
		isrv = 0;
	if((lapic.tpr & 0xf0) >= (isrv & 0xf0))
		return lapic.tpr & 0xff;
	return isrv & 0xf0;
}

/* the vector the local APIC would deliver now, or -1 */
static int
lapicbest(void)
{
	int v;

	v = bithigh(lapic.irr);
	if(v < 0 || (v & 0xf0) <= (lapicppr() & 0xf0))
		return -1;
	return v;
}

/* set the assist bit for vector v, about to be posted, if nothing will wait for its end */
static void
offerassist(int v)
{
	u32int w;
	int i;

	if(assist == nil || assisted != ANO || bitget(lapic.tmr, v) || bitget(lapic.again, v)
	|| hypervautoeoi(v) || bithigh(lapic.isr) >= 0)
		return;
	for(i = 0; i < nelem(lapic.irr); i++)
		if((lapic.irr[i] & ~(i == v >> 5 ? 1 << (v & 31) : 0)) != 0)
			return;
	assisted = AOFFER;
	do
		w = *assist;
	while(!acasl((Along*)assist, w, w | 1));
}

/*
 * Decide what the cpu sees: the local APIC's best vector, else the
 * 8259s' (straight, or through LINT0 in ExtINT mode).
 */
void
intrupdate(void)
{
	int v, src;
	u32int l0;

	v = -1;
	src = 0;
	if((lapic.base & 1<<11) != 0){
		/*
		 * A software-disabled local APIC has its LVTs masked,
		 * so then the 8259s do not reach the cpu at all.
		 */
		if(lapicon()){
			v = lapicbest();
			if(v >= 0)
				src = 2;
			else{
				l0 = lapic.lvt[LVTLINT0];
				if(picout && (l0 & LVTMASK) == 0 && (l0 >> 8 & 7) == 7){
					v = picvec;
					src = 1;
				}
			}
		}
	}else if(picout){
		v = picvec;
		src = 1;
	}
	if(v >= 0 && (irqactive != v || irqsrc != src)){
		if(assisted == AOFFER)
			unassist();
		if(src == 2)
			offerassist(v);
		if(ctl("irq %d", v) < 0)
			sysfatal("ctl: %r");
		if(state == VMHALT)
			state = VMRUNNING;
		irqactive = v;
		irqsrc = src;
		if(src == 2)
			bitset(lapic.posted, v, 1);
	}else if(v < 0 && irqactive >= 0){
		if(assisted == AOFFER)
			unassist();
		if(ctl("irq") < 0)
			sysfatal("ctl: %r");
		irqactive = -1;
		irqsrc = 0;
	}
}

/* the 8259s' output changed */
void
picoutput(int on, int vec)
{
	picout = on;
	picvec = vec;
	intrupdate();
}

/* the cpu took vector n: from the local APIC, or else the 8259s' business */
int
apicack(int n)
{
	if(n >= 0 && n == assistend){
		assistend = -1;
		return 1;
	}
	if(irqsrc != 2)
		return 0;
	irqactive = -1;
	irqsrc = 0;
	if(n >= 0 && n < 256 && bitget(lapic.irr, n)){
		bitset(lapic.irr, n, bitget(lapic.again, n));
		bitset(lapic.again, n, 0);
		bitset(lapic.posted, n, 0);
		if(!hypervautoeoi(n))
			bitset(lapic.isr, n, 1);
		if(assisted == AOFFER)
			assisted = AACK;
	}
	intrupdate();
	return 1;
}

static void
lapicaccept(int v, int level)
{
	unassist();
	if(v < 16){
		lapic.esr |= 1<<6;	/* received illegal vector */
		return;
	}
	/*
	 * The cpu may have taken the last one already, and the guest handled
	 * it, without our having heard: then this one is not the same.  One
	 * too many does no harm, one too few can leave the guest halted.
	 */
	if(bitget(lapic.irr, v) && bitget(lapic.posted, v))
		bitset(lapic.again, v, 1);
	bitset(lapic.irr, v, 1);
	bitset(lapic.tmr, v, level);
	intrupdate();
}

/* IOAPIC */

static int
pinasserted(int p)
{
	int l;

	l = ioapic.lines >> p & 1;
	if((ioapic.lo[p] & RLOW) != 0)
		l ^= 1;
	return l;
}

static void
pindeliver(int p)
{
	u32int lo;

	lo = ioapic.lo[p];
	switch(lo >> 8 & 7){
	case 0: case 1:	/* fixed, lowest priority: there is one cpu */
		break;
	default:
		vmdebug("ioapic: pin %d: delivery mode %d ignored", p, lo >> 8 & 7);
		return;
	}
	if((lo & RLEVEL) != 0)
		ioapic.lo[p] |= RREMOTE;
	lapicaccept(lo & 0xff, (lo & RLEVEL) != 0);
}

/* a level pin that is asserted, unmasked and not in service goes (again) */
static void
pincheck(int p)
{
	u32int lo;

	lo = ioapic.lo[p];
	if((lo & (RMASK|RLEVEL|RREMOTE)) == RLEVEL && pinasserted(p))
		pindeliver(p);
}

static void
pinset(int p, int s)
{
	u32int m;
	int was;

	m = 1<<p;
	was = pinasserted(p);
	switch(s){
	case 1: ioapic.lines |= m; break;
	case 0: ioapic.lines &= ~m; break;
	case IRQLTOGGLE: ioapic.lines ^= m; break;
	case IRQLLOHI:
		/* a pulse: an edge whatever the level was */
		ioapic.lines |= m;
		was = 0;
		break;
	}
	if((ioapic.lo[p] & RMASK) != 0)
		return;
	if((ioapic.lo[p] & RLEVEL) != 0)
		pincheck(p);
	else if(!was && pinasserted(p))
		pindeliver(p);
}

/* an ISA IRQ line (or a PCI line routed to one) changed */
void
ioapicirq(int irq, int s)
{
	if(irq < 0 || irq >= 16)
		return;
	pinset(irq == 0 ? 2 : irq, s);
}

static void
ioapiceoi(int v)
{
	int p;

	for(p = 0; p < NPIN; p++)
		if((ioapic.lo[p] & 0xff) == v && (ioapic.lo[p] & RREMOTE) != 0){
			ioapic.lo[p] &= ~RREMOTE;
			pincheck(p);
		}
}

static u32int
ioapicreg(int wr, u32int val)
{
	int r, p;

	r = ioapic.sel & 0xff;
	switch(r){
	case 0:
		if(wr)
			ioapic.id = val & 0x0f000000;
		return ioapic.id;
	case 1:
		return (NPIN - 1) << 16 | 0x11;
	case 2:
		return ioapic.id;
	}
	if(r < 0x10 || r >= 0x10 + 2*NPIN){
		vmdebug("ioapic: register %#ux", r);
		return 0;
	}
	p = (r - 0x10) / 2;
	if((r & 1) != 0){
		if(wr)
			ioapic.hi[p] = val & 0xff000000;
		return ioapic.hi[p];
	}
	if(wr){
		/* delivery status and remote irr are read only */
		ioapic.lo[p] = ioapic.lo[p] & RREMOTE | val & ~(RREMOTE|1<<12);
		if((ioapic.lo[p] & RLEVEL) == 0)
			ioapic.lo[p] &= ~RREMOTE;
		pincheck(p);
	}
	return ioapic.lo[p];
}

static int
ioapicmmio(uintptr pa, void *val, int sz, int wr)
{
	u32int off, v;
	uvlong *vp;

	vp = val;
	off = pa - IOAPICBASE;
	if(sz != 4 || (off & 3) != 0){
		/* byte accesses to the select register happen */
		if(off == 0 && wr){
			ioapic.sel = (u8int)*vp;
			return 0;
		}
		vmdebug("ioapic: %d-byte access at %#ux", sz, off);
		if(!wr)
			*vp = 0;
		return 0;
	}
	switch(off){
	case 0x00:
		if(wr)
			ioapic.sel = *vp;
		else
			*vp = ioapic.sel;
		break;
	case 0x10:
		v = ioapicreg(wr, *vp);
		if(!wr)
			*vp = v;
		break;
	case 0x40:	/* EOI register, version 0x20 and up; harmless here */
		if(wr)
			ioapiceoi(*vp & 0xff);
		else
			*vp = 0;
		break;
	default:
		if(!wr)
			*vp = 0;
	}
	return 0;
}

/* local APIC timer */

static vlong
tperiod(void)
{
	static int div[8] = {2, 4, 8, 16, 1, 1, 1, 1};
	int d;

	d = (lapic.tdcr & 3) | (lapic.tdcr >> 1 & 4);
	if(d == 7)
		return BUSNS;
	return (vlong)BUSNS * (d < 4 ? div[d] : 32 << (d - 4));
}

static u32int
tcount(void)
{
	vlong el, ticks, n;

	if(lapic.ticr == 0 || lapic.tstart < 0)
		return 0;
	el = nanosec() - lapic.tstart;
	if(el < 0)
		el = 0;
	ticks = el / tperiod();
	if((lapic.lvt[LVTTIMER] & LVTPERIODIC) != 0)
		n = lapic.ticr - ticks % lapic.ticr;
	else if(ticks >= lapic.ticr)
		n = 0;
	else
		n = lapic.ticr - ticks;
	return n;
}

static void
tload(void)
{
	if(lapic.ticr == 0){
		lapic.tstart = -1;
		lapic.tnext = -1;
		return;
	}
	lapic.tstart = nanosec();
	lapic.tnext = lapic.tstart + lapic.ticr * tperiod();
	settimer(lapic.tnext);
}

void
apicadvance(void)
{
	vlong now, per;
	u32int t;

	if(lapic.tnext < 0)
		return;
	now = nanosec();
	if(now < lapic.tnext){
		settimer(lapic.tnext);
		return;
	}
	t = lapic.lvt[LVTTIMER];
	if((t & LVTPERIODIC) != 0){
		per = lapic.ticr * tperiod();
		/* catch up without a storm: one interrupt for missed periods */
		lapic.tnext += per;
		if(lapic.tnext <= now)
			lapic.tnext = now + per - (now - lapic.tstart) % per;
		settimer(lapic.tnext);
	}else
		lapic.tnext = -1;
	if((t & LVTMASK) == 0 && lapicon())
		lapicaccept(t & 0xff, 0);
}

static void
isrdone(void)
{
	int v;

	v = bithigh(lapic.isr);
	if(v < 0)
		return;
	bitset(lapic.isr, v, 0);
	if(bitget(lapic.tmr, v)){
		bitset(lapic.tmr, v, 0);
		ioapiceoi(v);
	}
}

static void
lapiceoi(void)
{
	unassist();
	isrdone();
	intrupdate();
}

static void
lapicipi(void)
{
	u32int lo;
	int self;

	lo = lapic.icrlo;
	switch(lo >> 18 & 3){
	case 0:	/* destination field */
		if((lo & 1<<11) == 0)
			self = (lapic.icrhi >> 24) == (lapic.id >> 24) || (lapic.icrhi >> 24) == 0xff;
		else
			self = (lapic.icrhi >> 24 & lapic.ldr >> 24) != 0;
		break;
	case 1: case 2:	/* self, all including self */
		self = 1;
		break;
	default:	/* all excluding self: there are no others */
		self = 0;
	}
	if(!self)
		return;
	switch(lo >> 8 & 7){
	case 0: case 1:
		lapicaccept(lo & 0xff, 0);
		break;
	default:
		vmdebug("lapic: ipi delivery mode %d to self ignored", lo >> 8 & 7);
	}
}

static void
lapicreset(void)
{
	int i;

	memset(lapic.isr, 0, sizeof lapic.isr);
	memset(lapic.irr, 0, sizeof lapic.irr);
	memset(lapic.tmr, 0, sizeof lapic.tmr);
	memset(lapic.posted, 0, sizeof lapic.posted);
	memset(lapic.again, 0, sizeof lapic.again);
	lapic.id = 0;
	lapic.tpr = 0;
	lapic.ldr = 0;
	lapic.dfr = 0xffffffff;
	lapic.svr = 0xff;
	lapic.esr = 0;
	lapic.icrlo = lapic.icrhi = 0;
	for(i = 0; i < nelem(lapic.lvt); i++)
		lapic.lvt[i] = LVTMASK;
	lapic.ticr = 0;
	lapic.tdcr = 0;
	lapic.tstart = -1;
	lapic.tnext = -1;
}

static u32int
lapicread(u32int off)
{
	unassist();
	switch(off){
	case LID: return lapic.id;
	case LVER: return 6 << 16 | 0x14;	/* 7 LVT entries, integrated APIC */
	case LTPR: return lapic.tpr;
	case LAPR: return 0;
	case LPPR: return lapicppr();
	case LLDR: return lapic.ldr;
	case LDFR: return lapic.dfr;
	case LSVR: return lapic.svr;
	case LESR: return lapic.esr;
	case LICRLO: return lapic.icrlo & ~(1<<12);
	case LICRHI: return lapic.icrhi;
	case LCMCI: return lapic.lvt[LVTCMCI];
	case LTIMER: return lapic.lvt[LVTTIMER];
	case LTHERM: return lapic.lvt[LVTTHERM];
	case LPERF: return lapic.lvt[LVTPERF];
	case LLINT0: return lapic.lvt[LVTLINT0];
	case LLINT1: return lapic.lvt[LVTLINT1];
	case LERROR: return lapic.lvt[LVTERROR];
	case LTICR: return lapic.ticr;
	case LTCCR: return tcount();
	case LTDCR: return lapic.tdcr;
	}
	if(off >= LISR && off < LISR + 0x80)
		return lapic.isr[(off - LISR) >> 4];
	if(off >= LTMR && off < LTMR + 0x80)
		return lapic.tmr[(off - LTMR) >> 4];
	if(off >= LIRR && off < LIRR + 0x80)
		return lapic.irr[(off - LIRR) >> 4];
	return 0;
}

static void
lvtwrite(int i, u32int val)
{
	if(!lapicon())
		val |= LVTMASK;	/* masks stay set while software-disabled */
	lapic.lvt[i] = val;
}

static void
lapicwrite(u32int off, u32int val)
{
	int i;

	switch(off){
	case LID: lapic.id = val & 0xff000000; break;
	case LTPR: lapic.tpr = val & 0xff; intrupdate(); break;
	case LEOI: lapiceoi(); break;
	case LLDR: lapic.ldr = val & 0xff000000; break;
	case LDFR: lapic.dfr = val | 0x0fffffff; break;
	case LSVR:
		lapic.svr = val & 0x3ff;
		if((val & SVRENABLE) == 0)
			for(i = 0; i < nelem(lapic.lvt); i++)
				lapic.lvt[i] |= LVTMASK;
		intrupdate();
		break;
	case LESR: lapic.esr = 0; break;
	case LICRHI: lapic.icrhi = val & 0xff000000; break;
	case LICRLO: lapic.icrlo = val & ~(1<<12); lapicipi(); break;
	case LCMCI: lvtwrite(LVTCMCI, val); break;
	case LTIMER: lvtwrite(LVTTIMER, val); break;
	case LTHERM: lvtwrite(LVTTHERM, val); break;
	case LPERF: lvtwrite(LVTPERF, val); break;
	case LLINT0: lvtwrite(LVTLINT0, val); intrupdate(); break;
	case LLINT1: lvtwrite(LVTLINT1, val); break;
	case LERROR: lvtwrite(LVTERROR, val); break;
	case LTICR: lapic.ticr = val; tload(); break;
	case LTDCR: lapic.tdcr = val & 0xb; break;
	default:
		vmdebug("lapic: write %#ux to %#ux ignored", val, off);
	}
}

static int
lapicmmio(uintptr pa, void *val, int sz, int wr)
{
	u32int off;
	uvlong *vp;

	vp = val;
	off = pa - LAPICBASE;
	if(sz != 4 || (off & 15) != 0){
		vmdebug("lapic: %d-byte access at %#ux", sz, off);
		if(!wr)
			*vp = 0;
		return 0;
	}
	if(wr)
		lapicwrite(off, *vp);
	else
		*vp = lapicread(off);
	return 0;
}

/* CR8: set the task priority if val >= 0, return it */
int
lapictpr(int val)
{
	if(val >= 0)
		lapicwrite(LTPR, val);
	return lapicread(LTPR);
}

/* Hyper-V's MSRs for EOI, ICR and TPR */
uvlong
apicmsr(int wr, int r, uvlong val)
{
	switch(r){
	case 0:
		if(wr)
			lapicwrite(LEOI, 0);
		return 0;
	case 1:
		if(wr){
			lapicwrite(LICRHI, val >> 32);
			lapicwrite(LICRLO, val);
			return val;
		}
		return (uvlong)lapicread(LICRHI) << 32 | lapicread(LICRLO);
	default:
		if(wr)
			lapicwrite(LTPR, val);
		return lapicread(LTPR);
	}
}

uvlong
apicfreq(void)
{
	return 1000000000 / BUSNS;
}

/* a message for the guest came in, by vector v */
void
apicmsg(int v)
{
	if(lapicon())
		lapicaccept(v, 0);
}

/* where the guest wants the assist word, or nil */
void
apicassist(u32int *p)
{
	unassist();
	assist = p;
}

/* IA32_APIC_BASE */
uvlong
apicbase(int wr, uvlong val)
{
	if(wr){
		if((val & ~0xfffULL) != LAPICBASE)
			vmerror("lapic: moving the local APIC to %#ullx is not supported", val & ~0xfffULL);
		if((val & 1<<11) == 0 && (lapic.base & 1<<11) != 0)
			lapicreset();
		lapic.base = LAPICBASE | val & (1<<11) | 1<<8;
		intrupdate();
	}
	return lapic.base;
}

void
apicinit(void)
{
	Region *r;
	int p;

	lapicreset();
	lapic.base = LAPICBASE | 1<<11 | 1<<8;	/* enabled, bootstrap processor */
	/* virtual wire mode, as a BIOS sets it up: the 8259s through LINT0 */
	lapic.svr = SVRENABLE | 0xff;
	lapic.lvt[LVTLINT0] = 7<<8;	/* ExtINT */
	lapic.lvt[LVTLINT1] = 4<<8;	/* NMI */
	ioapic.id = 1 << 24;
	for(p = 0; p < NPIN; p++)
		ioapic.lo[p] = RMASK;
	r = mkregion(LAPICBASE, LAPICBASE + BY2PG, REGR|REGW);
	r->mmio = lapicmmio;
	r = mkregion(IOAPICBASE, IOAPICBASE + BY2PG, REGR|REGW);
	r->mmio = ioapicmmio;
}
