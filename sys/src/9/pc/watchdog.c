/*
 * A watchdog, for a kernel under test: when a processor has had no
 * clock tick for Deadsec seconds, or no process has been scheduled for
 * Starved, print on the screen where every processor is, and stop.
 *
 * Each tick puts off, by Deadsec seconds, the overflow of the processor's
 * reference cycle counter, which raises an NMI: it comes even with
 * interrupts off.  A processor that ticks also looks at the others,
 * for those without the counter.  One that answers neither is stuck
 * in hardware, on a read that never completes, say.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "ureg.h"
#define	Image	IMAGE
#include "../port/error.h"
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"

enum {
	Deadsec	= 5,
	Starved	= 15,
	Settle	= 30,		/* seconds after boot it starts */

	Nstk	= 24,		/* return addresses a processor */

	/* MSRs of the performance counters (Intel, version 2 on) */
	Fixed2		= 0x30B,	/* counts at the TSC's rate, not in halt */
	Fixedctl	= 0x38D,
	Perfctl		= 0x38F,
	Perfovf		= 0x390,
	 Fix2on		= 0xB<<8,	/* user, kernel, interrupt */
};

typedef struct Wd Wd;
struct Wd
{
	ulong	ticks;		/* its m->ticks when another looked */
	ulong	since;		/* and the looker's, when that last changed */
	int	state;		/* of the counter: 0 not tried, 1 on, -1 none */
	int	answered;
	uintptr	pc, sp, flags;
	int	user;
	Proc	*up;
};

extern void lapicpcint(int);
extern void lapicnmiall(void);
extern int hwaccel;
extern void (*memsynchook)(Memimage*, Rectangle, int);

static Wd wd[MAXMACH];
static Lock dumping;
static int dead;
static ulong alive;	/* cpu0's m->ticks when wdproc last ran */
static int started, stopped;

static void
note(Ureg *u)
{
	Wd *w;

	w = &wd[m->machno];
	w->pc = u->pc;
	w->sp = u->sp;
	w->flags = u->flags;
	w->user = userureg(u);
	w->up = up;
	coherence();
	w->answered = 1;
}

static void
stack(int i)
{
	Wd *w;
	uintptr p, e, v;
	int n;

	w = &wd[i];
	p = w->sp & ~7;
	if(w->up != nil && p >= (uintptr)w->up-KSTACK && p < (uintptr)w->up)
		e = (uintptr)w->up;
	else if(p >= (uintptr)MACHP(i) && p < (uintptr)MACHP(i)+MACHSIZE)
		e = (uintptr)MACHP(i)+MACHSIZE;
	else
		return;
	for(n = 0; p < e && n < Nstk; p += sizeof(uintptr)){
		v = *(uintptr*)p;
		if(v > KTZERO && v < (uintptr)etext){
			iprint(" %.8lux", (ulong)v);
			if(++n%12 == 0)
				iprint("\n");
		}
	}
	if(n%12 != 0)
		iprint("\n");
}

static void
dump(Ureg *u, char *why)
{
	Wd *w;
	int i;

	splhi();
	note(u);
	if(!canlock(&dumping))
		for(;;);
	dead = 1;
	lapicnmiall();
	for(i = 0; i < 500; i++)
		microdelay(1000);

	/* the screen is ours, whoever had it, and drawn by the processor */
	hwaccel = 0;
	memsynchook = nil;
	vgascreenlock.key = 0;
	consdump = 1;

	iprint("\nwatchdog: cpu%d: %s; ticks", m->machno, why);
	for(i = 0; i < conf.nmach; i++)
		iprint(" %lud", MACHP(i)->ticks);
	iprint("\n");
	for(i = 0; i < conf.nmach; i++){
		w = &wd[i];
		if(!w->answered){
			iprint("cpu%d: no answer: stuck in hardware; last irq %d splpc %.8lux\n",
				i, MACHP(i)->lastintr, (ulong)MACHP(i)->splpc);
			continue;
		}
		iprint("cpu%d: pc %#p%s if %d ilocks %d irq %d splpc %.8lux",
			i, w->pc, w->user? " user": "", (w->flags & 0x200) != 0,
			MACHP(i)->ilockdepth, MACHP(i)->lastintr, (ulong)MACHP(i)->splpc);
		if(w->up != nil)
			iprint(" %lud %s nlocks %d lock %.8lux ilock %.8lux",
				w->up->pid, w->up->text, w->up->nlocks,
				w->up->lastlock? (ulong)w->up->lastlock->pc: 0,
				w->up->lastilock? (ulong)w->up->lastilock->pc: 0);
		iprint("\n");
		if(!w->user)
			stack(i);
	}
	iprint("watchdog: done, please take a photo\n");
	for(;;);
}

/* from nmihandler: 1 if it was ours */
int
watchdognmi(Ureg *u)
{
	if(dead){		/* the one who dumps asks */
		note(u);
		for(;;);
	}
	if(wd[m->machno].state != 1 || active.exiting)
		return 0;
	dump(u, "no clock tick");
	return 1;
}

static int
counteron(void)
{
	vlong v;
	ulong r[4];

	cpuid(0, 0, r);
	if(r[0] < 10)
		return -1;
	cpuid(10, 0, r);
	if((r[0] & 0xFF) < 2 || (r[3] & 0x1F) < 3)
		return -1;
	if(rdmsr(Fixedctl, &v) == -1)
		return -1;
	if(wrmsr(Fixed2, 0) == -1
	|| wrmsr(Perfovf, 1LL<<34) == -1
	|| wrmsr(Fixedctl, v & ~0xF00LL | Fix2on) == -1
	|| rdmsr(Perfctl, &v) == -1
	|| wrmsr(Perfctl, v | 1LL<<34) == -1)
		return -1;
	return 1;
}

/* each processor's clock tick */
void
watchdogtick(Ureg *u)
{
	Wd *w;
	int i;

	if(!started || active.exiting || m->ticks < Settle*HZ)
		return;
	w = &wd[m->machno];
	if(w->state == 0){
		w->state = counteron();
		if(w->state == 1){
			wrmsr(Fixed2, (1LL<<48) - Deadsec*(vlong)m->cpuhz);
			lapicpcint(1);
		}
		print("watchdog: cpu%d: %s\n", m->machno,
			w->state == 1? "counter on": "no counter");
	}
	if(w->state == 1)
		wrmsr(Fixed2, (1LL<<48) - Deadsec*(vlong)m->cpuhz);

	if(m->machno == 0){
		if(alive != 0 && m->ticks - alive > Starved*HZ)
			dump(u, "no process runs");
	}else if(m->machno != 1)
		return;

	/* cpu0 looks at all the others, cpu1 at cpu0 */
	for(i = m->machno == 0; i < (m->machno == 0? conf.nmach: 1); i++){
		if(!active.machs[i])
			continue;
		w = &wd[i];
		if(w->ticks != MACHP(i)->ticks || w->since == 0){
			w->ticks = MACHP(i)->ticks;
			w->since = m->ticks;
		}else if(m->ticks - w->since > (Deadsec+2)*HZ)
			dump(u, "another has no clock tick");
	}
}

static void
wdproc(void*)
{
	while(waserror())
		;
	for(;;){
		if(!stopped)
			alive = MACHP(0)->ticks;
		tsleep(&up->sleep, return0, nil, 1000);
	}
}

/* a test: hang this processor, interrupts off (1), or stop wdproc (2) */
void
watchdogtest(int how)
{
	if(how == 2){
		stopped = 1;
		return;
	}
	splhi();
	for(;;);
}

void
watchdogstart(void)
{
	if(started)
		return;
	kproc("watchdog", wdproc, nil);
	started = 1;
}
