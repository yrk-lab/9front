#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "ureg.h"

#include "vmx.h"

/* Intel's VT-x, for vmx(3) */

extern int vmxon(u64int);
extern int vmxoff(void);
extern int vmclear(u64int);
extern int vmptrld(u64int);
extern int vmlaunch(Ureg *, int);
extern int vmread(u32int, uintptr *);
extern int vmwrite(u32int, uintptr);
extern int invept(u32int, uvlong, uvlong);
extern int invvpid(u32int, uvlong, uvlong);

/*
 * EPT pointer flags: 4-level walk, and the memory type of the EPT
 * paging structures, write-back where offered (KVM's nested VMX offers
 * nothing else), else uncached
 */
static uvlong eptpflags = 3<<3;
static vlong procb_ctls, pinb_ctls;

enum {
	VMX_BASIC_MSR = 0x480,
	VMX_PINB_CTLS_MSR = 0x481,
	VMX_PROCB_CTLS_MSR = 0x482,
	VMX_VMEXIT_CTLS_MSR = 0x483,
	VMX_VMENTRY_CTLS_MSR = 0x484,
	VMX_MISC_MSR = 0x485,
	VMX_CR0_FIXED0 = 0x486,
	VMX_CR0_FIXED1 = 0x487,
	VMX_CR4_FIXED0 = 0x488,
	VMX_CR4_FIXED1 = 0x489,
	VMX_VMCS_ENUM = 0x48A,
	VMX_PROCB_CTLS2_MSR = 0x48B,
	VMX_TRUE_PINB_CTLS_MSR = 0x48D,
	VMX_TRUE_PROCB_CTLS_MSR = 0x48E,
	VMX_TRUE_EXIT_CTLS_MSR = 0x48F,
	VMX_TRUE_ENTRY_CTLS_MSR = 0x490,
	VMX_VMFUNC_MSR = 0x491,
	VMX_EPT_VPID_CAP_MSR = 0x48C,
	
	PINB_CTLS = 0x4000,
	PINB_EXITIRQ = 1<<0,
	PINB_EXITNMI = 1<<3,
	PINB_PREEMPT = 1<<6,
	
	PROCB_CTLS = 0x4002,
	PROCB_IRQWIN = 1<<2,
	PROCB_TSCOFFSET = 1<<3,
	PROCB_EXITHLT = 1<<7,
	PROCB_EXITINVLPG = 1<<9,
	PROCB_EXITMWAIT = 1<<10,
	PROCB_EXITRDPMC = 1<<11,
	PROCB_EXITRDTSC = 1<<12,
	PROCB_EXITCR3LD = 1<<15,
	PROCB_EXITCR3ST = 1<<16,
	PROCB_EXITCR8LD = 1<<19,
	PROCB_EXITCR8ST = 1<<20,
	PROCB_EXITMOVDR = 1<<23,
	PROCB_EXITIO = 1<<24,
	PROCB_MONTRAP = 1<<27,
	PROCB_MSRBITMAP = 1<<28,
	PROCB_EXITMONITOR = 1<<29,
	PROCB_EXITPAUSE = 1<<30,
	PROCB_USECTLS2 = 1<<31,
	
	PROCB_CTLS2 = 0x401E,
	PROCB_EPT = 1<<1,
	PROCB_EXITGDT = 1<<2,
	PROCB_VPID = 1<<5,
	PROCB_UNRESTR = 1<<7,

	EXC_BITMAP = 0x4004,
	PFAULT_MASK = 0x4006,
	PFAULT_MATCH = 0x4008,
	CR3_TARGCNT = 0x400a,
	MSR_BITMAP = 0x2004,
	
	VMEXIT_CTLS = 0x400c,
	VMEXIT_ST_DEBUG = 1<<2,
	VMEXIT_HOST64 = 1<<9,
	VMEXIT_LD_IA32_PERF_GLOBAL_CTRL = 1<<12,
	VMEXIT_ST_IA32_PAT = 1<<18,
	VMEXIT_LD_IA32_PAT = 1<<19,
	VMEXIT_ST_IA32_EFER = 1<<20,
	VMEXIT_LD_IA32_EFER = 1<<21,	
	
	VMEXIT_MSRSTCNT = 0x400e,
	VMEXIT_MSRLDCNT = 0x4010,
	VMEXIT_MSRSTADDR = 0x2006,
	VMEXIT_MSRLDADDR = 0x2008,
	VMENTRY_MSRLDADDR = 0x200A,
	
	VMENTRY_CTLS = 0x4012,
	VMENTRY_LD_DEBUG = 1<<2,
	VMENTRY_GUEST64 = 1<<9,
	VMENTRY_LD_IA32_PERF_GLOBAL_CTRL = 1<<13,
	VMENTRY_LD_IA32_PAT = 1<<14,
	VMENTRY_LD_IA32_EFER = 1<<15,
	
	VMENTRY_MSRLDCNT = 0x4014,
	VMENTRY_INTRINFO = 0x4016,
	VMENTRY_INTRCODE = 0x4018,
	VMENTRY_INTRILEN = 0x401a,
	PREEMPT_TIMER = 0x482E,
	
	VMCS_TSC_OFFSET = 0x2010,
	VMCS_LINK = 0x2800,
	
	GUEST_ES = 0x800,
	GUEST_CS = 0x802,
	GUEST_SS = 0x804,
	GUEST_DS = 0x806,
	GUEST_FS = 0x808,
	GUEST_GS = 0x80A,
	GUEST_LDTR = 0x80C,
	GUEST_TR = 0x80E,
	GUEST_CR0 = 0x6800,
	GUEST_CR3 = 0x6802,
	GUEST_CR4 = 0x6804,
	GUEST_ESLIMIT = 0x4800,
	GUEST_CSLIMIT = 0x4802,
	GUEST_SSLIMIT = 0x4804,
	GUEST_DSLIMIT = 0x4806,
	GUEST_FSLIMIT = 0x4808,
	GUEST_GSLIMIT = 0x480A,
	GUEST_LDTRLIMIT = 0x480C,
	GUEST_TRLIMIT = 0x480E,
	GUEST_GDTRLIMIT = 0x4810,
	GUEST_IDTRLIMIT = 0x4812,
	GUEST_ESPERM = 0x4814,
	GUEST_CSPERM = 0x4816,
	GUEST_SSPERM = 0x4818,
	GUEST_DSPERM = 0x481A,
	GUEST_FSPERM = 0x481C,
	GUEST_GSPERM = 0x481E,
	GUEST_LDTRPERM = 0x4820,
	GUEST_TRPERM = 0x4822,
	GUEST_CR0MASK = 0x6000,
	GUEST_CR4MASK = 0x6002,
	GUEST_CR0SHADOW = 0x6004,
	GUEST_CR4SHADOW = 0x6006,
	GUEST_ESBASE = 0x6806,
	GUEST_CSBASE = 0x6808,
	GUEST_SSBASE = 0x680A,
	GUEST_DSBASE = 0x680C,
	GUEST_FSBASE = 0x680E,
	GUEST_GSBASE = 0x6810,
	GUEST_LDTRBASE = 0x6812,
	GUEST_TRBASE = 0x6814,
	GUEST_GDTRBASE = 0x6816,
	GUEST_IDTRBASE = 0x6818,
	GUEST_DR7 = 0x681A,
	GUEST_RSP = 0x681C,
	GUEST_RIP = 0x681E,
	GUEST_RFLAGS = 0x6820,
	GUEST_IA32_DEBUGCTL = 0x2802,
	GUEST_IA32_PAT = 0x2804,
	GUEST_IA32_EFER = 0x2806,
	GUEST_IA32_PERF_GLOBAL_CTRL = 0x2808,
	GUEST_SYSENTER_CS = 0x482A,
	GUEST_SYSENTER_ESP = 0x6824,
	GUEST_SYSENTER_EIP = 0x6826,
	
	HOST_ES = 0xC00,
	HOST_CS = 0xC02,
	HOST_SS = 0xC04,
	HOST_DS = 0xC06,
	HOST_FS = 0xC08,
	HOST_GS = 0xC0A,
	HOST_TR = 0xC0C,
	HOST_CR0 = 0x6C00,
	HOST_CR3 = 0x6C02,
	HOST_CR4 = 0x6C04,
	HOST_FSBASE = 0x6C06,
	HOST_GSBASE = 0x6C08,
	HOST_TRBASE = 0x6C0A,
	HOST_GDTR = 0x6C0C,
	HOST_IDTR = 0x6C0E,
	HOST_RSP = 0x6C14,
	HOST_RIP = 0x6C16,
	HOST_IA32_PAT = 0x2C00,
	HOST_IA32_EFER = 0x2C02,
	HOST_IA32_PERF_GLOBAL_CTRL = 0x2C04,
	
	GUEST_CANINTR = 0x4824,
	
	VM_INSTRERR = 0x4400,
	VM_EXREASON = 0x4402,
	VM_EXINTRINFO = 0x4404,
	VM_EXINTRCODE = 0x4406,
	VM_IDTVECINFO = 0x4408,
	VM_IDTVECCODE = 0x440A,
	VM_EXINSTRLEN = 0x440C,
	VM_EXINSTRINFO = 0x440E,
	VM_EXQUALIF = 0x6400,
	VM_IORCX = 0x6402,
	VM_IORSI = 0x6404,
	VM_IORDI = 0x6406,
	VM_IORIP = 0x6408,
	VM_GUESTVA = 0x640A,
	VM_GUESTPA = 0x2400,
	
	VM_VPID = 0x000,
	VM_EPTPIDX = 0x0004,
	
	VM_EPTP = 0x201A,
	VM_EPTPLA = 0x2024,
	
	INVLOCAL = 1,
};

enum {
	CR0RSVD = 0x1ffaffc0,
	CR4RSVD = 0xff889000,
	CR4MCE = 1<<6,
	CR4VMXE = 1<<13,
	CR4SMXE = 1<<14,
	CR4PKE = 1<<22,
	
	CR0KERNEL = CR0RSVD | 0x30 | (uintptr)0xFFFFFFFF00000000ULL,
	CR4KERNEL = CR4RSVD | CR4VMXE | CR4SMXE | CR4MCE | CR4PKE | (uintptr)0xFFFFFFFF00000000ULL
};

enum {
	MAXMSR = 512,
};

typedef struct Vtx Vtx;
struct Vtx {
	uchar vmcs[4096]; /* page aligned */
	u32int msrbits[1024]; /* page aligned */
	u64int msrhost[MAXMSR*2]; /* 16 byte aligned */
	u64int msrguest[MAXMSR*2]; /* 16 byte aligned */
	int nmsr;
	u32int procbctls;
	u32int slice; /* for the preemption timer, or 0 */
	int launched;
};
#define VTX(vmx) ((Vtx*)(vmx)->hw)

enum { VPID = 1 };	/* for every VM: the EPT pointer tells them apart */

static u64int
vmcsread(u32int addr)
{
	int rc;
	u64int val;

	val = 0;
	rc = vmread(addr, (uintptr *) &val);
	if(rc >= 0 && sizeof(uintptr) == 4 && (addr & 0x6000) == 0x2000)
		rc = vmread(addr | 1, (uintptr *) &val + 1);
	if(rc < 0){
		char errbuf[128];
		snprint(errbuf, sizeof(errbuf), "vmcsread failed (%#.4ux)", addr);
		error(errbuf);
	}
	return val;
}

static void
vmcswrite(u32int addr, u64int val)
{
	int rc;
	
	rc = vmwrite(addr, val);
	if(rc >= 0 && sizeof(uintptr) == 4 && (addr & 0x6000) == 0x2000)
		rc = vmwrite(addr | 1, val >> 32);
	if(rc < 0){
		char errbuf[128];
		snprint(errbuf, sizeof(errbuf), "vmcswrite failed (%#.4ux = %#.16ullx)", addr, val);
		error(errbuf);
	}
}

static uvlong
cr0fakeread(void)
{
	uvlong guest, mask, shadow;

	guest = vmcsread(GUEST_CR0);
	mask = vmcsread(GUEST_CR0MASK);
	shadow = vmcsread(GUEST_CR0SHADOW);
	return guest & ~mask | shadow & mask;
}

static uvlong
cr4fakeread(void)
{
	uvlong guest, mask, shadow;

	guest = vmcsread(GUEST_CR4);
	mask = vmcsread(GUEST_CR4MASK);
	shadow = vmcsread(GUEST_CR4SHADOW);
	return guest & ~mask | shadow & mask;
}

static void
updatelma(void)
{
	uvlong cr0, efer, nefer, ectrl;

	if(sizeof(uintptr) != 8)
		return;
	cr0 = vmcsread(GUEST_CR0);
	efer = vmcsread(GUEST_IA32_EFER);
	nefer = efer & ~0x400 | efer << 2 & cr0 >> 21 & 0x400;
	if(efer == nefer)
		return;
	vmcswrite(GUEST_IA32_EFER, nefer);
	ectrl = vmcsread(VMENTRY_CTLS);
	ectrl = ectrl & ~0x200 | nefer >> 1 & 0x200;
	vmcswrite(VMENTRY_CTLS, ectrl);
}

static void
cr0realwrite(uvlong v)
{
	vmcswrite(GUEST_CR0, vmcsread(GUEST_CR0) & CR0KERNEL | v & ~CR0KERNEL);
	updatelma();
}

static void
cr0maskwrite(uvlong v)
{
	vmcswrite(GUEST_CR0MASK, v | CR0KERNEL);
}

static void
eferwrite(uvlong v)
{
	vmcswrite(GUEST_IA32_EFER, v);
	updatelma();
}

static void
cr4realwrite(uvlong v)
{
	vmcswrite(GUEST_CR4, vmcsread(GUEST_CR4) & CR4KERNEL | v & ~CR4KERNEL);
}

static void
cr4maskwrite(uvlong v)
{
	vmcswrite(GUEST_CR4MASK, v | CR4KERNEL);
}

static int
vtxprobe(void)
{
	ulong regs[4];
	vlong msr;

	cpuid(1, 0, regs);
	if((regs[2] & 1<<5) == 0)
		return 0;
	/* check if disabled by BIOS */
	if(rdmsr(0x3a, &msr) < 0)
		return 0;
	if((msr & 5) != 5){
		if((msr & 1) == 0){ /* msr still unlocked */
			wrmsr(0x3a, msr | 5);
			if(rdmsr(0x3a, &msr) < 0)
				return 0;
		}
		if((msr & 5) != 5)
			return 0;
	}
	if(rdmsr(VMX_PROCB_CTLS_MSR, &msr) < 0)
		return 0;
	if((vlong)msr >= 0)
		return 0;
	if(rdmsr(VMX_PROCB_CTLS2_MSR, &msr) < 0)
		return 0;
	if((msr >> 32 & PROCB_EPT) == 0 || (msr >> 32 & PROCB_VPID) == 0)
		return 0;
	if(rdmsr(VMX_EPT_VPID_CAP_MSR, &msr) >= 0 && (msr & 1<<14) != 0)
		eptpflags |= 6;
	return 1;
}

static void
vmxaddmsr(Vtx *vtx, u32int msr, u64int gval)
{
	int i;

	if(vtx->nmsr >= MAXMSR)
		error("too many MSRs");
	i = 2 * vtx->nmsr++;
	vtx->msrhost[i] = msr;
	rdmsr(msr, (vlong *) &vtx->msrhost[i+1]);
	vtx->msrguest[i] = msr;
	vtx->msrguest[i+1] = gval;
	vmcswrite(VMENTRY_MSRLDCNT, vtx->nmsr);
	vmcswrite(VMEXIT_MSRSTCNT, vtx->nmsr);
	vmcswrite(VMEXIT_MSRLDCNT, vtx->nmsr);
}

static void
vmxtrapmsr(Vtx *vtx, u32int msr, enum { TRAPRD = 1, TRAPWR = 2 } state)
{
	u32int m;
	
	if(msr >= 0x2000 && (u32int)(msr - 0xc0000000) >= 0x2000)
		return;
	msr = msr & 0x1fff | msr >> 18 & 0x2000;
	m = 1<<(msr & 31);
	if((state & TRAPRD) != 0)
		vtx->msrbits[msr / 32] |= m;
	else
		vtx->msrbits[msr / 32] &= ~m;
	if((state & TRAPWR) != 0)
		vtx->msrbits[msr / 32 + 512] |= m;
	else
		vtx->msrbits[msr / 32 + 512] &= ~m;
}

static void
vmcsinit(Vmx *vmx)
{
	vlong msr;
	u32int x;
	Vtx *vtx;

	vtx = VTX(vmx);
	if(rdmsr(VMX_BASIC_MSR, &msr) < 0)
		error("rdmsr(VMX_BASIC_MSR) failed");
	if((msr & 1ULL<<55) != 0){
		if(rdmsr(VMX_TRUE_PROCB_CTLS_MSR, &procb_ctls) < 0)
			error("rdmsr(VMX_TRUE_PROCB_CTLS_MSR) failed");
		if(rdmsr(VMX_TRUE_PINB_CTLS_MSR, &pinb_ctls) < 0)
			error("rdmsr(VMX_TRUE_PINB_CTLS_MSR) failed");
	}else{
		if(rdmsr(VMX_PROCB_CTLS_MSR, &procb_ctls) < 0)
			error("rdmsr(VMX_PROCB_CTLS_MSR) failed");
		if(rdmsr(VMX_PINB_CTLS_MSR, &pinb_ctls) < 0)
			error("rdmsr(VMX_PINB_CTLS_MSR) failed");
	}

	if(rdmsr(VMX_PINB_CTLS_MSR, &msr) < 0)
		error("rdmsr(VMX_PINB_CTLS_MSR failed");
	x = (u32int)pinb_ctls | 1<<1 | 1<<2 | 1<<4; /* currently reserved default1 bits */
	x |= PINB_EXITIRQ | PINB_EXITNMI | PINB_PREEMPT;
	x &= pinb_ctls >> 32;
	vmcswrite(PINB_CTLS, x);

	/*
	 * Come back at least every ms, for commands and interrupts posted
	 * while the guest runs: nothing else tells its cpu about them.
	 */
	vtx->slice = 0;
	if((x & PINB_PREEMPT) != 0 && rdmsr(VMX_MISC_MSR, &msr) >= 0)
		vtx->slice = (m->cpuhz / 1000 >> (msr & 31)) + 1;
	
	if(rdmsr(VMX_PROCB_CTLS_MSR, &msr) < 0)
		error("rdmsr(VMX_PROCB_CTLS_MSR failed");
	x = (u32int)procb_ctls | 1<<1 | 7<<4 | 1<<8 | 1<<13 | 1<<14 | 1<<26; /* currently reserved default1 bits */
	x |= PROCB_TSCOFFSET | PROCB_EXITMWAIT | PROCB_EXITMONITOR | PROCB_EXITHLT;
	x |= PROCB_EXITMOVDR | PROCB_EXITIO | PROCB_MSRBITMAP;
	/* else CR8 is the host's: the guest could shut out its interrupts */
	x |= PROCB_EXITCR8LD | PROCB_EXITCR8ST;
	x |= PROCB_USECTLS2;
	x &= msr >> 32;
	vmcswrite(PROCB_CTLS, x);
	vtx->procbctls = x;
	
	if(rdmsr(VMX_PROCB_CTLS2_MSR, &msr) < 0)
		error("rdmsr(VMX_PROCB_CTLS2_MSR failed");
	x = PROCB_EPT | PROCB_VPID | PROCB_UNRESTR;
	x &= msr >> 32;
	vmcswrite(PROCB_CTLS2, x);
	
	if(rdmsr(VMX_VMEXIT_CTLS_MSR, &msr) < 0)
		error("rdmsr(VMX_VMEXIT_CTLS_MSR failed");
	x = (u32int)msr;
	if(sizeof(uintptr) == 8)
		x |= VMEXIT_HOST64;
	x |= VMEXIT_LD_IA32_PAT | VMEXIT_LD_IA32_EFER | VMEXIT_ST_DEBUG | VMEXIT_ST_IA32_EFER;
	x &= msr >> 32;
	vmcswrite(VMEXIT_CTLS, x);
	
	if(rdmsr(VMX_VMENTRY_CTLS_MSR, &msr) < 0)
		error("rdmsr(VMX_VMENTRY_CTLS_MSR failed");
	x = (u32int)msr;
	x |= VMENTRY_LD_IA32_PAT | VMENTRY_LD_IA32_EFER | VMENTRY_LD_DEBUG;
	x &= msr >> 32;
	vmcswrite(VMENTRY_CTLS, x);
	
	vmcswrite(CR3_TARGCNT, 0);
	vmcswrite(VMENTRY_INTRINFO, 0);
	vmcswrite(VMCS_LINK, -1);
	
	vmcswrite(HOST_CS, KESEL);
	vmcswrite(HOST_DS, KDSEL);
	vmcswrite(HOST_ES, KDSEL);
	vmcswrite(HOST_FS, KDSEL);
	vmcswrite(HOST_GS, KDSEL);
	vmcswrite(HOST_SS, KDSEL);
	vmcswrite(HOST_TR, TSSSEL);
	vmcswrite(HOST_CR0, getcr0() & ~0xe);
	vmcswrite(HOST_CR3, getcr3());
	vmcswrite(HOST_CR4, getcr4());
	rdmsr(FSbase, &msr);
	vmcswrite(HOST_FSBASE, msr);
	rdmsr(GSbase, &msr);
	vmcswrite(HOST_GSBASE, msr);
	vmcswrite(HOST_TRBASE, (uintptr) m->tss);
	vmcswrite(HOST_GDTR, (uintptr) m->gdt);
	vmcswrite(HOST_IDTR, IDTADDR);
	if(rdmsr(0x277, &msr) < 0)
		error("rdmsr(IA32_PAT) failed");
	vmcswrite(HOST_IA32_PAT, msr);
	if(rdmsr(Efer, &msr) < 0)
		error("rdmsr(IA32_EFER) failed");
	vmcswrite(HOST_IA32_EFER, msr);
	
	vmcswrite(EXC_BITMAP, 1<<18|1<<1);
	vmcswrite(PFAULT_MASK, 0);
	vmcswrite(PFAULT_MATCH, 0);
	
	vmcswrite(GUEST_CSBASE, 0);
	vmcswrite(GUEST_DSBASE, 0);
	vmcswrite(GUEST_ESBASE, 0);
	vmcswrite(GUEST_FSBASE, 0);
	vmcswrite(GUEST_GSBASE, 0);
	vmcswrite(GUEST_SSBASE, 0);
	vmcswrite(GUEST_CSLIMIT, -1);
	vmcswrite(GUEST_DSLIMIT, -1);
	vmcswrite(GUEST_ESLIMIT, -1);
	vmcswrite(GUEST_FSLIMIT, -1);
	vmcswrite(GUEST_GSLIMIT, -1);
	vmcswrite(GUEST_SSLIMIT, -1);
	vmcswrite(GUEST_CSPERM, (SEGG|SEGD|SEGP|SEGPL(0)|SEGEXEC|SEGR) >> 8 | 1);
	vmcswrite(GUEST_DSPERM, (SEGG|SEGB|SEGP|SEGPL(0)|SEGDATA|SEGW) >> 8 | 1);
	vmcswrite(GUEST_ESPERM, (SEGG|SEGB|SEGP|SEGPL(0)|SEGDATA|SEGW) >> 8 | 1);
	vmcswrite(GUEST_FSPERM, (SEGG|SEGB|SEGP|SEGPL(0)|SEGDATA|SEGW) >> 8 | 1);
	vmcswrite(GUEST_GSPERM, (SEGG|SEGB|SEGP|SEGPL(0)|SEGDATA|SEGW) >> 8 | 1);
	vmcswrite(GUEST_SSPERM, (SEGG|SEGB|SEGP|SEGPL(0)|SEGDATA|SEGW) >> 8 | 1);
	vmcswrite(GUEST_LDTRPERM, 1<<16);

	vmcswrite(GUEST_CR0MASK, CR0KERNEL);
	vmcswrite(GUEST_CR4MASK, CR4KERNEL);
	vmcswrite(GUEST_CR0, getcr0() & CR0KERNEL | 0x31);
	vmcswrite(GUEST_CR3, 0);
	vmcswrite(GUEST_CR4, getcr4() & CR4KERNEL);
	vmcswrite(GUEST_CR0SHADOW, getcr0() & CR0KERNEL | 0x31);
	vmcswrite(GUEST_CR4SHADOW, getcr4() & ~CR4VMXE & CR4KERNEL);
	
	vmcswrite(GUEST_IA32_PAT, 0x0007040600070406ULL);
	vmcswrite(GUEST_IA32_EFER, 0);
	
	vmcswrite(GUEST_TRBASE, 0);
	vmcswrite(GUEST_TRLIMIT, 0xffff);
	vmcswrite(GUEST_TRPERM, (SEGTSS|SEGPL(0)|SEGP) >> 8 | 2);

	vmcswrite(VM_EPTP, PADDR(vmx->pml4) | eptpflags);
	vmcswrite(VM_VPID, VPID);

	memset(vtx->msrbits, -1, 4096);
	vmxtrapmsr(vtx, Efer, 0);
	vmcswrite(VMENTRY_MSRLDADDR, PADDR(vtx->msrguest));
	vmcswrite(VMEXIT_MSRSTADDR, PADDR(vtx->msrguest));
	vmcswrite(VMEXIT_MSRLDADDR, PADDR(vtx->msrhost));
	vmcswrite(MSR_BITMAP, PADDR(vtx->msrbits));

	if(vtx->procbctls & PROCB_TSCOFFSET){
		cycles(&vmx->tscoffset);
		vmx->tscoffset = -vmx->tscoffset;	/* start at 0 */
		vmcswrite(VMCS_TSC_OFFSET, vmx->tscoffset);
	}

	if(sizeof(uintptr) == 8){
		vmxaddmsr(vtx, Star, 0);
		vmxaddmsr(vtx, Lstar, 0);
		vmxaddmsr(vtx, Cstar, 0);
		vmxaddmsr(vtx, Sfmask, 0);
		vmxaddmsr(vtx, KernelGSbase, 0);
		vmxtrapmsr(vtx, Star, 0);
		vmxtrapmsr(vtx, Lstar, 0);
		vmxtrapmsr(vtx, Cstar, 0);
		vmxtrapmsr(vtx, Sfmask, 0);
		vmxtrapmsr(vtx, FSbase, 0);
		vmxtrapmsr(vtx, GSbase, 0);
		vmxtrapmsr(vtx, KernelGSbase, 0);
	}
}

static void
vtxon(void)
{
	vlong msr, msr2;
	uintptr cr;
	vlong x;

	putcr4(getcr4() | CR4VMXE);
	putcr0(getcr0() | 0x20); /* set NE */
	cr = getcr0();
	if(rdmsr(VMX_CR0_FIXED0, &msr) < 0)
		error("rdmsr(VMX_CR0_FIXED0) failed");
	if(rdmsr(VMX_CR0_FIXED1, &msr2) < 0)
		error("rdmsr(VMX_CR0_FIXED1) failed");
	if((cr & ~msr & ~msr2 | ~cr & msr & msr2) != 0)
		error("invalid CR0 value");
	cr = getcr4();
	if(rdmsr(VMX_CR4_FIXED0, &msr) < 0)
		error("rdmsr(VMX_CR4_FIXED0) failed");
	if(rdmsr(VMX_CR4_FIXED1, &msr2) < 0)
		error("rdmsr(VMX_CR4_FIXED1) failed");
	if((cr & ~msr & ~msr2 | ~cr & msr & msr2) != 0)
		error("invalid CR4 value");

	memset(vmxmach->hw, 0, sizeof(vmxmach->hw));
	rdmsr(VMX_BASIC_MSR, &x);
	*(ulong*)vmxmach->hw = x;
	if(vmxon(PADDR(vmxmach->hw)) < 0)
		error("vmxon failed");
}

static void
vtxload(Vmx *vmx)
{
	if(vmptrld(PADDR(VTX(vmx)->vmcs)) < 0)
		panic("VMPTRLD(%p) failed", VTX(vmx)->vmcs);
}

static void
vtxoff(void)
{
	vmxoff();
}

static void
vtxinit(Vmx *vmx)
{
	vlong x;
	Vtx *vtx;

	vtx = VTX(vmx);
	memset(vtx, 0, sizeof(*vtx));
	rdmsr(VMX_BASIC_MSR, &x);
	*(ulong*)vtx->vmcs = x;
	if(vmclear(PADDR(vtx->vmcs)) < 0)
		error("vmclear failed");
	up->vmx = vmx;
	vmxprocrestore(up);
	vmcsinit(vmx);
}

static void
vtxfini(Vmx *vmx)
{
	vmclear(PADDR(VTX(vmx)->vmcs));
}

static u32int fields[] = {
	[Rgdtrbase]	GUEST_GDTRBASE,
	[Rgdtrlimit]	GUEST_GDTRLIMIT,
	[Ridtrbase]	GUEST_IDTRBASE,
	[Ridtrlimit]	GUEST_IDTRLIMIT,
	[Rcs]		GUEST_CS,
	[Rcsbase]	GUEST_CSBASE,
	[Rcslimit]	GUEST_CSLIMIT,
	[Rcsperm]	GUEST_CSPERM,
	[Rds]		GUEST_DS,
	[Rdsbase]	GUEST_DSBASE,
	[Rdslimit]	GUEST_DSLIMIT,
	[Rdsperm]	GUEST_DSPERM,
	[Res]		GUEST_ES,
	[Resbase]	GUEST_ESBASE,
	[Reslimit]	GUEST_ESLIMIT,
	[Resperm]	GUEST_ESPERM,
	[Rfs]		GUEST_FS,
	[Rfsbase]	GUEST_FSBASE,
	[Rfslimit]	GUEST_FSLIMIT,
	[Rfsperm]	GUEST_FSPERM,
	[Rgs]		GUEST_GS,
	[Rgsbase]	GUEST_GSBASE,
	[Rgslimit]	GUEST_GSLIMIT,
	[Rgsperm]	GUEST_GSPERM,
	[Rss]		GUEST_SS,
	[Rssbase]	GUEST_SSBASE,
	[Rsslimit]	GUEST_SSLIMIT,
	[Rssperm]	GUEST_SSPERM,
	[Rtr]		GUEST_TR,
	[Rtrbase]	GUEST_TRBASE,
	[Rtrlimit]	GUEST_TRLIMIT,
	[Rtrperm]	GUEST_TRPERM,
	[Rldtr]		GUEST_LDTR,
	[Rldtrbase]	GUEST_LDTRBASE,
	[Rldtrlimit]	GUEST_LDTRLIMIT,
	[Rldtrperm]	GUEST_LDTRPERM,
	[Rcr0real]	GUEST_CR0,
	[Rcr0mask]	GUEST_CR0MASK,
	[Rcr3]		GUEST_CR3,
	[Rcr4real]	GUEST_CR4,
	[Rcr4mask]	GUEST_CR4MASK,
	[Rcr0fake]	GUEST_CR0SHADOW,
	[Rcr4fake]	GUEST_CR4SHADOW,
	[Rpat]		GUEST_IA32_PAT,
	[Refer]		GUEST_IA32_EFER,
	[Rsysentercs]	GUEST_SYSENTER_CS,
	[Rsysenteresp]	GUEST_SYSENTER_ESP,
	[Rsysentereip]	GUEST_SYSENTER_EIP,
	[Rdr7]		GUEST_DR7,
	[Rinstrerr]	VM_INSTRERR,
	[Rexreason]	VM_EXREASON,
	[Rexqual]	VM_EXQUALIF,
	[Rexintrinfo]	VM_EXINTRINFO,
	[Rexintrcode]	VM_EXINTRCODE,
	[Rexinstrlen]	VM_EXINSTRLEN,
	[Rexinstrinfo]	VM_EXINSTRINFO,
	[Rexva]		VM_GUESTVA,
	[Rexpa]		VM_GUESTPA,
	[Ridtvecinfo]	VM_IDTVECINFO,
	[Ridtveccode]	VM_IDTVECCODE,
};

static uvlong
vtxgetreg(Vmx *vmx, int r)
{
	switch(r){
	case Rcr0fake:
		return cr0fakeread();
	case Rcr4fake:
		return cr4fakeread();
	case Rtscoffset:
		return vmx->tscoffset;
	}
	return vmcsread(fields[r]);
}

static void
vtxsetreg(Vmx *vmx, int r, uvlong v)
{
	switch(r){
	case Rcr0real:
		cr0realwrite(v);
		return;
	case Rcr0mask:
		cr0maskwrite(v);
		return;
	case Rcr4real:
		cr4realwrite(v);
		return;
	case Rcr4mask:
		cr4maskwrite(v);
		return;
	case Refer:
		eferwrite(v);
		return;
	case Rdr7:
		v = vmx->dr[7] = (u32int)v;
		break;
	case Rtscoffset:
		/*
		 * The guest's TSC follows the host's at this distance, also while
		 * the guest is stopped: the timers it is measured against go on too.
		 */
		if((VTX(vmx)->procbctls & PROCB_TSCOFFSET) == 0)
			return;
		vmx->tscoffset = v;
		vmcswrite(VMCS_TSC_OFFSET, v);
		return;
	}
	vmcswrite(fields[r], v);
}

static void
vtxextrap(Vmx *, u32int v)
{
	vmcswrite(EXC_BITMAP, v);
}

/* a VmMem's attributes are an EPT entry's bits */
static uvlong
vtxmapbits(int attr)
{
	return attr;
}

static int
vtxcanintr(Vmx *)
{
	return (vmcsread(GUEST_CANINTR) & 3) == 0;
}

static void
vtxprep(Vmx *vmx, VmIntr *ev, int window)
{
	Vtx *vtx;
	u32int procbctls;

	vtx = VTX(vmx);
	procbctls = vtx->procbctls;
	if((vmx->onentry & STEP) != 0)
		procbctls |= PROCB_MONTRAP;
	if(window)
		procbctls |= PROCB_IRQWIN;
	if(ev != nil){
		vmcswrite(VMENTRY_INTRINFO, ev->info);
		vmcswrite(VMENTRY_INTRCODE, ev->code);
		vmcswrite(VMENTRY_INTRILEN, ev->ilen);
	}
	if(!vtx->launched && invvpid(INVLOCAL, VPID, 0) < 0)
		error("invvpid failed");
	if((vmx->onentry & FLUSH) != 0 && invept(INVLOCAL, PADDR(vmx->pml4) | eptpflags, 0) < 0)
		error("invept failed");
	vmcswrite(PROCB_CTLS, procbctls);
	if(vtx->slice != 0)
		vmcswrite(PREEMPT_TIMER, vtx->slice);
	vmcswrite(GUEST_RIP, vmx->ureg.pc);
	vmcswrite(GUEST_RSP, vmx->ureg.sp);
	vmcswrite(GUEST_RFLAGS, vmx->ureg.flags);
}

static int
vtxrun(Vmx *vmx)
{
	int rc;
	vlong v;

	vmwrite(HOST_CR3, getcr3());
	if(sizeof(uintptr) == 8){
		rdmsr(FSbase, &v);
		vmwrite(HOST_FSBASE, v);
	}
	if(vmx->cr2 != getcr2())
		putcr2(vmx->cr2);
	rc = vmlaunch(&vmx->ureg, VTX(vmx)->launched);
	vmx->cr2 = getcr2();
	return rc;
}

static int
vtxhostexit(Vmx *vmx)
{
	u32int reason;

	VTX(vmx)->launched = 1;
	vmx->ureg.pc = vmcsread(GUEST_RIP);
	vmx->ureg.sp = vmcsread(GUEST_RSP);
	vmx->ureg.flags = vmcsread(GUEST_RFLAGS);
	reason = vmcsread(VM_EXREASON);
	if((reason & 1<<31) == 0)
		switch(reason & 0xffff){
		case 1: /* external interrupt */
		case 3: /* INIT */
		case 4: /* SIPI */
		case 5: /* IO SMI */
		case 6: /* SMI */
		case 7: /* IRQ window */
		case 8: /* NMI window */
		case 52: /* preemption timer */
			return 1;
		}
	return 0;
}

/* a VMREAD can be slow (it is in a VM): only what waitmsg wants */
static void
vtxexit(Vmx *, VmExit *x)
{
	x->reason = vmcsread(VM_EXREASON);
	x->qual = vmcsread(VM_EXQUALIF);
	x->intr = vmcsread(VM_EXINTRINFO);
	x->ilen = vmcsread(VM_EXINSTRLEN);
	x->iinfo = vmcsread(VM_EXINSTRINFO);
	if((x->intr & 1<<11) != 0)
		x->code = vmcsread(VM_EXINTRCODE);
	switch(x->reason & 0xffff){
	case 48:
		if((x->qual & 0x80) != 0)
			x->va = vmcsread(VM_GUESTVA);
		/* fall through */
	case 49:
		x->pa = vmcsread(VM_GUESTPA);
	}
}

static Vmops vtxops = {
	.name =		"vtx",
	.size =		sizeof(Vtx),
	.probe =	vtxprobe,
	.on =		vtxon,
	.off =		vtxoff,
	.init =		vtxinit,
	.fini =		vtxfini,
	.load =		vtxload,
	.getreg =	vtxgetreg,
	.setreg =	vtxsetreg,
	.extrap =	vtxextrap,
	.tabbits =	0x407,
	.mapbits =	vtxmapbits,
	.canintr =	vtxcanintr,
	.prep =		vtxprep,
	.run =		vtxrun,
	.hostexit =	vtxhostexit,
	.exit =		vtxexit,
};

void
vmxvtxlink(void)
{
	addvmops(&vtxops);
}
