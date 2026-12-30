/*
 * The processors' clocks: /dev/cpuclock tells how fast each runs
 * and what holds it back, and sets it.  A timer on every processor
 * looks at that processor's own registers; it runs from the first
 * use of the file.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/error.h"

enum {
	/* model specific registers */
	Platinfo	= 0xCE,		/* ratios: plain top 15:8, lowest 47:40 */
	Mperf		= 0xE7,		/* counts at the plain top clock, unless idle */
	Aperf		= 0xE8,		/* counts at the present clock, unless idle */
	Perfctl		= 0x199,	/* ratio asked for, 15:8 */
	Duty		= 0x19A,	/* clock held still part of the time */
	Therm		= 0x19C,	/* the processor's temperature and limits */
	Miscenable	= 0x1A0,
	Turbo		= 0x1AD,	/* highest ratio with one core busy, 7:0 */
	Pkgtherm	= 0x1B1,	/* as Therm, for all of the chip */
	Hwpenable	= 0x770,

	Noturbo		= 1<<6,		/* Miscenable's high half */
	Speedstep	= 1<<16,	/* Miscenable's low half */

	Period		= 500,		/* ms between looks */
};

typedef struct Clk Clk;
struct Clk {
	Timer;
	uvlong	mperf;
	uvlong	aperf;

	/* the reading */
	int	mhz;
	int	busy;			/* percent */
	int	asked;			/* ratio, 0 not known */
	int	duty;
	ulong	limits;			/* Therm or'ed with Pkgtherm */

	int	first;			/* ratio asked for before us */
};

static struct {
	QLock;
	int	started;
	int	ratio;			/* asked for, 0 as the firmware did */

	/* ratios, 0 if the clock can't be set */
	int	lo;
	int	plain;
	int	hi;
} ctl;

static Clk clks[MAXMACH];

enum {
	Limits	= 1<<0 | 1<<2 | 1<<4 | 1<<10 | 1<<12,	/* those below */
	Dutyon	= 0x10,					/* in Duty */
};

static struct {
	ulong	bit;
	char	*name;
} limits[] = {
	1<<0,	"heat",
	1<<2,	"prochot",		/* by the chip or the board */
	1<<4,	"critical",
	1<<10,	"power",
	1<<12,	"current",
};

static uvlong
msr(int r)
{
	vlong v;

	if(rdmsr(r, &v) < 0)
		return 0;
	return v;
}

static int
mhzof(int ratio)
{
	return ratio * m->cpumhz / ctl.plain;
}

static void
setratio(int ratio)
{
	uvlong v;

	v = msr(Perfctl);
	if((v>>8 & 0xFF) != ratio)
		wrmsr(Perfctl, v & ~0xFF00ULL | ratio<<8);
}

/* on each processor, every Period ms */
static void
clktick(Ureg*, Timer *t)
{
	Clk *c;
	uvlong mperf, aperf;

	c = t->ta;
	mperf = msr(Mperf);
	aperf = msr(Aperf);
	if(mperf != c->mperf)
		c->mhz = m->cpumhz * (aperf - c->aperf) / (mperf - c->mperf);
	c->mperf = mperf;
	c->aperf = aperf;

	/*
	 * As in /dev/sysstat.  Mperf doesn't tell: an idle processor
	 * is awake while others have work waiting.
	 */
	c->busy = 0;
	if(m->perf.period > m->perf.avg_inidle)
		c->busy = 100 - 100ULL*m->perf.avg_inidle/m->perf.period;

	if(ctl.plain == 0)
		return;
	c->asked = msr(Perfctl)>>8 & 0xFF;
	c->duty = msr(Duty) & 0x1F;
	c->limits = msr(Therm) | msr(Pkgtherm);

	/* the firmware may have changed it */
	if(ctl.ratio != 0)
		setratio(ctl.ratio);
}

/* go to processor i */
static void
runon(int i)
{
	procwired(up, i);
	sched();
}

static void
start(void)
{
	int i, wired;
	Clk *c;

	qlock(&ctl);
	if(ctl.started){
		qunlock(&ctl);
		return;
	}
	wired = up->wired;
	for(i = 0; i < conf.nmach; i++){
		runon(i);
		c = &clks[i];
		c->first = msr(Perfctl)>>8 & 0xFF;
		c->mperf = msr(Mperf);
		c->aperf = msr(Aperf);
		c->tmode = Tperiodic;
		c->tns = Period*1000000LL;
		c->tf = clktick;
		c->ta = c;
		timeradd(c);
	}
	up->wired = wired;
	sched();
	ctl.started = 1;
	qunlock(&ctl);

	/* for the first reading */
	tsleep(&up->sleep, return0, nil, Period+20);
}

static long
clkread(Chan*, void *a, long n, vlong off)
{
	char *buf, *p, *e;
	Clk *c;
	int i, j, size;

	start();
	size = (conf.nmach+2) * 100;
	p = buf = smalloc(size);
	e = p + size;
	for(i = 0; i < conf.nmach; i++){
		c = &clks[i];
		p = seprint(p, e, "core %d mhz %d", i, c->mhz);
		if(ctl.plain != 0)
			p = seprint(p, e, " asked %d", mhzof(c->asked));
		p = seprint(p, e, " busy %d%%", c->busy);
		if(ctl.plain != 0){
			if(c->limits & Limits || c->duty & Dutyon)
				p = seprint(p, e, " lim");
			for(j = 0; j < nelem(limits); j++)
				if(c->limits & limits[j].bit)
					p = seprint(p, e, " %s", limits[j].name);
			if(c->duty & Dutyon)
				p = seprint(p, e, " duty");
		}
		p = seprint(p, e, "\n");
	}
	if(ctl.plain != 0){
		p = seprint(p, e, "range low %d base %d boost %d\n",
			mhzof(ctl.lo), mhzof(ctl.plain), mhzof(ctl.hi));
		if(ctl.ratio != 0)
			seprint(p, e, "ctl %d\n", mhzof(ctl.ratio));
		else
			seprint(p, e, "ctl firmware\n");
	}
	n = readstr(off, a, n, buf);
	free(buf);
	return n;
}

/* on all processors; 0 is what was asked for before us */
static void
setclock(int ratio)
{
	int i, wired;

	qlock(&ctl);
	ctl.ratio = ratio;
	wired = up->wired;
	for(i = 0; i < conf.nmach; i++){
		runon(i);
		setratio(ratio != 0? ratio: clks[i].first);
	}
	up->wired = wired;
	sched();
	qunlock(&ctl);
}

static long
clkwrite(Chan*, void *a, long n, vlong)
{
	char buf[32], *p;
	int r;

	if(ctl.plain == 0)
		error("this processor's clock can't be set");
	if(n >= sizeof buf)
		error(Ebadctl);
	memmove(buf, a, n);
	buf[n] = 0;
	if((p = strchr(buf, '\n')) != nil)
		*p = 0;

	start();
	if(strcmp(buf, "ctl firmware") == 0){
		setclock(0);
		return n;
	}
	if(strncmp(buf, "ctl ", 4) != 0)
		error(Ebadctl);
	r = strtol(buf+4, &p, 10);
	if(p == buf+4 || *p != 0 || r <= 0)
		error(Ebadctl);
	if(r > mhzof(ctl.hi))
		r = mhzof(ctl.hi);
	r = (r*ctl.plain + m->cpumhz/2) / m->cpumhz;
	if(r < ctl.lo)
		r = ctl.lo;
	setclock(r);
	return n;
}

/*
 * Intel's Core processors since Nehalem: the clock is a ratio of
 * a fixed one, and the chip sees to the voltage.
 */
static void
findratios(void)
{
	uvlong info, misc;
	int plain, lo, hi;

	if(strcmp(m->cpuidid, "GenuineIntel") != 0 || m->cpuidfamily != 6)
		return;
	switch(m->cpuidmodel){
	case 0x37:	/* Atoms, with the voltage in Perfctl */
	case 0x4A:
	case 0x4C:
	case 0x4D:
	case 0x5A:
	case 0x5D:
		return;
	}
	if(msr(Hwpenable) & 1)
		return;		/* the chip sets its clock by itself */
	info = msr(Platinfo);
	plain = info>>8 & 0xFF;
	lo = info>>40 & 0xFF;
	hi = msr(Turbo) & 0xFF;
	misc = msr(Miscenable);
	if(plain == 0 || lo == 0 || lo > plain || (misc & Speedstep) == 0)
		return;
	if(hi < plain || (misc>>32 & Noturbo) != 0)
		hi = plain;
	ctl.lo = lo;
	ctl.hi = hi;
	ctl.plain = plain;
}

void
cpuclocklink(void)
{
	ulong regs[4];

	cpuid(0, 0, regs);
	if(regs[0] < 6)
		return;
	cpuid(6, 0, regs);
	if((regs[2] & 1) == 0)
		return;		/* no Aperf, Mperf */
	findratios();
	addarchfile("cpuclock", 0664, clkread, clkwrite);
}
