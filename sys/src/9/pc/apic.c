#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "ureg.h"

#include "mp.h"

enum {					/* Local APIC registers */
	LapicID		= 0x0020,	/* ID */
	LapicVER	= 0x0030,	/* Version */
	LapicTPR	= 0x0080,	/* Task Priority */
	LapicAPR	= 0x0090,	/* Arbitration Priority */
	LapicPPR	= 0x00A0,	/* Processor Priority */
	LapicEOI	= 0x00B0,	/* EOI */
	LapicLDR	= 0x00D0,	/* Logical Destination */
	LapicDFR	= 0x00E0,	/* Destination Format */
	LapicSVR	= 0x00F0,	/* Spurious Interrupt Vector */
	LapicISR	= 0x0100,	/* Interrupt Status (8 registers) */
	LapicTMR	= 0x0180,	/* Trigger Mode (8 registers) */
	LapicIRR	= 0x0200,	/* Interrupt Request (8 registers) */
	LapicESR	= 0x0280,	/* Error Status */
	LapicICRLO	= 0x0300,	/* Interrupt Command */
	LapicICRHI	= 0x0310,	/* Interrupt Command [63:32] */
	LapicTIMER	= 0x0320,	/* Local Vector Table 0 (TIMER) */
	LapicPCINT	= 0x0340,	/* Performance Counter LVT */
	LapicLINT0	= 0x0350,	/* Local Vector Table 1 (LINT0) */
	LapicLINT1	= 0x0360,	/* Local Vector Table 2 (LINT1) */
	LapicERROR	= 0x0370,	/* Local Vector Table 3 (ERROR) */
	LapicTICR	= 0x0380,	/* Timer Initial Count */
	LapicTCCR	= 0x0390,	/* Timer Current Count */
	LapicTDCR	= 0x03E0,	/* Timer Divide Configuration */
};

enum {					/* LapicSVR */
	LapicENABLE	= 0x00000100,	/* Unit Enable */
	LapicFOCUS	= 0x00000200,	/* Focus Processor Checking Disable */
};

enum {					/* LapicICRLO */
					/* [14] IPI Trigger Mode Level (RW) */
	LapicDEASSERT	= 0x00000000,	/* Deassert level-sensitive interrupt */
	LapicASSERT	= 0x00004000,	/* Assert level-sensitive interrupt */

					/* [17:16] Remote Read Status */
	LapicINVALID	= 0x00000000,	/* Invalid */
	LapicWAIT	= 0x00010000,	/* In-Progress */
	LapicVALID	= 0x00020000,	/* Valid */

					/* [19:18] Destination Shorthand */
	LapicFIELD	= 0x00000000,	/* No shorthand */
	LapicSELF	= 0x00040000,	/* Self is single destination */
	LapicALLINC	= 0x00080000,	/* All including self */
	LapicALLEXC	= 0x000C0000,	/* All Excluding self */
};

enum {					/* LapicESR */
	LapicSENDCS	= 0x00000001,	/* Send CS Error */
	LapicRCVCS	= 0x00000002,	/* Receive CS Error */
	LapicSENDACCEPT	= 0x00000004,	/* Send Accept Error */
	LapicRCVACCEPT	= 0x00000008,	/* Receive Accept Error */
	LapicSENDVECTOR	= 0x00000020,	/* Send Illegal Vector */
	LapicRCVVECTOR	= 0x00000040,	/* Receive Illegal Vector */
	LapicREGISTER	= 0x00000080,	/* Illegal Register Address */
};

enum {					/* LapicTIMER */
					/* [17] Timer Mode (RW) */
	LapicONESHOT	= 0x00000000,	/* One-shot */
	LapicPERIODIC	= 0x00020000,	/* Periodic */

					/* [19:18] Timer Base (RW) */
	LapicCLKIN	= 0x00000000,	/* use CLKIN as input */
	LapicTMBASE	= 0x00040000,	/* use TMBASE */
	LapicDIVIDER	= 0x00080000,	/* use output of the divider */
};

static uchar lapictdxtab[] = {		/* LapicTDCR */
	0x0B,	/* divide by 1 */
	0x00,	/* divide by 2 */
	0x01,	/* divide by 4 */
	0x02,	/* divide by 8 */
	0x03,	/* divide by 16 */
	0x08,	/* divide by 32 */
	0x09,	/* divide by 64 */
	0x0A,	/* divide by 128 */
};

/* lapicbase is nil when in x2APIC mode */
static ulong* lapicbase;

typedef struct Apictimer Apictimer;
struct Apictimer
{
	uvlong	hz;
	ulong	max;
	ulong	min;
	ulong	div;
	int	tdx;
};

static Apictimer lapictimer[MAXMACH];

static ulong
lapicr(int r)
{
	if(lapicbase == nil){
		vlong v;
		if(rdmsr(0x800 + (r>>4), &v) == -1)
			return 0;
		return (ulong)v;
	}
	return *(lapicbase+(r/sizeof(*lapicbase)));
}

static void
lapicw(int r, ulong data)
{
	if(lapicbase == nil){
		wrmsr(0x800 + (r>>4), data);
		return;
	}
	*(lapicbase+(r/sizeof(*lapicbase))) = data;
	data = *(lapicbase+(LapicID/sizeof(*lapicbase)));
	USED(data);
}

void
lapicicr(uvlong cmd)
{
	if(lapicbase == nil){
		wrmsr(0x800 + (LapicICRLO>>4), cmd);
		return;
	}
	lapicw(LapicICRHI, cmd>>32);
	lapicw(LapicICRLO, cmd);
}

static ulong
lapicesr(void)
{
	/* In x2APIC mode, writing ESR clears the error status */
	if(lapicbase == nil){
		ulong esr = lapicr(LapicESR);
		lapicw(LapicESR, 0);
		return esr;
	}
	/* In xAPIC mode, we must write ESR before it can be read */
	lapicw(LapicESR, 0);
	return lapicr(LapicESR);
}

void
lapiconline(void)
{
	Apictimer *a;

	a = &lapictimer[m->machno];

	/*
	 * Reload the timer to de-synchronise the processors,
	 * then lower the task priority to allow interrupts to be
	 * accepted by the APIC.
	 */
	microdelay((TK2MS(1)*1000/conf.nmach) * m->machno);
	lapicw(LapicTICR, a->max);
	lapicw(LapicTIMER, LapicCLKIN|LapicPERIODIC|(VectorPIC+IrqTIMER));

	/*
	 * not strickly neccesary, but reported (osdev.org) to be
	 * required for some machines.
	 */
	lapicw(LapicTDCR, lapictdxtab[a->tdx]);

	lapicw(LapicTPR, 0);
}

/*
 *  use the i8253/tsc clock to figure out our lapic timer rate.
 */
static void
lapictimerinit(void)
{
	uvlong x, v, hz;
	Apictimer *a;
	int s;

	if(m->machno != 0){
		lapictimer[m->machno] = lapictimer[0];
		return;
	}

	s = splhi();
	a = &lapictimer[m->machno];
	a->tdx = 0;
Retry:
	lapicw(LapicTIMER, ApicIMASK|LapicCLKIN|LapicONESHOT|(VectorPIC+IrqTIMER));
	lapicw(LapicTDCR, lapictdxtab[a->tdx]);

	x = fastticks(&hz);
	x += hz/10;
	lapicw(LapicTICR, 0xffffffff);
	do{
		v = fastticks(nil);
	}while(v < x);

	v = (0xffffffffUL-lapicr(LapicTCCR))*10;
	if(v > hz-(hz/10)){
		if(v > hz+(hz/10) && a->tdx < nelem(lapictdxtab)-1){
			a->tdx++;
			goto Retry;
		}
		v = hz;
	}

	assert(v >= (100*HZ));

	a->hz = v;
	a->div = hz/a->hz;
	a->max = a->hz/HZ;
	a->min = a->hz/(100*HZ);

	splx(s);

	v = (v+500000LL)/1000000LL;
	print("cpu%d: lapic clock at %lludMHz\n", m->machno, v);
}

static int hangmute;	/* and stop the printing too */
static void hangmc(Ureg*, void*);

/* stop this processor, to try the watch below */
static long
hangwrite(Chan*, void *a, long n, vlong)
{
	static int never;
	int sleepy;

	sleepy = (m->cpuidcx & Monitor) && n >= 4 && memcmp(a, "halt", 4) == 0;
	hangmute = n >= 4 && memcmp(a, "mute", 4) == 0;
	splhi();
	for(;;)
		if(sleepy)
			mwait(&never);
}

void
lapicinit(Apic* apic)
{
	assert(apic->type == PcmpPROCESSOR);

	if(lapicbase == nil){
		vlong v;

		/*
		 * use x2APIC when supported (cpuid cx bit 21) and:
		 *	cpu0 already uses it (lapicbase == nil && machno != 0)
		 *	or already enabled (on cpu0)
		 *	or lapic is a x2apic (apic->addr == nil)
		 *	or *x2apic= boot parameter is specified
		 */
		if((m->cpuidcx & (1<<21)) != 0
		&& rdmsr(0x1B, &v) != -1
		&& (m->machno != 0
		|| (v & (3<<10)) == (3<<10)
		|| apic->x2apic != -1
		|| getconf("*x2apic") != nil)){
			/* enable x2APIC mode */
			if((v & (3<<10)) != (3<<10)){
				v |= 3<<10;	
				wrmsr(0x1B, v);
			}
		} else {
			upaalloc(apic->paddr, 1024, 0);
			if((apic->addr = vmap(apic->paddr, 1024)) == nil)
				panic("lapicinit: vmap %llux\n", apic->paddr);
			lapicbase = apic->addr;

			print("LAPIC: %llux %p\n", apic->paddr, lapicbase);
		}
	} else {
		apic->addr = lapicbase;
	}

	lapicintroff();

	/* DFR and LDR are read-only in x2APIC mode */
	if(lapicbase != nil){
		ulong dfr, ldr;

		/*
		 * These don't really matter in Physical mode;
		 * set the defaults anyway.
		 */
		if(strncmp(m->cpuidid, "AuthenticAMD", 12) == 0)
			dfr = 0xf0000000;
		else
			dfr = 0xffffffff;
		ldr = 0x00000000;
		lapicw(LapicDFR, dfr);
		lapicw(LapicLDR, ldr);
	}

	lapicw(LapicSVR, LapicENABLE|(VectorPIC+IrqSPURIOUS));

	/*
	 * Some Pentium revisions have a bug whereby spurious
	 * interrupts are generated in the through-local mode.
	 */
	switch(m->cpuidax & 0xFFF){
	case 0x526:				/* stepping cB1 */
	case 0x52B:				/* stepping E0 */
	case 0x52C:				/* stepping cC0 */
		wrmsr(0x0E, 1<<14);		/* TR12 */
		break;
	}

	/*
	 * Set the local interrupts. It's likely these should just be
	 * masked off for SMP mode as some Pentium Pros have problems if
	 * LINT[01] are set to ExtINT.
	 */
	lapicw(LapicLINT0, mpintrinit(apic->lint[0], VectorLAPIC+0));
	lapicw(LapicLINT1, mpintrinit(apic->lint[1], VectorLAPIC+1));

	if(((lapicr(LapicVER)>>16) & 0xFF) >= 4)
		lapicw(LapicPCINT, ApicIMASK);
	lapicw(LapicERROR, VectorPIC+IrqERROR);

	lapictimerinit();
	if(m->machno == 0)
		addarchfile("hang", 0220, nil, hangwrite);
	if(m->machno == 0)
		trapenable(VectorMC, hangmc, nil, "mc");

	/* Acknowledge any outstanding interrupts. */
	lapiceoi(0);

	/* Clear error status register */
	lapicesr();

	/*
	 * Issue an INIT Level De-Assert to synchronise arbitration ID's.
	 */
	lapicicr(LapicALLINC|ApicLEVEL|LapicDEASSERT|ApicINIT);

	if(lapicbase != nil){
		while(lapicr(LapicICRLO) & ApicDELIVS)
			;
	}

	/*
	 * Do not allow acceptance of interrupts until all initialisation
	 * for this processor is done. For the bootstrap processor this can be
	 * early duing initialisation. For the application processors this should
	 * be after the bootstrap processor has lowered priority and is accepting
	 * interrupts.
	lapicintron();
	 */
}

void
lapicstartap(Apic* apic, ulong v)
{
	uvlong crhi;
	int i;

	/* physical destination id */
	crhi = (uvlong)apic->apicno << 32;
	if(lapicbase != nil && apic->apicno <= MaxAPICNO)
		crhi <<= 24;

	/* make apic's processor do a warm reset */
	lapicicr(crhi | LapicFIELD|ApicLEVEL|LapicASSERT|ApicINIT);
	microdelay(200);
	lapicicr(crhi | LapicFIELD|ApicLEVEL|LapicDEASSERT|ApicINIT);
	delay(10);

	/* assumes apic is not an 82489dx */
	for(i = 0; i < 2; i++){
		/* make apic's processor start at v in real mode */
		lapicicr(crhi | LapicFIELD|ApicEDGE|ApicSTARTUP|(v/BY2PG));
		microdelay(200);
	}
}

void
lapicerror(Ureg*, void*)
{
	ulong esr = lapicesr();

	switch(m->cpuidax & 0xFFF){
	case 0x526:				/* stepping cB1 */
	case 0x52B:				/* stepping E0 */
	case 0x52C:				/* stepping cC0 */
		return;
	}
	print("cpu%d: lapicerror: 0x%8.8luX\n", m->machno, esr);
}

void
lapicspurious(Ureg*, void*)
{
	print("cpu%d: lapicspurious\n", m->machno);
}

int
lapiceoi(int)
{
	coherence();

	lapicw(LapicEOI, 0);

	return 0;
}

void
ioapicrdtr(Apic* apic, int sel, int* hi, int* lo)
{
	ulong *iowin;

	iowin = apic->addr+(0x10/sizeof(ulong));
	sel = IoapicRDT + 2*sel;

	lock(apic);
	*apic->addr = sel+1;
	if(hi)
		*hi = *iowin;
	*apic->addr = sel;
	if(lo)
		*lo = *iowin;
	unlock(apic);
}

void
ioapicrdtw(Apic* apic, int sel, int hi, int lo)
{
	ulong *iowin;

	iowin = apic->addr+(0x10/sizeof(ulong));
	sel = IoapicRDT + 2*sel;

	lock(apic);
	*apic->addr = sel+1;
	*iowin = hi;
	*apic->addr = sel;
	*iowin = lo;
	unlock(apic);
}

void
ioapicinit(Apic* apic)
{
	int hi, lo, v;
	ulong *iowin;

	assert(apic->type == PcmpIOAPIC);

	upaalloc(apic->paddr, 1024, 0);
	if((apic->addr = vmap(apic->paddr, 1024)) == nil)
		panic("ioapicinit: vmap %llux\n", apic->paddr);

	/*
	 * Initialise the I/O APIC.
	 * The MultiProcessor Specification says it is the responsibility
	 * of the O/S to set the APIC id.
	 * Make sure interrupts are all masked off for now.
	 */
	iowin = apic->addr+(0x10/sizeof(ulong));
	lock(apic);
	*apic->addr = IoapicVER;
	apic->mre = (*iowin>>16) & 0xFF;

	*apic->addr = IoapicID;
	*iowin = apic->apicno<<24;
	unlock(apic);

	hi = 0;
	lo = ApicIMASK;
	for(v = 0; v <= apic->mre; v++)
		ioapicrdtw(apic, v, hi, lo);
}

void
lapictimerset(uvlong next)
{
	vlong period;
	Apictimer *a;

	a = &lapictimer[m->machno];
	period = next - fastticks(nil);
	period /= a->div;
	if(period < a->min)
		period = a->min;
	else if(period > a->max - a->min)
		period = a->max;
	lapicw(LapicTICR, period);
}

void
lapicclock(Ureg *u, void*)
{
	/*
	 * since the MTRR updates need to be synchronized across processors,
	 * we want to do this within the clock tick.
	 */
	mtrrclock();
	hangclock(u);
	timerintr(u, 0);
}

void
lapicintron(void)
{
	lapicw(LapicTPR, 0);
}

void
lapicintroff(void)
{
	lapicw(LapicTPR, 0xFF);
}

/*
 * Test: find a processor that stopped taking its clock interrupt.
 * A counter of busy cycles, set back at each interrupt, raises an NMI
 * when it runs out; and each processor looks at the next one's ticks.
 * The first to find a fault has all of them note where they are, and
 * prints it.  If printing stops too, for the screen's memory may be
 * what a processor waits for, another resets the machine after 15 s.
 */
enum {
	Pmc		= 0xC1,
	Pmcsel		= 0x186,
	Pmcon		= 0x38F,
	Pmcovfclr	= 0x390,

	Busycycles	= 0x3C,
	Selall		= 3<<16,	/* user and kernel */
	Selint		= 1<<20,
	Selon		= 1<<22,

	Ncycles		= 0x7FFFFFFF,	/* most that fits; under a second */
	Nround		= 4,
	Hangms		= 3000,
	Nframe		= 12,

	/* each processor's square on the screen, and one more for the report */
	Ctick		= 0x00FF00,	/* once a second: green, */
	Ctock		= 0x0000FF,	/* blue */
	Cnmi		= 0xFFFF00,	/* yellow */
	Cmc		= 0xFF0000,	/* red */
	Cfound		= 0xFF00FF,	/* purple: a fault was found, */
	Csaid		= 0xFFFFFF,	/* white: and printed */
};

typedef struct Hang Hang;
struct Hang
{
	int	on;
	int	round;		/* times the counter ran out since the last interrupt */
	int	said;
	ulong	ticks;		/* the next processor's, when they last moved */
	ulong	since;		/* our ticks then */
};
static Hang hang[MAXMACH];
static int hanging;
static int hangtold;		/* the text is on the screen */
static char hangrec[MAXMACH][PRINTSIZE];

static void
hangarm(void)
{
	wrmsr(Pmc, -(vlong)Ncycles);
	lapicw(LapicPCINT, ApicNMI);
}

static int
hangcounter(void)
{
	ulong r[4];

	cpuid(0, 0, r);
	if(r[0] < 0xA)
		return 0;
	cpuid(0xA, 0, r);
	return (r[0] & 0xFF) >= 2 && ((r[0]>>8) & 0xFF) > 0;
}

static void
hangsay(Ureg *u)
{
	extern ulong etext;
	uintptr *p, *e;
	char *b, *be;
	int n;

	hang[m->machno].said = 1;
	b = hangrec[m->machno];
	be = b + PRINTSIZE;
	b = seprint(b, be, "cpu%d: %s %lud pc %.8lux ticks %lud rounds %d:", m->machno,
		up? up->text: "idle", up? up->pid: 0, (ulong)u->pc, m->ticks, hang[m->machno].round);
	p = (uintptr*)(u->sp & ~(sizeof(*p)-1));
	if(up && u->sp < (uintptr)up && u->sp > (uintptr)up - KSTACK)
		e = (uintptr*)up;
	else if(u->sp > (uintptr)m && u->sp < (uintptr)m + MACHSIZE)
		e = (uintptr*)((uintptr)m + MACHSIZE);
	else
		e = p;
	for(n = 0; p < e && n < Nframe; p++)
		if(*p > KTZERO && *p < (uintptr)&etext){
			b = seprint(b, be, " %.8lux", (ulong)*p);
			n++;
		}
	USED(b);
}

static void
hangreport(Ureg *u, int n, char *what)
{
	Proc *p;
	int i;

	hanging = 1;
	hangpaint(conf.nmach, Cfound);
	hangsay(u);
	lapicicr(LapicALLEXC|ApicEDGE|LapicASSERT|ApicNMI);
	for(i = 0; i < 300; i++)
		microdelay(1000);
	while(hangmute)
		;
	consdump = 1;
	p = MACHP(n)->proc;
	iprint("cpu%d %s, last in %s pc %#p\n", n, what,
		p != nil? p->text: "idle", p != nil? p->pc: 0);
	for(i = 0; i < conf.nmach; i++)
		iprint("%s\n", hang[i].said? hangrec[i]: "no answer");
	hangtold = 1;
	hangpaint(conf.nmach, Csaid);
}

static void
hangreset(void)
{
	outb(0xcf9, 0x02);
	outb(0xcf9, 0x06);
}

/*
 * A machine check: all processors get it at once.  The banks keep
 * theirs over the reset, and cpuidentify prints them at the next start.
 */
static void
hangmc(Ureg *u, void*)
{
	static Lock first;
	char *b, *be;
	vlong v, st;
	int i, n;

	hangpaint(m->machno, Cmc);
	splhi();
	hanging = 1;
	hangsay(u);
	b = hangrec[m->machno];
	be = b + PRINTSIZE;
	b += strlen(b);
	rdmsr(0x17A, &v);
	b = seprint(b, be, " mcg %llux", v);
	rdmsr(0x179, &v);
	n = v & 0xFF;
	for(i = 0; i < n; i++)
		if(rdmsr(0x401 + 4*i, &st) == 0 && st < 0)
			b = seprint(b, be, " mc%d %llux", i, st);
	USED(b);
	if(!canlock(&first))
		for(;;)
			;
	for(i = 0; i < 300; i++)
		microdelay(1000);
	consdump = 1;
	iprint("machine check\n");
	for(i = 0; i < conf.nmach; i++)
		iprint("%s\n", hang[i].said? hangrec[i]: "no answer");
	hangpaint(conf.nmach, Csaid);
	for(i = 0; i < 10000; i++)
		microdelay(1000);
	hangreset();
}

void
hangclock(Ureg *u)
{
	Hang *h;
	Mach *next;

	h = &hang[m->machno];
	h->round = 0;
	if(m->ticks % HZ == 0)
		hangpaint(m->machno, m->ticks/HZ & 1? Ctick: Ctock);
	if(h->on == 0){
		h->on = -1;
		if(hangcounter()){
			wrmsr(Pmcsel, Busycycles|Selall|Selint|Selon);
			wrmsr(Pmcon, 1);
			h->on = 1;
		}
		print("cpu%d: hang watch%s\n", m->machno, h->on > 0? "": ", no counter");
	}
	if(h->on > 0)
		hangarm();
	if(conf.nmach < 2 || active.exiting)
		return;
	if(hanging){
		if(h->since != 0 && !hangtold && TK2MS(m->ticks - h->since) > 15000 + Hangms)
			hangreset();
		return;
	}
	next = MACHP((m->machno+1) % conf.nmach);
	if(active.machs[next->machno] == 0 || next->ticks == 0 || next->ticks != h->ticks){
		h->ticks = next->ticks;
		h->since = m->ticks;
	}else if(TK2MS(m->ticks - h->since) > Hangms){
		hangreport(u, next->machno, "takes no clock interrupts");
	}
}

/* called for each NMI; 1 if it was ours */
int
hangnmi(Ureg *u)
{
	Hang *h;

	h = &hang[m->machno];
	if(hanging || h->round > 0)
		hangpaint(m->machno, Cnmi);
	if(hanging){
		if(!h->said)
			hangsay(u);
		return 1;
	}
	if(h->on <= 0)
		return 0;
	wrmsr(Pmcovfclr, 1);
	if(++h->round < Nround){
		hangarm();
		return 1;
	}
	hangreport(u, m->machno, "is stuck");
	return 1;
}
