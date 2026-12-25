#include <u.h>
#include <libc.h>
#include <tos.h>
#include "dat.h"
#include "fns.h"

/*
 * The part of the Hyper-V interface (Microsoft's Hypervisor Top Level
 * Functional Specification) that saves Windows most of its exits: a page
 * from which it works out the time by itself, instead of reading the ACPI
 * timer, and timers that take fewer exits than the RTC.  There are no
 * hypercalls and no synthetic devices.
 *
 * The assist word stays 0, so the guest tells the end of every interrupt.
 * Setting its bit 0 would save that exit, but Windows clears the bit with a
 * plain BTR, not a locked one: whoever takes the bit back while the guest
 * runs cannot know whether the guest saw it set, and the end gets lost.
 */

int hyperv;

enum {
	GUESTOSID = 0x40000000,
	HYPERCALL,
	VPINDEX,
	REFCOUNT = 0x40000020,
	REFTSC,
	TSCFREQ,
	APICFREQ,
	EOIMSR = 0x40000070,
	ICRMSR,
	TPRMSR,
	ASSIST,
	SCONTROL = 0x40000080,
	SVERSION,
	SIEFP,
	SIMP,
	EOM,
	SINT0 = 0x40000090,
	STIMER0 = 0x400000b0,	/* config and count of each */

	NSINT = 16,
	NSTIMER = 4,

	ENABLE = 1,

	/* SINT */
	SMASK = 1<<16,
	SAUTOEOI = 1<<17,

	/* timer config */
	TPERIODIC = 1<<1,
	TAUTO = 1<<3,
	TDIRECT = 1<<12,

	/* messages */
	MSGSZ = 256,
	MSGTIMER = 0x80000010,
	MSGPENDING = 1<<0,
};

static uvlong osid, hypercall, reftsc, assist;
static uvlong tscscale;

static uvlong scontrol, siefp, simp;
static uvlong sint[NSINT];

typedef struct Stimer Stimer;
struct Stimer {
	uvlong config, count;
	uvlong next;	/* reference time */
	uvlong expired;	/* when the message to send was due */
	int pending;	/* message to send */
};
static Stimer stimer[NSTIMER];

/*
 * for any mode: no such hypercall.
 *	MOVL $2, AX; XORL DX, DX; RET
 */
static uchar nocall[] = { 0xb8, 2, 0, 0, 0, 0x31, 0xd2, 0xc3 };

/* high half of a product */
static uvlong
mulhi(uvlong a, uvlong b)
{
	uvlong al, ah, bl, bh, m, n;

	al = (u32int)a;
	ah = a >> 32;
	bl = (u32int)b;
	bh = b >> 32;
	m = ah * bl + (al * bl >> 32);
	n = al * bh + (u32int)m;
	return ah * bh + (m >> 32) + (n >> 32);
}

/* the reference time, in 100 ns units, as the guest gets it from its TSC */
static uvlong
reftime(void)
{
	uvlong t;

	cycles(&t);
	return mulhi(t - tscbase, tscscale);
}

void
hypervinit(void)
{
	uvlong r;
	int i;

	if(!hyperv)
		return;
	if(_tos->cyclefreq == 0){
		vmerror("no cycle counter: no hyper-v interface");
		hyperv = 0;
		return;
	}
	/* 10⁷ * 2⁶⁴ / cyclefreq */
	r = 10000000;
	for(i = 0; i < 64; i++){
		r <<= 1;
		tscscale <<= 1;
		if(r >= _tos->cyclefreq){
			r -= _tos->cyclefreq;
			tscscale |= 1;
		}
	}
	for(i = 0; i < NSINT; i++)
		sint[i] = SMASK;
	scontrol = ENABLE;	/* Windows takes it for granted */
}

int
hypervcpuid(u32int leaf, u32int *r)
{
	if(!hyperv)
		return 0;
	r[0] = r[1] = r[2] = r[3] = 0;
	switch(leaf){
	case 0x40000000:
		r[0] = 0x40000005;
		memmove(r + 1, "Microsoft Hv", 12);
		break;
	case 0x40000001:
		memmove(r, "Hv#1", 4);
		break;
	case 0x40000002:	/* version, as of Windows 10 */
		r[0] = 14393;
		r[1] = 10 << 16;
		break;
	case 0x40000003:	/* what there is */
		r[0] = 1<<1	/* REFCOUNT */
			| 1<<2	/* SCONTROL to SINT */
			| 1<<3	/* STIMER */
			| 1<<4	/* EOIMSR to ASSIST */
			| 1<<5	/* GUESTOSID, HYPERCALL */
			| 1<<6	/* VPINDEX */
			| 1<<9	/* REFTSC */
			| 1<<11;	/* TSCFREQ, APICFREQ */
		r[3] = 1<<8;	/* the last again */
		break;
	case 0x40000004:	/* what to use */
		r[0] = 1<<3	/* EOIMSR and so on */
			| 1<<5;	/* no watchdogs */
		r[1] = -1;	/* never report long spins */
		break;
	case 0x40000005:	/* processors */
		r[0] = 1;
		r[1] = 1;
		break;
	default:
		return 0;
	}
	return 1;
}

static void *
page(uvlong v)
{
	void *p;

	if((v & ENABLE) == 0)
		return nil;
	p = gptr(v & ~0xfffULL, BY2PG);
	if(p == nil)
		vmerror("hyper-v: no memory at %#ullx", v & ~0xfffULL);
	return p;
}

int
hypervautoeoi(int v)
{
	int i;

	if((scontrol & ENABLE) != 0)
		for(i = 0; i < NSINT; i++)
			if((sint[i] & (0xff|SMASK|SAUTOEOI)) == (v|SAUTOEOI))
				return 1;
	return 0;
}

/* send timer i's message, or leave word that there is one */
static void
stimersend(int i)
{
	Stimer *t;
	uchar *p;
	int s;

	t = &stimer[i];
	s = t->config >> 16 & 15;
	if((scontrol & ENABLE) == 0 || (p = page(simp)) == nil)
		return;
	p += s * MSGSZ;
	if(GET32(p, 0) != 0){
		/*
		 * Still unread.  The guest should tell when it is, but may
		 * have looked just before; the interrupt makes it look again.
		 */
		PUT8(p, 5, GET8(p, 5) | MSGPENDING);
		if((sint[s] & SMASK) == 0)
			apicmsg(sint[s] & 0xff);
		return;
	}
	t->pending = 0;
	memset(p, 0, MSGSZ);
	PUT8(p, 4, 24);		/* size of what follows the header */
	PUT32(p, 16, i);
	PUT64(p, 24, t->expired);
	PUT64(p, 32, reftime());
	PUT32(p, 0, MSGTIMER);
	if((sint[s] & SMASK) == 0)
		apicmsg(sint[s] & 0xff);
}

static void
stimerwait(Stimer *t, uvlong now)
{
	settimer(nanosec() + (t->next > now ? (t->next - now) * 100 : 0));
}

static void
stimerset(Stimer *t)
{
	uvlong now;

	t->pending = 0;
	if((t->config & ENABLE) == 0)
		return;
	now = reftime();
	t->next = t->count;
	if((t->config & TPERIODIC) != 0)
		t->next += now;
	stimerwait(t, now);
}

void
hypervadvance(void)
{
	Stimer *t;
	uvlong now;

	for(t = stimer; t < stimer + NSTIMER; t++){
		if((t->config & ENABLE) == 0)
			continue;
		now = reftime();
		if(t->next <= now){
			t->expired = t->next;
			t->pending = 1;
			if((t->config & TPERIODIC) != 0){
				/* one message for missed periods */
				t->next += t->count;
				if(t->next <= now)
					t->next = now + t->count - (now - t->next) % t->count;
			}else
				t->config &= ~ENABLE;
			stimersend(t - stimer);
		}
		if((t->config & ENABLE) != 0)
			stimerwait(t, now);
	}
}

static void
stimermsr(int rd, int n, uvlong *val)
{
	Stimer *t;

	t = &stimer[n / 2];
	if(rd){
		*val = n & 1 ? t->count : t->config;
		return;
	}
	if(n & 1){
		t->count = *val;
		if(t->count == 0)
			t->config &= ~ENABLE;
		else if((t->config & TAUTO) != 0)
			t->config |= ENABLE;
	}else{
		t->config = *val & ~TDIRECT;
		if((t->config >> 16 & 15) == 0 || t->count == 0)
			t->config &= ~ENABLE;
	}
	stimerset(t);
}

int
hypervmsr(int rd, u32int n, uvlong *val)
{
	uchar *p;
	int i;

	if(!hyperv)
		return 0;
	if(n >= SINT0 && n < SINT0 + NSINT){
		if(rd) *val = sint[n - SINT0];
		else sint[n - SINT0] = *val;
		return 1;
	}
	if(n >= STIMER0 && n < STIMER0 + 2*NSTIMER){
		stimermsr(rd, n - STIMER0, val);
		return 1;
	}
	switch(n){
	case SCONTROL:
		if(rd) *val = scontrol;
		else scontrol = *val;
		break;
	case SVERSION:
		if(rd) *val = 1;
		break;
	case SIEFP:
		if(rd) *val = siefp;
		else siefp = *val;
		if(!rd && (p = page(siefp)) != nil)
			memset(p, 0, BY2PG);
		break;
	case SIMP:
		if(rd) *val = simp;
		else simp = *val;
		if(!rd && (p = page(simp)) != nil)
			memset(p, 0, BY2PG);
		break;
	case EOM:
		if(rd){
			*val = 0;
			break;
		}
		for(i = 0; i < NSTIMER; i++)
			if(stimer[i].pending)
				stimersend(i);
		break;
	case GUESTOSID:
		if(rd) *val = osid;
		else osid = *val;
		break;
	case HYPERCALL:
		if(rd){
			*val = hypercall;
			break;
		}
		hypercall = *val;
		if(p = page(hypercall), p != nil)
			memmove(p, nocall, sizeof(nocall));
		break;
	case VPINDEX:
		if(rd) *val = 0;
		break;
	case REFCOUNT:
		if(rd) *val = reftime();
		break;
	case REFTSC:
		if(rd){
			*val = reftsc;
			break;
		}
		reftsc = *val;
		if(p = page(reftsc), p != nil){
			memset(p, 0, BY2PG);
			PUT64(p, 8, tscscale);
			PUT64(p, 16, 0);	/* offset */
			PUT32(p, 0, 1);		/* sequence: valid */
		}
		break;
	case TSCFREQ:
		if(rd) *val = _tos->cyclefreq;
		break;
	case APICFREQ:
		if(rd) *val = apicfreq();
		break;
	case EOIMSR:
	case ICRMSR:
	case TPRMSR:
		*val = apicmsr(!rd, n - EOIMSR, *val);
		break;
	case ASSIST:
		if(rd){
			*val = assist;
			break;
		}
		assist = *val;
		if(p = page(assist), p != nil)
			memset(p, 0, BY2PG);
		break;
	default:
		return 0;
	}
	return 1;
}
