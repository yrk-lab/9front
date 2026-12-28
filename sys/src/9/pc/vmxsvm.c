#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "ureg.h"

#include "vmx.h"

/* AMD's SVM, for vmx(3) */

typedef struct Vmcb Vmcb;
typedef struct Vseg Vseg;
typedef struct Svm Svm;

extern void svmrun(Ureg*, uintptr, uintptr);

enum {
	VMCR = 0xc0010114,
		SVMDIS = 1<<4,
	HSAVE = 0xc0010117,

	EferSCE = 1<<0,
	EferLME = 1<<8,
	EferLMA = 1<<10,
	EferNXE = 1<<11,
	EferSVME = 1<<12,

	/* CPUID 8000000a DX */
	NPT = 1<<0,
	NRIPS = 1<<3,
	FLUSHASID = 1<<6,
	DECODE = 1<<7,

	/* Vmcb.icr, idr: reads of register n are bit n, writes bit n+16 */
	ICR8 = 1<<8 | 1<<24,
	IDR = ~0,

	/* Vmcb.i1 */
	IINTR = 1<<0,
	INMI = 1<<1,
	ISMI = 1<<2,
	IINIT = 1<<3,
	IVINTR = 1<<4,
	ICPUID = 1<<18,
	IRSM = 1<<19,
	IINVD = 1<<22,
	IHLT = 1<<24,
	IINVLPGA = 1<<26,
	IIO = 1<<27,
	IMSR = 1<<28,
	ISHUTDOWN = 1<<31,

	/* Vmcb.i2 */
	IVMRUN = 1<<0,
	IVMMCALL = 1<<1,
	IVMLOAD = 1<<2,
	IVMSAVE = 1<<3,
	ISTGI = 1<<4,
	ICLGI = 1<<5,
	ISKINIT = 1<<6,
	IRDTSCP = 1<<7,
	IMONITOR = 1<<10,
	IMWAIT = 1<<11,
	IMWAITC = 1<<12,
	IXSETBV = 1<<13,

	/* Vmcb.tlb */
	FLUSHALL = 1,
	FLUSHTHIS = 3,

	/* Vmcb.vintr */
	VIRQ = 1<<8,
	VIGNTPR = 1<<20,
	VMASKING = 1<<24,

	SHADOW = 1<<0,	/* Vmcb.shadow: after STI or MOV SS */

	FlagTF = 1<<8,

	DR6ONES = 0xffff0ff0,
	DR6BS = 1<<14,

	/* the guest's page tables, seen as the host's (the PTE names are the 386's) */
	NPP = 1<<0,
	NPW = 1<<1,
	NPU = 1<<2,
	NPWT = 1<<3,
	NPCD = 1<<4,
	NPPAT = 1<<7,
};

struct Vseg {
	u16int	sel;
	u16int	attr;
	u32int	limit;
	uvlong	base;
};

/* the order of Vmcb.seg */
enum { Ves, Vcs, Vss, Vds, Vfs, Vgs, Vgdtr, Vldtr, Vidtr, Vtr, };

/* the virtual machine control block, the processor's */
struct Vmcb {
	u32int	icr;
	u32int	idr;
	u32int	iexc;
	u32int	i1;
	u32int	i2;
	uchar	pad0[0x40-0x14];
	uvlong	iopm;
	uvlong	msrpm;
	uvlong	tscoffset;
	u32int	asid;
	u32int	tlb;
	uvlong	vintr;
	uvlong	shadow;
	uvlong	code;
	uvlong	info1;
	uvlong	info2;
	uvlong	idtvec;
	uvlong	np;
	uchar	pad1[0xa8-0x98];
	uvlong	event;
	uvlong	ncr3;
	uvlong	lbr;
	uvlong	clean;
	uvlong	nrip;
	uchar	pad2[0x400-0xd0];

	Vseg	seg[10];
	uchar	pad3[0x4cb-0x4a0];
	uchar	cpl;
	u32int	pad4;
	uvlong	efer;
	uchar	pad5[0x548-0x4d8];
	uvlong	cr4;
	uvlong	cr3;
	uvlong	cr0;
	uvlong	dr7;
	uvlong	dr6;
	uvlong	rflags;
	uvlong	rip;
	uchar	pad6[0x5d8-0x580];
	uvlong	rsp;
	uchar	pad7[0x5f8-0x5e0];
	uvlong	rax;
	uvlong	star;
	uvlong	lstar;
	uvlong	cstar;
	uvlong	sfmask;
	uvlong	kernelgsbase;
	uvlong	sysentercs;
	uvlong	sysenteresp;
	uvlong	sysentereip;
	uvlong	cr2;
	uchar	pad8[0x668-0x648];
	uvlong	pat;
	uvlong	debugctl;
	uchar	pad9[0x1000-0x678];
};

struct Svm {
	Vmcb;	/* page aligned */
	Timer	tick;
	u32int	traps;	/* exceptions that exit, but for a step */
	int	stepped;	/* the exit is the end of a step */
	int	guesttf;	/* TF is the guest's own, not for a step */
};
#define SVM(vmx) ((Svm*)(vmx)->hw)

static u32int feat;
static u32int nasid;
static uchar *iopm;	/* 3 pages: every port exits */
static uchar *msrpm;	/* 2 pages */

/* let the guest at an MSR that VMLOAD and VMSAVE switch */
static void
msrallow(u32int msr)
{
	u32int i;

	i = (msr & 0x1fff) * 2;
	if(msr >= 0xc0000000)
		i += 0x800*8;
	msrpm[i/8] &= ~(3 << i%8);
}

static int
svmprobe(void)
{
	ulong regs[4];
	vlong msr;

	cpuid(0x80000000, 0, regs);
	if(regs[0] < 0x8000000a || regs[0] >= 0x80010000)
		return 0;
	cpuid(0x80000001, 0, regs);
	if((regs[2] & 1<<2) == 0)
		return 0;
	/* check if disabled by BIOS */
	if(rdmsr(VMCR, &msr) < 0 || (msr & SVMDIS) != 0)
		return 0;
	cpuid(0x8000000a, 0, regs);
	nasid = regs[1];
	feat = regs[3];
	if((feat & NPT) == 0 || nasid < 2)
		return 0;

	iopm = mallocalign(5*BY2PG, BY2PG, 0, 0);
	if(iopm == nil)
		return 0;
	memset(iopm, 0xff, 5*BY2PG);
	msrpm = iopm + 3*BY2PG;
	msrallow(Star);
	msrallow(Lstar);
	msrallow(Cstar);
	msrallow(Sfmask);
	msrallow(FSbase);
	msrallow(GSbase);
	msrallow(KernelGSbase);
	return 1;
}

static void
svmon(void)
{
	vlong efer;

	if(rdmsr(Efer, &efer) < 0 || wrmsr(Efer, efer | EferSVME) < 0)
		error("cannot enable SVM");
	if(wrmsr(HSAVE, PADDR(vmxmach->hw)) < 0)
		error("cannot set the host save area");
}

static void
svmoff(void)
{
	vlong efer;

	wrmsr(HSAVE, 0);
	if(rdmsr(Efer, &efer) >= 0)
		wrmsr(Efer, efer & ~EferSVME);
}

/*
 * Every exit runs the guest's process, which looks for commands and
 * interrupts posted meanwhile: nothing else tells the guest's cpu about
 * them, so have it interrupted every ms.
 */
static void
svmtick(Ureg*, Timer*)
{
}

static void
svminit(Vmx *vmx)
{
	Svm *v;
	int i;

	v = SVM(vmx);
	memset(v, 0, sizeof(*v));
	v->tick.tmode = Trelative;
	v->tick.tns = 1000000;
	v->tick.tf = svmtick;

	/* else CR8 is the host's: the guest could shut out its interrupts */
	v->icr = ICR8;
	v->idr = IDR;
	v->traps = 1<<18|1<<1;
	v->i1 = IINTR | INMI | ISMI | IINIT | IVINTR | ICPUID | IRSM | IINVD |
		IHLT | IINVLPGA | IIO | IMSR | ISHUTDOWN;
	v->i2 = IVMRUN | IVMMCALL | IVMLOAD | IVMSAVE | ISTGI | ICLGI | ISKINIT |
		IRDTSCP | IMONITOR | IMWAIT | IMWAITC | IXSETBV;
	v->iopm = PADDR(iopm);
	v->msrpm = PADDR(msrpm);
	v->asid = vmx->index + 1;
	if(v->asid >= nasid)
		v->asid = nasid - 1;	/* shared, see svmprep */
	v->np = 1;
	v->ncr3 = PADDR(vmx->pml4);

	for(i = Ves; i <= Vgs; i++){
		v->seg[i].attr = (SEGG|SEGB|SEGP|SEGPL(0)|SEGDATA|SEGW) >> 12 & 0xf00 |
			(SEGP|SEGPL(0)|SEGDATA|SEGW) >> 8 & 0xff | 1;
		v->seg[i].limit = -1;
	}
	v->seg[Vcs].attr = (SEGG|SEGD) >> 12 & 0xf00 |
		(SEGP|SEGPL(0)|SEGEXEC|SEGR) >> 8 & 0xff | 1;
	v->seg[Vtr].attr = (SEGTSS|SEGPL(0)|SEGP) >> 8 & 0xff | 2;
	v->seg[Vtr].limit = 0xffff;
	v->efer = EferSVME;
	v->cr0 = 0x31;
	v->pat = 0x0007040600070406ULL;
	v->dr7 = 0x400;

	cycles(&vmx->tscoffset);
	vmx->tscoffset = -vmx->tscoffset;	/* start at 0 */
	v->tscoffset = vmx->tscoffset;

	up->vmx = vmx;
	vmxprocrestore(up);
}

static void
svmfini(Vmx *vmx)
{
	timerdel(&SVM(vmx)->tick);
}

static void
updatelma(Vmcb *v)
{
	v->efer &= ~EferLMA;
	if((v->efer & EferLME) != 0 && (v->cr0 & 1<<31) != 0)
		v->efer |= EferLMA;
}

/*
 * Segment attributes: VT-x has the descriptor's bits where they are there,
 * and bit 16 for an unusable segment, SVM has them without the gap.
 */
static u32int
perm(Vmcb *v, int i)
{
	u32int a;

	a = v->seg[i].attr;
	a = a & 0xff | (a & 0xf00) << 4;
	if(i == Vss)
		a = a & ~0x60 | v->cpl << 5;
	if((a & 0x80) == 0)
		a |= 1<<16;
	return a;
}

static void
setperm(Vmcb *v, int i, u32int a)
{
	if((a & 1<<16) != 0)
		a &= ~0x80;
	v->seg[i].attr = a & 0xff | a >> 4 & 0xf00;
	if(i == Vss)
		v->cpl = a >> 5 & 3;
}

static uchar segs[] = {
	[Rcs/4]		Vcs,
	[Rds/4]		Vds,
	[Res/4]		Ves,
	[Rfs/4]		Vfs,
	[Rgs/4]		Vgs,
	[Rss/4]		Vss,
	[Rtr/4]		Vtr,
	[Rldtr/4]	Vldtr,
};

/* where registers are that need nothing done, by number */
static uvlong*
svmreg(Vmcb *v, int r)
{
	switch(r){
	case Rgdtrbase:	return &v->seg[Vgdtr].base;
	case Ridtrbase:	return &v->seg[Vidtr].base;
	case Rcr0real:	return &v->cr0;
	case Rcr3:	return &v->cr3;
	case Rcr4real:	return &v->cr4;
	case Rpat:	return &v->pat;
	case Rsysentercs:	return &v->sysentercs;
	case Rsysenteresp:	return &v->sysenteresp;
	case Rsysentereip:	return &v->sysentereip;
	case Rdr7:	return &v->dr7;
	}
	return nil;
}

static void svmexit(Vmx*, VmExit*);

static uvlong
svmgetreg(Vmx *vmx, int r)
{
	Svm *v;
	Vseg *s;
	uvlong *p;
	VmExit x;

	v = SVM(vmx);
	if(r >= Rcs && r <= Rldtrperm){
		s = &v->seg[segs[r/4]];
		switch(r & 3){
		case Rcs & 3:	return s->sel;
		case Rcsbase & 3:	return s->base;
		case Rcslimit & 3:	return s->limit;
		default:	return perm(v, segs[r/4]);
		}
	}
	if((p = svmreg(v, r)) != nil)
		return *p;
	memset(&x, 0, sizeof(x));
	if(r >= Rexreason && r <= Rexpa)
		svmexit(vmx, &x);
	switch(r){
	case Rgdtrlimit:	return v->seg[Vgdtr].limit;
	case Ridtrlimit:	return v->seg[Vidtr].limit;
	/* no part of CR0 and CR4 is kept from the guest */
	case Rcr0fake:	return v->cr0;
	case Rcr4fake:	return v->cr4;
	case Refer:	return v->efer & ~EferSVME;
	case Rtscoffset:	return vmx->tscoffset;
	case Rexreason:	return x.reason;
	case Rexqual:	return x.qual;
	case Rexintrinfo:	return x.intr;
	case Rexintrcode:	return x.code;
	case Rexinstrlen:	return x.ilen;
	case Rexva:	return x.va;
	case Rexpa:	return x.pa;
	case Ridtvecinfo:	return (u32int)v->idtvec;
	case Ridtveccode:	return v->idtvec >> 32;
	}
	return 0;
}

static void
svmsetreg(Vmx *vmx, int r, uvlong val)
{
	Svm *v;
	Vseg *s;
	uvlong *p;

	v = SVM(vmx);
	if(r >= Rcs && r <= Rldtrperm){
		s = &v->seg[segs[r/4]];
		switch(r & 3){
		case Rcs & 3:	s->sel = val; break;
		case Rcsbase & 3:	s->base = val; break;
		case Rcslimit & 3:	s->limit = val; break;
		default:	setperm(v, segs[r/4], val);
		}
		return;
	}
	if(r == Rdr7)
		val = vmx->dr[7] = (u32int)val;
	if((p = svmreg(v, r)) != nil)
		*p = val;
	switch(r){
	case Rgdtrlimit:
		v->seg[Vgdtr].limit = val;
		break;
	case Ridtrlimit:
		v->seg[Vidtr].limit = val;
		break;
	case Refer:
		v->efer = val | EferSVME;
		/* fall through */
	case Rcr0real:
		updatelma(v);
		break;
	case Rtscoffset:
		vmx->tscoffset = v->tscoffset = val;
		break;
	}
}

static void
svmextrap(Vmx *vmx, u32int v)
{
	SVM(vmx)->traps = v;
}

/*
 * An entry of the host's kind for a VmMem's attributes, which are EPT's.
 * The memory type comes together with the one the guest chooses; there
 * is none that overrules it, and none for write protected.
 */
static uvlong
svmmapbits(int attr)
{
	uvlong b;

	if((attr & 7) == 0)
		return 0;
	b = NPP | NPU;
	if((attr & 2) != 0)
		b |= NPW;
	if((attr & 4) == 0)
		b |= PTENOEXEC;
	switch(attr >> 3 & 7){
	case 0:	/* uc */
		b |= NPWT | NPCD;
		break;
	case 1:	/* wc */
		b |= PATWC & 1 ? NPWT : 0;
		b |= PATWC & 2 ? NPCD : 0;
		b |= PATWC & 4 ? NPPAT : 0;
		break;
	case 4:	/* wt */
	case 5:	/* wp */
		b |= NPWT;
		break;
	}
	return b;
}

static int
svmcanintr(Vmx *vmx)
{
	return (SVM(vmx)->shadow & SHADOW) == 0;
}

static void
svmprep(Vmx *vmx, VmIntr *ev, int window)
{
	Svm *v;
	u32int info;

	v = SVM(vmx);
	v->event = 0;
	if(ev != nil){
		info = ev->info;
		switch(info >> 8 & 7){
		case 6:	/* INT3, INTO: SVM's exceptions */
			info = info & ~(7<<8) | 3<<8;
			/* fall through */
		case 4:	/* INT n */
			/* they return to the next instruction */
			vmx->ureg.pc += ev->ilen;
			v->nrip = vmx->ureg.pc;
			break;
		}
		v->event = info;
		if((info & 1<<11) != 0)
			v->event |= (uvlong)ev->code << 32;
	}
	v->vintr = VMASKING;
	if(window)
		v->vintr |= VIRQ | VIGNTPR | 15<<16;

	v->tlb = 0;
	if((vmx->onentry & FLUSH) != 0 || vmx->index + 1 >= nasid)
		v->tlb = (feat & FLUSHASID) != 0 ? FLUSHTHIS : FLUSHALL;

	v->rip = vmx->ureg.pc;
	v->rsp = vmx->ureg.sp;
	v->rflags = vmx->ureg.flags;
	v->rax = vmx->ureg.ax;
	v->cr2 = vmx->cr2;
	v->dr6 = DR6ONES;
	v->iexc = v->traps;
	v->guesttf = 1;
	if((vmx->onentry & STEP) != 0){
		v->guesttf = (v->rflags & FlagTF) != 0;
		v->rflags |= FlagTF;
		v->iexc |= 1<<1;
	}
}

static int
svmrunguest(Vmx *vmx)
{
	Svm *v;

	v = SVM(vmx);
	if(v->tick.tt == nil)
		timeradd(&v->tick);
	svmrun(&vmx->ureg, PADDR(v), PADDR(vmxmach->hw + BY2PG));
	return 0;
}

/* an exception from here, in the instruction that exited */
static void
except(Vmx *vmx, int n, int haserr)
{
	vmx->exc.info = 1<<31 | haserr<<11 | 3<<8 | n;
	vmx->exc.code = 0;
	vmx->exc.ilen = 0;
	vmx->onentry |= POSTEX;
}

/*
 * EFER goes with the processor's own SVME, so the guest gets at it here.
 */
static void
efer(Vmx *vmx)
{
	Svm *v;
	uvlong val, old;

	v = SVM(vmx);
	old = v->efer & ~EferSVME;
	if(v->info1 == 0){
		vmx->ureg.ax = (u32int)old;
		vmx->ureg.dx = old >> 32;
	}else{
		val = (uvlong)vmx->ureg.dx << 32 | (u32int)vmx->ureg.ax;
		if((val & ~(EferSCE|EferLME|EferLMA|EferNXE)) != 0
		|| (v->cr0 & 1<<31) != 0 && ((val ^ old) & EferLME) != 0){
			except(vmx, 13, 1);
			return;
		}
		v->efer = val | EferSVME;
		updatelma(v);
	}
	vmx->ureg.pc += 2;
	v->shadow = 0;
	if((vmx->onentry & STEP) != 0)
		v->stepped = 1;
}

static int
svmhostexit(Vmx *vmx)
{
	Svm *v;

	v = SVM(vmx);
	vmx->ureg.pc = v->rip;
	vmx->ureg.sp = v->rsp;
	vmx->ureg.flags = v->rflags;
	if(!v->guesttf)
		vmx->ureg.flags &= ~FlagTF;
	vmx->ureg.ax = v->rax;
	vmx->cr2 = v->cr2;
	v->stepped = 0;
	switch(v->code){
	case 0x41:	/* #DB */
		if((vmx->onentry & STEP) != 0 && !v->guesttf
		&& ((v->dr6 ^ DR6ONES) & 0xe00f) == DR6BS)
			v->stepped = 1;
		return 0;
	case 0x60:	/* external interrupt */
	case 0x61:	/* NMI */
	case 0x62:	/* SMI */
	case 0x63:	/* INIT */
	case 0x64:	/* IRQ window */
		return 1;
	case 0x7c:	/* RDMSR, WRMSR */
		if((u32int)vmx->ureg.cx != Efer)
			return 0;
		efer(vmx);
		return !v->stepped;
	case 0x7a:	/* INVLPGA */
	case 0x80:	/* VMRUN */
	case 0x82:	/* VMLOAD */
	case 0x83:	/* VMSAVE */
	case 0x84:	/* STGI */
	case 0x85:	/* CLGI */
	case 0x86:	/* SKINIT */
	case 0x87:	/* RDTSCP */
		except(vmx, 6, 0);
		return 1;
	}
	return 0;
}

/* length of the instruction that exited: n if the processor doesn't say */
static u32int
ilen(Vmcb *v, u32int n)
{
	if((feat & NRIPS) != 0)
		return v->nrip - v->rip;
	return n;
}

/*
 * The exit in VT-x's terms.  Moves to and from CR8 and debug registers
 * have length 0 if the processor doesn't decode them: vmx(1) does then.
 */
static void
svmexit(Vmx *vmx, VmExit *x)
{
	Svm *v;
	int c;

	v = SVM(vmx);
	c = v->code;
	if(v->stepped){
		x->reason = 37;
		return;
	}
	if(c >= 0x40 && c < 0x60){
		x->reason = 0;
		x->intr = 1<<31 | 3<<8 | c - 0x40;
		switch(c - 0x40){
		case 1:
			x->qual = (v->dr6 ^ DR6ONES) & 0xe00f;
			break;
		case 14:
			x->qual = v->info2;
			/* fall through */
		case 8:
		case 10:
		case 11:
		case 12:
		case 13:
		case 17:
			x->intr |= 1<<11;
			x->code = v->info1;
			break;
		}
		return;
	}
	if(c >= 0x20 && c < 0x40){
		x->reason = 29;
		x->qual = c & 7 | (v->info1 & 15) << 8;
		if(c < 0x30)
			x->qual |= 1<<4;
		if((feat & (DECODE|NRIPS)) == (DECODE|NRIPS))
			x->ilen = ilen(v, 0);
		return;
	}
	switch(c){
	case 0x08:	/* MOV from CR8 */
	case 0x18:	/* MOV to CR8 */
		x->reason = 28;
		x->qual = 8 | (v->info1 & 15) << 8;
		if(c == 0x08)
			x->qual |= 1<<4;
		if((feat & (DECODE|NRIPS)) == (DECODE|NRIPS))
			x->ilen = ilen(v, 0);
		break;
	case 0x72:
		x->reason = 10;	/* CPUID */
		x->ilen = ilen(v, 2);
		break;
	case 0x73:
		x->reason = 17;	/* RSM */
		x->ilen = ilen(v, 2);
		break;
	case 0x76:
		x->reason = 13;	/* INVD */
		x->ilen = ilen(v, 2);
		break;
	case 0x78:
		x->reason = 12;	/* HLT */
		x->ilen = ilen(v, 1);
		break;
	case 0x7b:
		x->reason = 30;	/* I/O */
		x->qual = (v->info1 >> 4 & 7) - 1 | (v->info1 & 1) << 3 |
			(v->info1 & 0xc) << 2 | v->info1 & 0xffff0000;
		x->ilen = v->info2 - v->rip;
		break;
	case 0x7c:
		x->reason = v->info1 == 0 ? 31 : 32;	/* RDMSR, WRMSR */
		x->ilen = ilen(v, 2);
		break;
	case 0x7f:
		x->reason = 2;	/* triple fault */
		break;
	case 0x81:
		x->reason = 18;	/* VMMCALL */
		x->ilen = ilen(v, 3);
		break;
	case 0x8a:
		x->reason = 39;	/* MONITOR */
		x->ilen = ilen(v, 3);
		break;
	case 0x8b:
	case 0x8c:
		x->reason = 36;	/* MWAIT */
		x->ilen = ilen(v, 3);
		break;
	case 0x8d:
		x->reason = 55;	/* XSETBV */
		x->ilen = ilen(v, 3);
		break;
	case 0x400:
		x->reason = 48;	/* nested page fault */
		if((v->info1 & 1<<4) != 0)
			x->qual = 1<<2;
		else if((v->info1 & 1<<1) != 0)
			x->qual = 1<<1;
		else
			x->qual = 1<<0;
		x->pa = v->info2;
		break;
	case -1:
		x->reason = 1<<31 | 33;	/* bad guest state */
		break;
	default:
		x->reason = 0xff00 | c & 0xff;
		break;
	}
}

static Vmops svmops = {
	.name =		"svm",
	.size =		sizeof(Svm),
	.probe =	svmprobe,
	.on =		svmon,
	.off =		svmoff,
	.init =		svminit,
	.fini =		svmfini,
	.getreg =	svmgetreg,
	.setreg =	svmsetreg,
	.extrap =	svmextrap,
	.tabbits =	NPP|NPW|NPU,
	.mapbits =	svmmapbits,
	.canintr =	svmcanintr,
	.prep =		svmprep,
	.run =		svmrunguest,
	.hostexit =	svmhostexit,
	.exit =		svmexit,
};

void
vmxsvmlink(void)
{
	addvmops(&svmops);
}
