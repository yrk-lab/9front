/*
 * vmx(3): what devvmx.c and its back ends share.  A back end drives one
 * vendor's virtualization: vmxvtx.c is Intel's VT-x, vmxsvm.c AMD's SVM.
 */
typedef struct VmxMach VmxMach;
typedef struct Vmx Vmx;
typedef struct VmCmd VmCmd;
typedef struct VmMem VmMem;
typedef struct VmIntr VmIntr;
typedef struct VmExit VmExit;
typedef struct Vmops Vmops;

struct VmCmd {
	enum {
		CMDFDONE = 1,
		CMDFFAIL = 2,
		CMDFPOSTP = 4,
	} flags;
	u8int scratched;
	Rendez;
	Lock;
	int (*cmd)(VmCmd *, va_list);
	int retval;
	char *errstr;
	va_list va;
	VmCmd *next;
	Vmx *vmx;
};

struct VmMem {
	uvlong addr;
	Segment *seg;
	uintptr off;
	char *name;
	VmMem *next, *prev;
	u16int attr;
};

struct VmxMach {
	uchar hw[2*4096]; /* the back end's; has to be at the start for alignment */
	QLock;
	int vms;
	Vmx *active;
};
#define vmxmach ((VmxMach*)((m)->vmx))
#define vmxmachp(n) ((VmxMach*)(MACHP(n)->vmx))

/* an event for the guest, in the format of VT-x's interruption information */
struct VmIntr {
	u32int info, code, ilen;
};

/* an exit, in VT-x's terms: vmx(1) knows no others */
struct VmExit {
	u32int reason, ilen, iinfo;
	u32int intr, code;	/* the exception, if it was one */
	uvlong qual, va, pa;
};

struct Vmx {
	uvlong pml4[512]; /* page aligned */
	FPsave fp; /* page aligned */
	void *hw; /* the back end's, page aligned */

	enum {
		VMXINIT,
		VMXREADY,
		VMXRUNNING,
		VMXDEAD,
		VMXENDING,
	} state;
	int index, machno;
	char errstr[ERRMAX];
	Ureg ureg; /* pc, sp and flags too, while the guest is stopped */
	Lock ureglock; /* ureg while the guest is stopped, starting it, irq */
	uvlong tscoffset;
	uintptr cr2;
	uintptr xcr0;
	uintptr dr[8]; /* the back end has DR7 too */
	enum {
		FLUSH = 1,	/* the memory map changed */
		STEP = 4,
		POSTEX = 8,
	} onentry;
	int postirq; /* under ureglock */
	
	/*
	 * The back end's state is worked on under run, on cpu machno: by the
	 * process reading wait, which also runs the guest, else by kvmx.
	 */
	QLock run;
	Ref nwait; /* wait reads in progress; up under vmxtablock */
	int waiting; /* a wait read has run; under cmdlock */
	int quit; /* cmdquit is on its way, it is for kvmx */

	Rendez waitwait;
	Rendez cmdwait;
	Lock cmdlock;
	VmCmd *firstcmd, **lastcmd;
	VmCmd *postponed;
	VmMem mem;
	
	enum {
		GOTEXIT = 1,
		GOTIRQACK = 2,
	} got;
	VmIntr exc, irq, irqack;
};

/* the registers a back end keeps, see guestregs in devvmx.c */
enum {
	Rgdtrbase,
	Rgdtrlimit,
	Ridtrbase,
	Ridtrlimit,
	Rcs,
	Rcsbase,
	Rcslimit,
	Rcsperm,
	Rds,
	Rdsbase,
	Rdslimit,
	Rdsperm,
	Res,
	Resbase,
	Reslimit,
	Resperm,
	Rfs,
	Rfsbase,
	Rfslimit,
	Rfsperm,
	Rgs,
	Rgsbase,
	Rgslimit,
	Rgsperm,
	Rss,
	Rssbase,
	Rsslimit,
	Rssperm,
	Rtr,
	Rtrbase,
	Rtrlimit,
	Rtrperm,
	Rldtr,
	Rldtrbase,
	Rldtrlimit,
	Rldtrperm,
	Rcr0real,
	Rcr0fake,
	Rcr0mask,
	Rcr3,
	Rcr4real,
	Rcr4fake,
	Rcr4mask,
	Rpat,
	Refer,
	Rsysentercs,
	Rsysenteresp,
	Rsysentereip,
	Rdr7,
	Rtscoffset,
	/* these can only be read */
	Rinstrerr,
	Rexreason,
	Rexqual,
	Rexintrinfo,
	Rexintrcode,
	Rexinstrlen,
	Rexinstrinfo,
	Rexva,
	Rexpa,
	Ridtvecinfo,
	Ridtveccode,

	NBACKREG,
};

/*
 * A back end.  All but probe are called on the VM's processor.  Those
 * without another way to fail may raise an error, all but run.
 */
struct Vmops {
	char	*name;
	ulong	size;		/* of Vmx.hw */
	int	(*probe)(void);	/* is it there? at boot */
	void	(*on)(void);	/* before the processor's first VM */
	void	(*off)(void);	/* after its last */
	void	(*init)(Vmx*);	/* and make it up->vmx */
	void	(*fini)(Vmx*);
	void	(*load)(Vmx*);	/* a process takes the VM up; can be nil */
	uvlong	(*getreg)(Vmx*, int);
	void	(*setreg)(Vmx*, int, uvlong);
	void	(*extrap)(Vmx*, u32int);
	uvlong	tabbits;	/* in the entries of upper level page tables */
	uvlong	(*mapbits)(int);	/* in those of the last, for a VmMem's attr */
	int	(*canintr)(Vmx*);	/* nothing but IF holds up interrupts */
	void	(*prep)(Vmx*, VmIntr*, int);	/* event to inject or nil; exit when IF is set */
	int	(*run)(Vmx*);	/* splhi, with the guest's fpu */
	int	(*hostexit)(Vmx*);	/* the exit does not concern vmx(1) */
	void	(*exit)(Vmx*, VmExit*);
};

void	addvmops(Vmops*);
