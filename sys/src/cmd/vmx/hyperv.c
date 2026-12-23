#include <u.h>
#include <libc.h>
#include <tos.h>
#include "dat.h"
#include "fns.h"

/*
 * The part of the Hyper-V interface (Microsoft's Hypervisor Top Level
 * Functional Specification) that saves Windows most of its exits: a page
 * from which it works out the time by itself, instead of reading the ACPI
 * timer, and a word that saves it telling the local APIC the end of each
 * interrupt.  There are no hypercalls and no synthetic devices.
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

	ENABLE = 1,
};

static uvlong osid, hypercall, reftsc, assist;
static uvlong tscbase, tscscale;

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
	/* the guest's TSC has to go on while we handle an exit */
	cycles(&tscbase);
	rset("tscoffset", -tscbase);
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
hypervmsr(int rd, u32int n, uvlong *val)
{
	uchar *p;

	if(!hyperv)
		return 0;
	switch(n){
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
		p = page(assist);
		if(p != nil)
			memset(p, 0, BY2PG);
		apicassist((u32int*)p);
		break;
	default:
		return 0;
	}
	return 1;
}
