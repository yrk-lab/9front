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
#include "../port/pci.h"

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

/*
 * What is to outlive a reset: memory keeps its contents over a warm
 * one, unless the BIOS or the kernel started next writes there, so
 * there are copies in four places nothing else gets (watchdogmem,
 * from meminit0).  Written uncached: a processor stuck in hardware
 * writes nothing back.  The dump's text goes there as it is printed;
 * crumbs say what each processor last asked of the hardware.
 */
enum {
	Magic	= 0x57446f67,
	Ntext	= 24*1024,
	Ncrumb	= 32,		/* a power of 2 */
	Nkmesg	= 4096,
	Savesz	= 64*1024,
};

typedef struct Save Save;
struct Save
{
	u32int	magic;
	u32int	ntext;
	u32int	beat;		/* seconds wdproc ran */
	u32int	time;
	struct {
		u32int	irq;	/* the last taken, 1<<16 when it was done */
		u32int	n;
		u32int	c[Ncrumb][2];	/* what, when (tsc>>10) */
	} cpu[8];
	char	text[Ntext];
	u32int	end;		/* Magic: not half gone */
};

static uvlong saveat[] = { 256*MB, 700*MB, 1200*MB, 1900ULL*MB };
static Save *save[nelem(saveat)];
static char lastdump[Ntext+8*1024];
int crumbson;

/* the chipset's TCO timer: resets the machine when it runs out twice */
enum {
	Tcord	= 0x00,
	Tcosts1	= 0x04,
	Tcosts2	= 0x06,
	Tcocnt	= 0x08,
	 Tcohalt	= 1<<11,
	Tcotmr	= 0x12,
	Tcoticks	= 25,	/* of 0.6 s: 15 s, twice */
	Gcs	= 0x3410/4,
	 Noreboot	= 1<<5,
};
static int tco;		/* its ports; 0 none */
static int tcostop;	/* test: not put off */

/* print and save */
static void
out(char *fmt, ...)
{
	char buf[256];
	va_list arg;
	int i, j, n;
	Save *s;

	va_start(arg, fmt);
	n = vseprint(buf, buf+sizeof buf, fmt, arg) - buf;
	va_end(arg);
	for(i = 0; i < nelem(save); i++){
		if((s = save[i]) == nil || s->ntext + n > Ntext)
			continue;
		for(j = 0; j < n; j++)
			s->text[s->ntext+j] = buf[j];
		s->ntext += n;
	}
	iprint("%s", buf);
}

/* processor's last request of the hardware: what, and 1<<31 when it is done */
void
crumb(u32int what)
{
	int i, k, x;
	u32int t;
	uvlong tsc;

	if(!crumbson)
		return;
	x = splhi();
	cycles(&tsc);
	t = tsc>>10;
	for(i = 0; i < 2; i++){		/* two copies: it takes a while */
		k = save[i]->cpu[m->machno&7].n;
		save[i]->cpu[m->machno&7].c[k&Ncrumb-1][0] = what;
		save[i]->cpu[m->machno&7].c[k&Ncrumb-1][1] = t;
		save[i]->cpu[m->machno&7].n = k+1;
	}
	splx(x);
}

void
crumbirq(u32int irq)
{
	if(!crumbson)
		return;
	save[0]->cpu[m->machno&7].irq = irq;
	save[1]->cpu[m->machno&7].irq = irq;
}

/* from meminit0 */
void
watchdogmem(void)
{
	int i;

	for(i = 0; i < nelem(saveat); i++)
		memreserve(saveat[i], Savesz);
}

/* the newest copies the last kernel left, to lastdump and kmesg */
static void
saveinit(void)
{
	Save *s;
	char *p, *e, *q;
	int i, j, k, n, got;

	p = lastdump;
	e = lastdump+sizeof lastdump;
	got = 0;
	for(i = 0; i < nelem(saveat); i++){
		s = save[i] = vmap(saveat[i], Savesz);
		if(s == nil)
			return;
		if(s->magic != Magic || s->end != Magic || s->ntext > Ntext)
			continue;
		if(!got++){
			p = seprint(p, e, "watchdog: the last kernel: %ud beats, to %ud\n", s->beat, s->time);
			for(j = 0; j < 8; j++){
				if(s->cpu[j].n == 0 && s->cpu[j].irq == 0)
					continue;
				p = seprint(p, e, "cpu%d: irq %#ux; %ud crumbs", j, s->cpu[j].irq, s->cpu[j].n);
				n = s->cpu[j].n < Ncrumb? s->cpu[j].n: Ncrumb;
				for(k = s->cpu[j].n - n; n > 0; n--, k++)
					p = seprint(p, e, "%s%#ux@%ux", (n&7) == 0? "\n\t": " ",
						s->cpu[j].c[k&Ncrumb-1][0], s->cpu[j].c[k&Ncrumb-1][1]);
				p = seprint(p, e, "\n");
			}
			n = s->ntext;
			for(k = 0; k < n && p < e-1; k++)
				*p++ = s->text[k];
			*p = 0;
		}
	}
	print("watchdog: %d of %d copies from the last kernel\n", got, nelem(saveat));
	for(p = lastdump; *p != 0; p = q){
		q = strchr(p, '\n');
		if(q == nil)
			q = p + strlen(p);
		else
			q++;
		print("%.*s", utfnlen(p, q-p), p);
	}
	for(i = 0; i < nelem(save); i++){
		s = save[i];
		for(j = 0; j < sizeof(Save)/4; j++)
			((u32int*)s)[j] = 0;
		s->end = Magic;
		s->magic = Magic;
	}
	crumbson = 1;
}

static void
tcooff(void)
{
	if(tco)
		outs(tco+Tcocnt, ins(tco+Tcocnt) | Tcohalt);
	tco = 0;
}

static void
tcoinit(void)
{
	Pcidev *p;
	u32int *rcba, v;
	int port;

	p = pcimatchtbdf(MKBUS(BusPCI, 0, 31, 0));
	if(p == nil || p->vid != 0x8086 || (p->did < 0x1c40 || p->did > 0x1c5f) && p->did != 0x2918){
		print("watchdog: no TCO timer known\n");
		return;
	}
	port = pcicfgr32(p, 0x40) & 0xFF80;
	v = pcicfgr32(p, 0xF0);
	if(port == 0 || (v & 1) == 0 || (rcba = vmap(v & ~0x3FFF, 0x4000)) == nil){
		print("watchdog: TCO timer: pmbase %#ux rcba %#ux\n", port, v);
		return;
	}
	port += 0x60;
	rcba[Gcs] &= ~Noreboot;
	v = rcba[Gcs];
	print("watchdog: TCO at %#ux, gcs %#ux, smi_en %#lux, sts %#ux %#ux cnt %#ux\n",
		port, v, inl(port-0x60+0x30), ins(port+Tcosts1), ins(port+Tcosts2), ins(port+Tcocnt));
	vunmap(rcba, 0x4000);
	if(v & Noreboot){
		print("watchdog: TCO cannot reset this machine\n");
		return;
	}
	outs(port+Tcosts1, 1<<3);	/* timed out before: write 1 to clear */
	outs(port+Tcosts2, 1<<1);
	outs(port+Tcotmr, ins(port+Tcotmr) & ~0x3FF | Tcoticks);
	outs(port+Tcord, 1);
	outs(port+Tcocnt, ins(port+Tcocnt) & ~Tcohalt);
	tco = port;
	print("watchdog: TCO on, timer %d, cnt %#ux\n", ins(port+Tcotmr) & 0x3FF, ins(port+Tcocnt));
}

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

static u32int
reg(ulong o)
{
	if(vgascreen[0].mmio == nil)
		return ~0;
	return ((u32int*)vgascreen[0].mmio)[o/4];
}

/* the end of the messages before the hang, which nobody read */
static void
kmesgtail(void)
{
	char *p, *e, buf[129];
	int n;

	n = kmesg.n;
	e = kmesg.buf + n;
	p = n > Nkmesg? e - Nkmesg: kmesg.buf;
	out("kmesg:\n");
	while(p < e){
		n = e-p > sizeof buf-1? sizeof buf-1: e-p;
		memmove(buf, p, n);
		buf[n] = 0;
		out("%s", buf);
		p += n;
	}
	out("\n");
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
			out(" %.8lux", (ulong)v);
			if(++n%12 == 0)
				out("\n");
		}
	}
	if(n%12 != 0)
		out("\n");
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

	out("\nwatchdog: cpu%d: %s; ticks", m->machno, why);
	for(i = 0; i < conf.nmach; i++)
		out(" %lud", MACHP(i)->ticks);
	out("\n");
	for(i = 0; i < conf.nmach; i++){
		w = &wd[i];
		if(!w->answered){
			out("cpu%d: no answer: stuck in hardware; last irq %d splpc %.8lux\n",
				i, MACHP(i)->lastintr, (ulong)MACHP(i)->splpc);
			continue;
		}
		out("cpu%d: pc %#p%s if %d ilocks %d irq %d splpc %.8lux",
			i, w->pc, w->user? " user": "", (w->flags & 0x200) != 0,
			MACHP(i)->ilockdepth, MACHP(i)->lastintr, (ulong)MACHP(i)->splpc);
		if(w->up != nil)
			out(" %lud %s nlocks %d lock %.8lux ilock %.8lux",
				w->up->pid, w->up->text, w->up->nlocks,
				w->up->lastlock? (ulong)w->up->lastlock->pc: 0,
				w->up->lastilock? (ulong)w->up->lastilock->pc: 0);
		out("\n");
		if(!w->user)
			stack(i);
	}
	kmesgtail();
	out("igfx: render head %#ux tail %#ux acthd %#ux ipehr %#ux instdone %#ux eir %#ux\n",
		reg(0x2034), reg(0x2030), reg(0x2074), reg(0x2068), reg(0x206C), reg(0x20B0));
	out("igfx: blit head %#ux tail %#ux acthd %#ux ipehr %#ux; error %#ux\n",
		reg(0x22034), reg(0x22030), reg(0x22074), reg(0x22068), reg(0x40A0));
	out("watchdog: done%s\n", tco? ", the machine resets in half a minute": "");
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

	if(tco && m->machno == 0){
		if(active.exiting)
			tcooff();
		else if(!tcostop && !dead
		&& (alive == 0 || m->ticks - alive < Starved*HZ))
			outs(tco+Tcord, 1);
	}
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
	int i;

	while(waserror())
		;
	saveinit();
	tcoinit();
	for(;;){
		if(!stopped)
			alive = MACHP(0)->ticks;
		if(crumbson)
			for(i = 0; i < nelem(save); i++){
				save[i]->beat++;
				save[i]->time = seconds();
			}
		tsleep(&up->sleep, return0, nil, 1000);
	}
}

/*
 * a test: hang this processor, interrupts off (1), or stop wdproc (2),
 * or let the TCO timer run out for up to 90 s with all else well (3)
 */
void
watchdogtest(int how)
{
	if(how == 2){
		stopped = 1;
		return;
	}
	if(how == 3){
		tcostop = 1;
		tsleep(&up->sleep, return0, nil, 90*1000);
		tcostop = 0;
		print("watchdog: the TCO timer did not reset: sts %#ux %#ux\n",
			tco? ins(tco+Tcosts1): 0, tco? ins(tco+Tcosts2): 0);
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
