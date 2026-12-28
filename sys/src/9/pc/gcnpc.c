/*
 * The machine's side of AMD's GCN 1 (gcn.c, gcntri.c): the card found and
 * mapped, its firmware read, rows of pixels sent and fetched by the
 * card itself, the screen shown. vgavesa keeps the display.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/pci.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"
#include "gcn.h"

extern int (*gputri)(Memtriparam*, Rectangle, Point);
extern int (*gpudraw)(Memdrawparam*);
extern int gpuleft(char*);
extern int hwaccel;
extern uvlong (*gpubusy)(void);
extern int gpu2d;
extern VGAcur vgagcncur;

enum {
	/*
	 * Card memory that the CPU reaches: the first 64 MB are
	 * vgavesa's, of the next ours (Work) what is not images.
	 */
	Work	= 64*MB,
	Worksz	= 32*MB,
	Ringsz	= 256*1024,		/* bytes */
	Rowsroom	= 64,		/* rows a time in the ring */
	Mapmax	= 32*MB,		/* bytes of memory mapped a time */
	Npage	= Gartsize/BY2PG,
	Maxreset	= 3,	/* close together, then off */
	Resetgap	= 60,	/* seconds after which a reset is forgotten */
};

static char *fwname[Nfw] = {
	[Fmc]	"tahiti_mc.bin",
	[Fpfp]	"tahiti_pfp.bin",
	[Fme]	"tahiti_me.bin",
	[Fce]	"tahiti_ce.bin",
	[Frlc]	"tahiti_rlc.bin",
};

static struct {
	Pcidev	*p;
	int	init;		/* 1 the engine ran, -1 it can't be had */
	u32int	*mmio;
	uchar	*vram;		/* card memory from Work on */
	uvlong	bar;		/* where the machine sees card memory */
	u32int	*seq;		/* the page the card writes its jobs' numbers to */
	ulong	page;		/* the next of the card's table to use */
	Fw	fw[Nfw];
	int	resets;
	uvlong	lastreset;
} pg;

u32int
gcrd(ulong r)
{
	return pg.mmio[r/4];
}

void
gcwr(ulong r, u32int v)
{
	pg.mmio[r/4] = v;
}

u32int
gcvrd(uvlong o)
{
	return *(u32int*)(pg.vram + (o-Work));
}

void
gcvwr(uvlong o, u32int v)
{
	*(u32int*)(pg.vram + (o-Work)) = v;
}

void
gcvwrite(uvlong o, void *a, ulong n)
{
	memmove(pg.vram + (o-Work), a, n);
}

u32int
gcseq(void)
{
	return *(volatile u32int*)pg.seq;
}

uvlong
gctime(ulong o)
{
	return *(volatile uvlong*)((uchar*)pg.seq + o);
}

/* n bytes of memory at a, where the card sees them */
static uvlong
mapped(uchar *a, ulong n)
{
	uintptr p, e;
	ulong i, first;

	p = (uintptr)a & ~(uintptr)(BY2PG-1);
	e = (uintptr)a + n;
	if(pg.page + (e-p+BY2PG-1)/BY2PG > Npage){
		gcnidle();	/* those before are used no more */
		pg.page = 1;
	}
	first = pg.page;
	for(i = first; p < e; p += BY2PG)
		gcmap(i++, PADDR((void*)p), Gvalid|Gsystem|Gsnoop|Gread|Gwrite);
	pg.page = i;
	gcmapped();
	return gcgart(first*BY2PG) + ((uintptr)a & BY2PG-1);
}

/*
 * rows rows of n bytes from memory to the card, or back, put in the
 * ring; the memory must stay as it is until that job is done.
 */
static int
rowcopy(uvlong c, ulong cpitch, uchar *p, ulong pitch, ulong n, int rows, int up)
{
	uvlong m;
	int i, k;

	c += gc.base;
	if(n == pitch && n == cpitch){	/* one block */
		n *= rows;
		pitch = cpitch = n;
		rows = 1;
	}
	for(; rows > 0; rows -= k){
		k = rows;
		if(k > 1 && k*(uvlong)pitch > Mapmax)
			k = pitch > Mapmax ? 1 : Mapmax/pitch;
		m = mapped(p, (k-1)*pitch + n);
		for(i = 0; i < k; i++){
			if(i % Rowsroom == 0 && gcroom(Rowsroom*6 + 64) < 0)
				return -1;
			if(up)
				gccopy(c + i*(uvlong)cpitch, m + i*(uvlong)pitch, n, i == k-1);
			else
				gccopy(m + i*(uvlong)pitch, c + i*(uvlong)cpitch, n, i == k-1);
		}
		c += k*(uvlong)cpitch;
		p += k*(uvlong)pitch;
	}
	return 0;
}

int
gcup(uvlong c, ulong cpitch, void *p, ulong pitch, ulong n, int rows)
{
	return rowcopy(c, cpitch, p, pitch, n, rows, 1);
}

int
gcdown(uvlong c, ulong cpitch, void *p, ulong pitch, ulong n, int rows)
{
	return rowcopy(c, cpitch, p, pitch, n, rows, 0);
}

static Pcidev*
findcard(void)
{
	Pcidev *p;

	for(p = nil; (p = pcimatch(p, 0x1002, 0)) != nil;)
		if(p->ccrb == Pcibcdisp && p->did >= 0x6780 && p->did <= 0x679f)
			return p;	/* Tahiti */
	return nil;
}

/* a file of /boot or /lib/firmware, as the network cards' */
static void
readfw(char *name, Fw *f)
{
	uchar dirbuf[sizeof(Dir)+100];
	char buf[128];
	long n, r;
	Chan *c;
	Dir d;

	if(!waserror()){
		snprint(buf, sizeof buf, "/boot/%s", name);
		c = namec(buf, Aopen, OREAD, 0);
		poperror();
	}else{
		snprint(buf, sizeof buf, "/lib/firmware/%s", name);
		c = namec(buf, Aopen, OREAD, 0);
	}
	if(waserror()){
		free(f->p);
		f->p = nil;
		cclose(c);
		nexterror();
	}
	n = devtab[c->type]->stat(c, dirbuf, sizeof dirbuf);
	if(n <= 0 || convM2D(dirbuf, n, &d, nil) == 0 || d.length < 256 || d.length > MB)
		error("bad firmware");
	f->n = d.length;
	f->p = smalloc(f->n);
	for(r = 0; r < f->n; r += n){
		n = devtab[c->type]->read(c, f->p+r, f->n-r, r);
		if(n <= 0)
			error("short firmware");
	}
	poperror();
	cclose(c);
}

static int
run(void)
{
	pcisetbme(pg.p);
	pg.page = 1;
	if(gcnstart(pg.fw))
		return 1;
	gcnstop();
	pciclrbme(pg.p);
	return 0;
}

/* called with drawlock, from a process that may sleep */
int
gcnon(void)
{
	Pcidev *p;
	int i;

	if(pg.init != 0)
		return 0;
	pg.init = -1;		/* what is printed may draw */
	p = pg.p;
	if(p->mem[0].size < Work+Worksz || p->mem[2].size == 0)
		return 0;
	if(waserror()){
		print("gcn: no 3D: %s\n", up->errstr);
		return 0;
	}
	for(i = 0; i < Nfw; i++)
		if(pg.fw[i].p == nil)
			readfw(fwname[i], &pg.fw[i]);
	poperror();
	pg.bar = p->mem[0].bar&~0xF;
	pg.mmio = vmap(p->mem[2].bar&~0xF, p->mem[2].size);
	pg.vram = vmap(pg.bar+Work, Worksz);
	pg.seq = mallocalign(BY2PG, BY2PG, 0, 0);
	if(pg.mmio == nil || pg.vram == nil || pg.seq == nil)
		return 0;
	patwc(pg.vram, Worksz);
	memset(pg.seq, 0, BY2PG);
	gc.base = (uvlong)(gcrd(McFbloc)&0xffff)<<24;
	gc.size = (uvlong)gcrd(ConfigMemsize)<<20;
	gc.ring = Work;
	gc.nring = Ringsz/4;
	gc.gart = Work+Ringsz;
	gc.scratch = gc.gart + Npage*8;
	gc.work = gc.scratch + 64*1024;
	gc.fence = gcgart(0);
	if(!run())
		return 0;
	pg.init = 1;
	print("gcn: 3D on, %lludMB\n", gc.size/MB);
	return 1;
}

/* the page the card writes to: before it is started, and after a reset */
void
gcnpages(void)
{
	gcmap(0, PADDR(pg.seq), Gvalid|Gsystem|Gsnoop|Gread|Gwrite);
	gcmapped();
}

/*
 * As igfxtri: the engine reset and started again, what was in flight
 * counted as done (it may be partly lost); after Maxreset resets, each
 * within Resetgap seconds of the one before, 3D stays off.
 */
void
gcnhang(char *why)
{
	uvlong t;

	gcndump(why);
	gc.on = 0;
	pg.seq[0] = gc.seq;
	t = fastticks(nil);
	if(pg.resets > 0 && fastticks2us(t - pg.lastreset) > Resetgap*1000000ULL)
		pg.resets = 0;
	pg.lastreset = t;
	if(gcnreset() < 0 || ++pg.resets > Maxreset || !run()){
		gc.on = 0;
		pg.init = -1;
		print("gcn: 3D off\n");
		return;
	}
	print("gcn: the 3D engine reset, %d of %d\n", pg.resets, Maxreset);
}

static int (*othertri)(Memtriparam*, Rectangle, Point);
static int (*otherdraw)(Memdrawparam*);

static int
gcngo(Memtriparam *p, Rectangle r, Point zoff)
{
	if(!hwaccel)	/* echo hwaccel off >/dev/vgactl */
		return 0;
	if(gcntri(p, r, zoff))
		return 1;
	return pg.init < 0 && othertri != nil ? othertri(p, r, zoff) : 0;
}

/* not with a Lock held, as the console draws: see igfxtri's may2d */
static int
gcn2d(Memdrawparam *par)
{
	if(gpu2d && hwaccel && up != nil && islo() && up->nlocks == 0 && gcndraw(par))
		return 1;
	return otherdraw != nil ? otherdraw(par) : 0;
}

/* vgactl's gpubusy; the last jobs count when the next one is sent */
static uvlong
gcnbusy(void)
{
	return pg.init > 0 ? gcbusyns() : 0;
}

/* gpushow: the screen's r, where the card has its pixels */
static int
gcnshow(VGAscr *scr, Rectangle r)
{
	if(!gc.on || scr->tilt || scr->paddr < pg.bar || scr->paddr >= pg.bar+Work)
		return 0;
	return gcnflush(scr->gscreen, r, gc.base + (scr->paddr-pg.bar), scr->pitch);
}

void
gcnpclink(void)
{
	if((pg.p = findcard()) == nil)
		return;
	othertri = gputri;
	gputri = gcngo;
	otherdraw = gpudraw;
	gpudraw = gcn2d;
	gpushow = gcnshow;
	gpubusy = gcnbusy;
	gpucur = &vgagcncur;
}
