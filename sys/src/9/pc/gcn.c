/*
 * AMD GCN 1, the 3D engine: bring-up, reset and the ring, by the order
 * of Linux's radeon/si.c (MIT licence). The display stays as the video
 * BIOS set it, and so does the card's memory map; nothing here writes a
 * display register. Card memory and registers are reached by functions
 * of gcnpc.c, or of a user program (draw3d's demo/gcn) that runs this file
 * and gcntri.c unchanged.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include "gcn.h"
#include "gcntables.h"

Gcn gc;

static u32int
get4(uchar *p)
{
	return p[0] | p[1]<<8 | p[2]<<16 | p[3]<<24;
}

/* what the CPU wrote to card memory, on to the chips */
void
gcflush(void)
{
	gcwr(HdpFlush, 1);
}

/* what the CPU read ahead of card memory, forgotten */
void
gcinval(void)
{
	gcwr(HdpInval, 1);
	gcrd(HdpInval);
}

static int
waitbits(ulong r, u32int mask, u32int val, int us)
{
	for(; us > 0; us -= 10){
		if((gcrd(r) & mask) == val)
			return 0;
		microdelay(10);
	}
	return -1;
}

/*
 * The memory controller's firmware. Without it the memory runs, but at
 * the clocks the BIOS chose for the time being. Loaded once: it stays
 * until the power goes.
 */
static int
mcload(Fw *f)
{
	uchar *p;
	int i, n;

	if(gcrd(McSeqsup) & 1)
		return 0;
	gcwr(McSeqsup, 8);
	gcwr(McSeqsup, 0x10);
	n = get4(f->p+32)/8;
	p = f->p + get4(f->p+36);
	for(i = 0; i < n; i++, p += 8){
		gcwr(McDebugidx, get4(p));
		gcwr(McDebugdata, get4(p+4));
	}
	n = get4(f->p+20)/4;
	p = f->p + get4(f->p+24);
	for(i = 0; i < n; i++, p += 4)
		gcwr(McSeqpgm, get4(p));
	gcwr(McSeqsup, 8);
	gcwr(McSeqsup, 4);
	gcwr(McSeqsup, 1);
	if(waitbits(McTrain, 1<<30, 1<<30, 100000) < 0
	|| waitbits(McTrain, 1<<31, 1U<<31, 100000) < 0){
		print("gcn: memory firmware: no training\n");
		return -1;
	}
	return 0;
}

/*
 * The card's memory is where the BIOS put it, at gc.base, and physical
 * to every unit. After its end come Gartsize bytes that a table of
 * 64-bit entries at gc.gart maps, a page each, to the machine's memory.
 */
static void
mcinit(void)
{
	int i;

	for(i = 0; i < 32; i++){
		gcwr(0x2c14 + i*0x18, 0);
		gcwr(0x2c18 + i*0x18, 0);
		gcwr(0x2c1c + i*0x18, 0);
		gcwr(0x2c20 + i*0x18, 0);
		gcwr(0x2c24 + i*0x18, 0);
	}
	gcwr(HdpRegflush, 0);
	gcwr(McSyslo, gc.base>>12);
	gcwr(McSyshi, (gc.base+gc.size-1)>>12);
	gcwr(McSysdef, (gc.base+gc.scratch)>>12);
	gcwr(McAgptop, 0x0fffffff);
	gcwr(McAgpbot, 0x0fffffff);
	gcwr(0x2030, 0);
	gcwr(HdpNonsurf, gc.base>>8);
	gcwr(HdpNonsurfinfo, 2<<7 | 1<<30);
	gcwr(HdpNonsurfsize, 0x3fffffff);
	gcwr(HdpFlush, 1);

	for(i = 0; i < Gartsize/4096*2; i++)
		gcvwr(gc.gart + 4*i, 0);
	gcflush();
	gcwr(VmL2Cntl, 1<<19 | 7<<15 | 1<<10 | 1<<9 | 1<<1 | 1<<0);
	gcwr(VmL2Cntl2, 3);
	gcwr(VmL2Cntl3, 1<<20 | 4<<15 | 4);
	gcwr(VmCtx0Start, gcgart(0)>>12);
	gcwr(VmCtx0End, (gcgart(Gartsize)-1)>>12);
	gcwr(VmCtx0Base, (gc.base+gc.gart)>>12);
	gcwr(VmCtx0Dflt, (gc.base+gc.scratch)>>12);
	gcwr(VmCtx0Cntl2, 0);
	gcwr(VmCtx1Cntl, 0);
	gcwr(VmCtx0Cntl, 1<<4 | 1<<0);	/* one level; a fault reads scratch */
	gcwr(McL1tlb, 0xa<<7 | 1<<6 | 3<<3 | 1<<1 | 1<<0);	/* mapped unless card memory */
	gcnpages();
}

/* the card's address of byte o of what the table maps */
uvlong
gcgart(ulong o)
{
	return gc.base + gc.size + o;
}

/* page i of it is the page at pa, with the entry's bits */
void
gcmap(ulong i, uvlong pa, ulong bits)
{
	gcvwr(gc.gart + 8*i, pa&~0xfff | bits);
	gcvwr(gc.gart + 8*i+4, pa>>32);
}

/*
 * After gcmap's. The card forgets what it read of the table only some
 * time later: a page used again before that would still be the old one.
 */
void
gcmapped(void)
{
	int i;

	gcflush();
	gcwr(VmInval, 1);
	for(i = 0; i < 100 && (gcrd(VmInvaldone) & 1) == 0; i++)
		microdelay(1);
}

static void
selectse(int se, int sh)
{
	u32int v;

	v = 1<<30;
	if(se < 0)
		v |= 1U<<31;
	else
		v |= se<<16;
	if(sh < 0)
		v |= 1<<29;
	else
		v |= sh<<8;
	gcwr(GrbmIndex, v);
}

static void
engineinit(void)
{
	int i, j, k;
	u32int v, on, cfg, rbs;

	for(i = 0; i < nelem(golden); i += 3){
		v = golden[i+2];
		if(golden[i+1] != 0xffffffff)
			v |= gcrd(golden[i]) & ~golden[i+1];
		gcwr(golden[i], v);
	}
	gcwr(GrbmCntl, 0xff);
	gcwr(SrbmInt, 1);
	gcwr(SrbmIntack, 1);
	gcwr(BifFben, 3);

	cfg = 0x12011003 & ~(3<<28);
	k = gcrd(McArbramcfg)>>6 & 3;	/* columns: rows of 1, 2 or 4 KB */
	cfg |= (k > 2 ? 2 : k)<<28;
	if(k != 1)
		print("gcn: rows of %d KB, the tile modes are for 2\n", 1<<k);
	gcwr(GbAddrcfg, cfg);
	gcwr(DmifAddrcfg, cfg);
	gcwr(DmifAddrcalc, cfg);
	gcwr(HdpAddrcfg, cfg);
	gcwr(DmaTiling, cfg);
	gcwr(DmaTiling+0x800, cfg);
	for(i = 0; i < nelem(tilemode); i++)
		gcwr(GbTilemode+4*i, tilemode[i]);

	/* which back ends there are, for each shader engine's rasterizer */
	rbs = 0;
	for(i = 0; i < 2; i++)
		for(j = 0; j < 2; j++){
			selectse(i, j);
			v = gcrd(CcRbdisable);
			v = v & 1 ? v & 0xff0000 : 0;
			v |= gcrd(UserRbdisable);
			rbs |= (~(v>>16) & 3) << (i*2+j)*2;
		}
	on = rbs;
	for(i = 0; i < 2; i++){
		selectse(i, -1);
		v = 0;
		for(j = 0; j < 2; j++){
			k = on & 3;
			v |= (k == 1 ? 0 : k == 2 ? 3 : 2) << (i*2+j)*2;
			on >>= 2;
		}
		gcwr(RasterCfg, v);
	}
	/* one compute unit a row keeps out of the vertex work */
	for(i = 0; i < 2; i++)
		for(j = 0; j < 2; j++){
			selectse(i, j);
			v = gcrd(CcArraycfg);
			v = v & 1 ? v & 0xffff0000 : 0;
			v |= gcrd(UserArraycfg);
			on = ~(v>>16) & 0xff;
			for(k = 0; k < 8; k++)
				if(on & 1<<k){
					gcwr(SpiThread3, gcrd(SpiThread3) & ~(1<<k));
					break;
				}
		}
	selectse(-1, -1);
	print("gcn: back ends %ux\n", rbs);

	gcwr(CpQueue, 0x2b<<8 | 0x16);
	gcwr(CpMeq, 0x60<<8 | 0x30);
	gcwr(SxDebug1, gcrd(SxDebug1));
	gcwr(SpiConfig1, 4);
	gcwr(PaScfifo, 0x130<<23 | 0x30<<15 | 0x100<<6 | 0x20);
	gcwr(VgtNinst, 1);
	gcwr(CpPerfmon, 0);
	gcwr(SqConfig, 0);
	gcwr(PaEovmax, 255<<16 | 4095);
	gcwr(VgtInval, 3<<6 | 2);
	gcwr(VgtGsreuse, 16);
	gcwr(PaStipple, 0);
	gcwr(HdpMisc, gcrd(HdpMisc) | 1);
	gcwr(HdpHost, gcrd(HdpHost));
	gcwr(PaClenhance, 3<<1 | 1);
	microdelay(50);
}

static void
rlcstart(Fw *f)
{
	uchar *p;
	int i, n;

	gcwr(RlcCntl, 0);
	waitbits(RlcSerdes0, ~0, 0, 10000);
	waitbits(RlcSerdes1, ~0, 0, 10000);
	gcwr(GrbmReset, gcrd(GrbmReset) | 1<<2);
	microdelay(50);
	gcwr(GrbmReset, gcrd(GrbmReset) & ~(1<<2));
	microdelay(50);
	gcwr(RlcSavebase, (gc.base+gc.scratch)>>8);
	gcwr(RlcClearbase, (gc.base+gc.scratch)>>8);
	gcwr(RlcRlbase, 0);
	gcwr(RlcRlsize, 0);
	gcwr(RlcLbcntl, 0);
	gcwr(RlcLbmax, 0xffffffff);
	gcwr(RlcLbinit, 0);
	gcwr(RlcLbcumask, 0xffffffff);
	gcwr(RlcMccntl, 0);
	gcwr(RlcUcntl, 0);
	n = get4(f->p+20)/4;
	p = f->p + get4(f->p+24);
	for(i = 0; i < n; i++, p += 4){
		gcwr(RlcUaddr, i);
		gcwr(RlcUdata, get4(p));
	}
	gcwr(RlcUaddr, 0);
	gcwr(RlcCntl, 1);
	microdelay(50);
}

static void
cphalt(void)
{
	gcwr(CpMecntl, 1<<28 | 1<<26 | 1<<24);
	gcwr(ScratchUmsk, 0);
	microdelay(50);
}

static void
cpload(Fw *f, ulong addr, ulong data)
{
	uchar *p;
	int i, n;

	n = get4(f->p+20)/4;
	p = f->p + get4(f->p+24);
	gcwr(addr, 0);
	for(i = 0; i < n; i++, p += 4)
		gcwr(data, get4(p));
	gcwr(addr, 0);
}

void
gcemit(u32int v)
{
	gcvwr(gc.ring + 4*gc.wp, v);
	gc.wp = (gc.wp+1) & (gc.nring-1);
}

void
gcemitn(u32int *v, int n)
{
	while(n-- > 0)
		gcemit(*v++);
}

/* wait until n more words fit in the ring: 0, or -1 if the chip hangs */
int
gcroom(int n)
{
	int us;

	for(us = 0; us < 2000000; us += 10){
		if(((gcrd(CpRb0rptr) - gc.wp - 1) & (gc.nring-1)) >= n+64)
			return 0;
		microdelay(10);
	}
	return -1;
}

/* tell the chip what was put in the ring; it fetches 16 words at a time */
void
gckick(void)
{
	while(gc.wp & 15)
		gcemit(2U<<30);
	gcflush();
	gcwr(CpRb0wptr, gc.wp);
	gcrd(CpRb0wptr);
}

/*
 * Each job's beginning and end by the card's clock, for how busy it is:
 * two 64-bit times for each of the last Njob, after the jobs' number.
 */
enum {
	Njob	= 128,
	Times	= 64,
};
#define	TIMES(seq)	(Times + ((seq)&(Njob-1))*16)

/* value: 1 the 32 bits of v, 3 the clock; event 20 empties caches too, 40 doesn't */
static void
eop(int event, uvlong a, int value, u32int v)
{
	gcemit(PKT(Peop, 5));
	gcemit(5<<8 | event);
	gcemit(a);
	gcemit(a>>32 & 0xff | value<<29);
	gcemit(v);
	gcemit(0);
}

/* the job that gcfence ends begins, when those before are done */
void
gcbegin(void)
{
	eop(40, gc.fence + TIMES(gc.seq+1 != 0 ? gc.seq+1 : 1), 3, 0);
}

/* add the times of the jobs that ended */
static void
count(void)
{
	uvlong b, e;
	u32int s, done;

	done = gcseq();
	if((int)(done - gc.counted) > Njob-32)
		gc.counted = done - (Njob-32);	/* older ones may be written over */
	for(s = gc.counted; (int)(done - s) > 0;){
		if(++s == 0)
			continue;
		b = gctime(TIMES(s));
		e = gctime(TIMES(s)+8);
		if(b < gc.lastend)
			b = gc.lastend;
		if(e > b){
			gc.busy += e - b;
			gc.lastend = e;
		}
	}
	gc.counted = done;
}

/* ns the engine worked, up to the jobs seen done at the last one's end */
uvlong
gcbusyns(void)
{
	static ulong khz;

	if(khz == 0){
		khz = 27000;
		if(gcrd(ClkpinCntl2) & 1<<8)
			khz = 10000;
		else if(gcrd(ClkpinCntl) & 1<<1)
			khz /= 4;
	}
	return gc.busy/khz*1000000 + gc.busy%khz*1000000/khz;
}

/*
 * After all before it: caches written back, those that read emptied,
 * then the time and the number of the job into memory.
 */
u32int
gcfence(void)
{
	gcemit(PKT(Psetconf, 2));
	gcemit((CpCoher2-CONF)/4);
	gcemit(0);
	gcemit(PKT(Psync, 4));
	gcemit(1<<29 | 1<<27 | 1<<23 | 1<<22);
	gcemit(0xffffffff);
	gcemit(0);
	gcemit(10);
	if(++gc.seq == 0)
		gc.seq = 1;
	eop(20, gc.fence + TIMES(gc.seq)+8, 3, 0);
	eop(20, gc.fence, 1, gc.seq);
	count();
	return gc.seq;
}

/* 0 when job seq is done, -1 if not within ms */
int
gcwait(u32int seq, int ms)
{
	uvlong t0;
	int i;

	t0 = fastticks(nil) + us2fastticks(ms*1000);
	for(i = 1; (int)(gcseq() - seq) < 0; i++)
		if((i & 255) == 0){
			/* signed: another processor's clock may be behind */
			if((vlong)(fastticks(nil) - t0) > 0)
				return -1;
			if(islo())
				sched();
		}
	return 0;
}

uvlong
gcnclock(void)
{
	uvlong v;

	gcwr(RlcCapture, 1);
	v = gcrd(RlcClockl);
	return v | (uvlong)gcrd(RlcClockh)<<32;
}

static int
cpstart(void)
{
	u32int cntl;
	int i;

	gcwr(CpInt0, gcrd(CpInt0) & ~(1<<19 | 1<<20));
	gcwr(CpSemwait, 0);
	gcwr(CpSeminc, 0);
	gcwr(CpWptrdelay, 0);
	gcwr(CpDebug, 0);
	gcwr(ScratchAddr, (gc.base+gc.scratch)>>8);
	for(i = 0; 2<<i < gc.nring; i++)
		;
	cntl = 1<<27 | 9<<8 | i;	/* no copy of the read pointer in memory */
	gcwr(CpRb0cntl, cntl);
	gcwr(CpRb0cntl, cntl | 1U<<31);
	gc.wp = 0;
	gcwr(CpRb0wptr, 0);
	gcwr(CpRb0rptraddr, gc.base+gc.scratch);
	gcwr(CpRb0rptrhi, (gc.base+gc.scratch)>>32 & 0xff);
	gcwr(ScratchUmsk, 0);
	microdelay(1000);
	gcwr(CpRb0cntl, cntl);
	gcwr(CpRb0base, (gc.base+gc.ring)>>8);

	gcemit(PKT(Pmeinit, 6));
	gcemit(1);
	gcemit(0);
	gcemit(8-1);			/* contexts */
	gcemit(1<<16);
	gcemit(0);
	gcemit(0);
	gcemit(PKT(Psetbase, 3));	/* the constant engine's memory */
	gcemit(3);
	gcemit(0xc000);
	gcemit(0xe000);
	gckick();
	gcwr(CpMecntl, 0);
	microdelay(50);

	gcemit(PKT(Ppreamble, 1));
	gcemit(2<<28);
	gcemitn(clearstate, nelem(clearstate));
	gcemit(PKT(Ppreamble, 1));
	gcemit(3<<28);
	gcemit(PKT(Pclearstate, 1));
	gcemit(0);
	gcemit(PKT(Psetctx, 3));
	gcemit(0x316);
	gcemit(0xe);
	gcemit(0x10);

	/* alive? */
	gcwr(Scratch0, 0xcafedead);
	gcemit(PKT(Psetconf, 2));
	gcemit((Scratch0-CONF)/4);
	gcemit(0xdeadbeef);
	gckick();
	if(waitbits(Scratch0, ~0, 0xdeadbeef, 100000) < 0){
		gcndump("no answer");
		return -1;
	}
	gcbegin();
	gcfence();
	gckick();
	if(gcwait(gc.seq, 100) < 0){
		gcndump("no fence");
		return -1;
	}
	return 0;
}

/*
 * The caller has set gc's memory. 1 if the engine runs.
 */
int
gcnstart(Fw *f)
{
	cphalt();
	if(gcrd(GrbmStatus) & 1U<<31 && gcnreset() < 0)
		return 0;
	if(mcload(&f[Fmc]) < 0)
		return 0;
	mcinit();
	engineinit();
	gc.seq = gc.counted = gcseq();
	rlcstart(&f[Frlc]);
	cphalt();
	cpload(&f[Fpfp], CpPfpaddr, CpPfpdata);
	cpload(&f[Fce], CpCeaddr, CpCedata);
	cpload(&f[Fme], CpMewaddr, CpMedata);
	gcwr(CpMeraddr, 0);
	gc.on = cpstart() == 0;
	return gc.on;
}

/*
 * The 3D engine alone, by the reset bits of its units. Card memory, the
 * display and the memory controller go on. gcnstart after it.
 */
int
gcnreset(void)
{
	u32int v;

	gc.on = 0;
	gcwr(RlcCntl, 0);
	waitbits(RlcSerdes0, ~0, 0, 10000);
	waitbits(RlcSerdes1, ~0, 0, 10000);
	cphalt();
	v = 1<<15|1<<14|1<<12|1<<11|1<<10|1<<8|1<<7|1<<6|1<<5|1<<4|1<<3|1<<2|1<<1|1<<0;
	gcwr(GrbmReset, v);
	gcrd(GrbmReset);
	microdelay(50);
	gcwr(GrbmReset, 0);
	gcrd(GrbmReset);
	gcwr(SrbmReset, gcrd(SrbmReset) | 1<<8);	/* the register bus to it */
	gcrd(SrbmReset);
	microdelay(50);
	gcwr(SrbmReset, gcrd(SrbmReset) & ~(1<<8));
	gcrd(SrbmReset);
	microdelay(100);
	v = gcrd(GrbmStatus);
	if(v & 1U<<31){
		print("gcn: busy after a reset, %.8ux\n", v);
		return -1;
	}
	return 0;
}

/* leave the chip idle, as if nothing had been here */
void
gcnstop(void)
{
	if(gc.on)
		waitbits(GrbmStatus, 1<<31, 0, 100000);
	gc.on = 0;
	cphalt();
	gcwr(CpRb0cntl, 1<<27);
	gcwr(RlcCntl, 0);
}

/* what the chip was doing, for a person to read */
void
gcndump(char *why)
{
	ulong rp, i;

	rp = gcrd(CpRb0rptr);
	print("gcn: %s: seq %ud of %ud, ring %lud of %lud\n", why,
		gcseq(), gc.seq, rp, gc.wp);
	print("gcn: status %.8ux %.8ux se %.8ux %.8ux srbm %.8ux %.8ux\n",
		gcrd(GrbmStatus), gcrd(GrbmStatus2), gcrd(0x8014), gcrd(0x8018),
		gcrd(SrbmStatus), gcrd(SrbmStatus2));
	print("gcn: cp stall %.8ux %.8ux busy %.8ux stat %.8ux me %.8ux\n",
		gcrd(CpStall1), gcrd(CpStall2), gcrd(CpBusy), gcrd(CpStat), gcrd(CpMecntl));
	print("gcn: fault address %.8ux status %.8ux\n", gcrd(VmFaultAddr), gcrd(VmFaultStat));
	print("gcn: ring before it:");
	for(i = 16; i > 0; i--)
		print(" %.8ux", gcvrd(gc.ring + 4*((rp-i) & (gc.nring-1))));
	print("\n");
}

/*
 * n bytes from src to dst, card addresses, by the command processor;
 * with last, what comes after waits for it and all copies before it.
 */
void
gccopy(uvlong dst, uvlong src, ulong n, int last)
{
	ulong k;

	while(n > 0){
		k = n;
		if(k > 0x1fffe0)
			k = 0x1fffe0;
		gcemit(PKT(Pcpdma, 5));
		gcemit(src);
		gcemit((last && k == n ? 1U<<31 : 0) | src>>32 & 0xff);
		gcemit(dst);
		gcemit(dst>>32 & 0xff);
		gcemit(k);
		src += k;
		dst += k;
		n -= k;
	}
}

/* n bytes at dst of v, as gccopy */
void
gcfill(uvlong dst, u32int v, ulong n)
{
	ulong k;

	while(n > 0){
		k = n;
		if(k > 0x1fffe0)
			k = 0x1fffe0;
		gcemit(PKT(Pcpdma, 5));
		gcemit(v);
		gcemit((k == n ? 1U<<31 : 0) | 2<<29);
		gcemit(dst);
		gcemit(dst>>32 & 0xff);
		gcemit(k);
		dst += k;
		n -= k;
	}
}

/*
 * What was drawn, out of the colour and depth caches into memory, and
 * the textures' caches emptied; what comes after waits for it.
 */
void
gcsync(void)
{
	gcemit(PKT(Pevent, 1));
	gcemit(0x2e);		/* what the caches know of colour, of depth */
	gcemit(PKT(Pevent, 1));
	gcemit(0x2c);
	gcemit(PKT(Pevent, 1));
	gcemit(4<<8 | 0x10);	/* the pixel shaders done */
	gcemit(PKT(Psync, 4));
	gcemit(1<<26 | 1<<25 | 1<<14 | 1<<6 | 1<<23 | 1<<22 | 1<<19 | 1<<27 | 1<<29);
	gcemit(0xffffffff);
	gcemit(0);
	gcemit(10);
}
