/*
 * AMD GCN 1 (Southern Islands: Tahiti), the 3D engine. Shared by the
 * kernel and draw3d's demo/gcn. Register names and offsets are those of Linux's
 * radeon/sid.h.
 */
enum {
	MmIndex		= 0x0000,
	MmData		= 0x0004,
	MmIndexhi	= 0x0018,
	MmMem		= 1<<31,	/* the index is an offset into card memory */

	SpllCntl	= 0x0600,	/* engine clock */
	SpllCntl2	= 0x0604,
	SpllCntl3	= 0x0608,
	ClkpinCntl	= 0x0660,
	ClkpinCntl2	= 0x0664,
	ThermStatus	= 0x0714,
	GenPwr		= 0x0780,
	SrbmStatus	= 0x0e50,
	SrbmReset	= 0x0e60,
	SrbmStatus2	= 0x0ec4,

	VmL2Cntl	= 0x1400,
	VmCtx0Cntl	= 0x1410,
	VmCtx1Cntl	= 0x1414,
	VmFaultStat	= 0x14dc,
	VmFaultAddr	= 0x14fc,
	McChmap		= 0x2004,
	McFbloc		= 0x2024,
	McAgptop	= 0x2028,
	McAgpbot	= 0x202c,
	McSyslo		= 0x2034,	/* physical addresses, >>12 */
	McSyshi		= 0x2038,
	McSysdef	= 0x203c,
	McL1tlb		= 0x2064,
	McArbramcfg	= 0x2760,
	McSeqmisc0	= 0x2a00,
	McSeqsup	= 0x28c8,
	MpllMode	= 0x2bb0,	/* memory clock */
	MpllCntl	= 0x2bb4,
	MpllCntl1	= 0x2bb8,
	MpllCntl2	= 0x2bbc,
	MpllAd		= 0x2bc0,
	MpllDq		= 0x2bc4,
	HdpHost		= 0x2c00,
	HdpNonsurf	= 0x2c04,
	HdpNonsurfinfo	= 0x2c08,
	HdpNonsurfsize	= 0x2c0c,
	HdpAddrcfg	= 0x2f48,
	ConfigMemsize	= 0x5428,
	HdpFlush	= 0x5480,
	BifFben		= 0x5490,

	/* display controller 0; others are at Crtcoff */
	GrphEnable	= 0x6800,
	GrphControl	= 0x6804,
	GrphAddr	= 0x6810,
	GrphPitch	= 0x6818,
	GrphAddrhi	= 0x681c,
	GrphXend	= 0x6834,
	GrphYend	= 0x6838,
	CurControl	= 0x6998,
	CurAddr		= 0x699c,
	CurSize		= 0x69a0,
	CurAddrhi	= 0x69a4,
	CurPos		= 0x69a8,
	CurHot		= 0x69ac,
	CurUpdate	= 0x69b8,
	SclMode		= 0x6d00,
	ViewStart	= 0x6d70,
	ViewSize	= 0x6d74,
	CrtcHtotal	= 0x6e00,
	CrtcVtotal	= 0x6e10,
	CrtcControl	= 0x6e70,
	CrtcStatpos	= 0x6e90,

	GrbmStatus2	= 0x8008,
	GrbmStatus	= 0x8010,
	CpMecntl	= 0x86d8,
	CcRbdisable	= 0x98f4,
	GbAddrcfg	= 0x98f8,
	CcArraycfg	= 0x89bc,
	RlcCntl		= 0xc300,
};

enum {
	/* memory clock's firmware */
	McDebugidx	= 0x2a44,
	McDebugdata	= 0x2a48,
	McSeqpgm	= 0x28cc,
	McTrain		= 0x28e8,

	VmL2Cntl2	= 0x1404,
	VmL2Cntl3	= 0x1408,
	VmInval		= 0x1478,
	VmInvaldone	= 0x147c,
	VmCtx0Cntl2	= 0x1430,
	VmCtx0Dflt	= 0x1518,
	VmCtx0Base	= 0x153c,
	VmCtx0Start	= 0x155c,
	VmCtx0End	= 0x157c,
	VmL2Stat	= 0x140c,
	VgaRender	= 0x0300,
	VgaHdp		= 0x0328,
	DmifAddrcfg	= 0x0bd4,
	DmifAddrcalc	= 0x0c00,
	SrbmInt		= 0x0ea0,
	SrbmIntack	= 0x0ea8,
	HdpInval	= 0x2f30,
	HdpMisc		= 0x2f4c,
	HdpRegflush	= 0x54a0,
	GrbmCntl	= 0x8000,
	GrbmReset	= 0x8020,
	GrbmIndex	= 0x802c,
	Scratch0	= 0x8500,	/* 8 of them */
	ScratchUmsk	= 0x8540,
	ScratchAddr	= 0x8544,
	CpSemwait	= 0x85bc,
	CpSeminc	= 0x85c8,
	CpCoher2	= 0x85e8,
	CpStall1	= 0x8674,
	CpStall2	= 0x8678,
	CpBusy		= 0x867c,
	CpStat		= 0x8680,
	CpRb0rptr	= 0x8700,
	CpWptrdelay	= 0x8704,
	CpQueue		= 0x8760,
	CpMeq		= 0x8764,
	CpPerfmon	= 0x87fc,
	VgtInval	= 0x88c4,
	VgtGsreuse	= 0x88d4,
	VgtPrimtype	= 0x8958,
	VgtNinst	= 0x8974,
	PaClenhance	= 0x8a14,
	PaStipple	= 0x8b10,
	PaEovmax	= 0x8b24,
	PaScfifo	= 0x8bcc,
	SqConfig	= 0x8c00,
	SxDebug1	= 0x9060,
	SpiThread3	= 0x90e8,
	SpiConfig1	= 0x913c,
	GbTilemode	= 0x9910,
	UserRbdisable	= 0x9b7c,
	UserArraycfg	= 0x89c0,
	CpRb0base	= 0xc100,
	CpRb0cntl	= 0xc104,
	CpRb0rptraddr	= 0xc10c,
	CpRb0rptrhi	= 0xc110,
	CpRb0wptr	= 0xc114,
	CpPfpaddr	= 0xc150,
	CpPfpdata	= 0xc154,
	CpMeraddr	= 0xc158,
	CpMewaddr	= 0xc15c,
	CpMedata	= 0xc160,
	CpCeaddr	= 0xc168,
	CpCedata	= 0xc16c,
	CpInt0		= 0xc1a8,
	CpDebug		= 0xc1fc,
	RlcRlbase	= 0xc304,
	RlcRlsize	= 0xc308,
	RlcLbcntl	= 0xc30c,
	RlcSavebase	= 0xc310,
	RlcLbmax	= 0xc314,
	RlcLbinit	= 0xc318,
	RlcClearbase	= 0xc320,
	RlcUaddr	= 0xc32c,
	RlcUdata	= 0xc330,
	RlcClockl	= 0xc338,
	RlcClockh	= 0xc33c,
	RlcCapture	= 0xc340,
	RlcMccntl	= 0xc344,
	RlcUcntl	= 0xc348,
	RlcLbcumask	= 0xc41c,
	RlcSerdes0	= 0xc464,
	RlcSerdes1	= 0xc468,
	DmaTiling	= 0xd0b8,	/* and 0x800 on for the second */

	/* what draws; CTX are saved per context, SH the shaders' */
	CTX		= 0x28000,
	SH		= 0xb000,
	CONF		= 0x8000,
	RasterCfg	= 0x28350,
};

/* packets */
#define	PKT(op, n)	(3<<30 | ((n)-1)<<16 | (op)<<8)	/* n words follow */
enum {
	Pnop		= 0x10,
	Psetbase	= 0x11,
	Pclearstate	= 0x12,
	Pdrawindex	= 0x27,
	Pctxcontrol	= 0x28,
	Pindextype	= 0x2a,
	Pdrawauto	= 0x2d,
	Pninst		= 0x2f,
	Pwrite		= 0x37,
	Pwaitreg	= 0x3c,
	Pib		= 0x32,
	Pcpdma		= 0x41,
	Ppfpsync	= 0x42,
	Psync		= 0x43,
	Pmeinit		= 0x44,
	Pevent		= 0x46,
	Peop		= 0x47,
	Ppreamble	= 0x4a,
	Psetconf	= 0x68,
	Psetctx		= 0x69,
	Psetsh		= 0x76,
};

typedef struct Gcn Gcn;
struct Gcn {
	uvlong	base;		/* card memory's address on the card */
	uvlong	size;

	/* offsets in card memory, where the CPU reaches it */
	ulong	ring;
	ulong	nring;		/* words, a power of 2 */
	ulong	gart;		/* the table, of 8 bytes a page */
	ulong	ngart;		/* pages of 4096 bytes */
	ulong	scratch;	/* a page for what must point somewhere */
	ulong	work;		/* from here on, gcntri.c's */

	uvlong	fence;		/* card address of a page: seq, then the jobs' times */
	ulong	wp;		/* next word in the ring */
	u32int	seq;
	int	on;

	u32int	counted;	/* the last job whose time is in busy */
	uvlong	lastend;	/* when it ended, by the card's clock */
	uvlong	busy;		/* ticks of the card's clock that jobs took */
};
extern Gcn gc;

enum {
	/* a table entry's bits */
	Gvalid		= 1<<0,
	Gsystem		= 1<<1,	/* the machine's memory, not the card's */
	Gsnoop		= 1<<2,
	Gread		= 1<<5,
	Gwrite		= 1<<6,
};

typedef struct Fw Fw;
struct Fw {		/* what _tahiti_x.bin_ hold: with headers, little-endian */
	uchar	*p;
	long	n;
};
enum { Fmc, Fpfp, Fme, Fce, Frlc, Nfw };

/* gcnpc.c, or the program */
u32int	gcrd(ulong);		/* a register */
void	gcwr(ulong, u32int);
u32int	gcvrd(uvlong);		/* 4 bytes of card memory, by offset, that the CPU reaches */
void	gcvwr(uvlong, u32int);
void	gcvwrite(uvlong, void*, ulong);
u32int	gcseq(void);		/* the last job done */
uvlong	gctime(ulong);		/* 8 bytes of the page at gc.fence */
int	gcnon(void);		/* the engine started, if it can be */
void	gcnpages(void);		/* what the table always maps */
void	gcnhang(char*);		/* started again after a hang, all jobs over */
int	gcup(uvlong, ulong, void*, ulong, ulong, int);	/* rows to the card, and back */
int	gcdown(uvlong, ulong, void*, ulong, ulong, int);

/* gcn.c */
int	gcnstart(Fw*);
int	gcnreset(void);
void	gcnstop(void);
void	gcndump(char*);
void	gcflush(void);
void	gcinval(void);
uvlong	gcgart(uvlong);
void	gcmap(ulong, uvlong, ulong);
void	gcmapped(void);
void	gcemit(u32int);
void	gcemitn(u32int*, int);
int	gcroom(int);
void	gckick(void);
void	gcbegin(void);
u32int	gcfence(void);
uvlong	gcbusyns(void);
int	gcwait(u32int, int);
void	gccopy(uvlong, uvlong, ulong, int);
void	gcfill(uvlong, u32int, ulong);
void	gcsync(void);
uvlong	gcnclock(void);

/* gcntri.c */
int	gcntri(Memtriparam*, Rectangle, Point);
int	gcndraw(Memdrawparam*);
int	gcnflush(Memimage*, Rectangle, uvlong, int);
void	gcnidle(void);

/* gcnprog.c */
enum {
	Gdesc		= 12,		/* words for a texture and its sampler */
	Maxuni		= 256,		/* what a load can reach */
	Nfast		= 64,		/* a pixel part's uniforms in registers */
	Vtable		= 12,		/* words for a vertex part: vertices, args, and its place */
	Maxpassed	= 15,		/* a program's passed-on values, in fours */
};
int	gcnprog(struct Progscalar*, u32int*, int, int*, int*);
int	gcnvprog(struct Memprog*, struct Progscalar*, u32int*, int, int*);
int	gcnpassvs(int, u32int*);
