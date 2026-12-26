/*
 * Triangles ('T') on the render engine of Sandy Bridge graphics
 * (Intel Gen6, HD 2000 and 3000), as draw3d's protocol §7.1 maps
 * them: the vertex shader off, so a fetched vertex is the vertex URB
 * entry; clipping, the perspective divide and the viewport transform
 * off; 4 subpixel bits, which make the coverage memdraw's.
 *
 * The GPU draws into memdraw's own pixels. The last-level cache is
 * shared, so the pages of an image are mapped into the graphics
 * translation table (GTT) for the call, with no copy and no
 * read-back. The CPU waits for each batch, so between calls imagmem
 * may move blocks freely. The depth buffer is the exception: Gen6
 * draws depth only Y-tiled, so the GPU keeps a tiled copy, and
 * memsync brings memdraw's copy up to date when memdraw touches it.
 *
 * Register and state layouts: the Sandy Bridge PRM, Mesa's
 * genxml/gen60.xml and elk_inst.h, igt's rendercopy_gen6.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"

extern int (*gputri)(Memtriparam*, Rectangle, Point);
extern int gpuleft(char*);
extern int (*gpudraw)(Memdrawparam*);
extern int (*gpuyuv)(Memyuvparam*, Rectangle);
extern int hwaccel;
extern void (*gpuflush)(void);
extern int gpu2d;
extern ulong gpu2ddraws, gpu2dcalls;

enum {
	/* render command streamer */
	Rtail	= 0x2030/4,
	Rhead	= 0x2034/4,
	Rstart	= 0x2038/4,
	Rctl	= 0x203c/4,
	Acthd	= 0x2074/4,
	Ipehr	= 0x2068/4,
	Eir	= 0x20b0/4,
	Hwspga	= 0x4080/4,	/* the status page's graphics address */
	Arbmode	= 0x4030/4,	/* bit 4: tiled addresses swizzled */
	Fwake	= 0xA18C/4,	/* forcewake, and its ack */
	Fwack	= 0x130090/4,
	Gttflush	= 0x101008/4,	/* GFX_FLSH_CNTL: GTT TLB flush */
	Instpm	= 0x20c0/4,	/* the render ring's INSTPM: masked bits */
	Gdrst	= 0x941C/4,	/* GEN6_GDRST: bit 1 resets the render engine */
	Instdone	= 0x206c/4,	/* the render engine's units that are idle */
	Instdone1	= 0x207c/4,
	Instps	= 0x2070/4,
	Rpnswreq	= 0xA008/4,	/* the GPU clock asked for, 50 MHz units at bit 25 */
	Rpstat1	= 0xA01C/4,	/* GEN6_RPSTAT1: the clock now, 50 MHz units at bit 8 */
	Maxreset	= 3,	/* resets close together, then off */
	Resetgap	= 60,	/* seconds after which a reset is forgotten */
	Tlbinval	= 1<<9,
	Syncflush	= 1<<5,

	/*
	 * Graphics addresses this driver owns: from 1GB, above the
	 * aperture and stolen memory. The fixed part is kernel memory;
	 * from Gmaps to the GTT's end, images' pages are mapped for as
	 * long as the images live (Gmap).
	 */
	Gbase	= 1<<30,
	Ring	= Gbase,		/* 4K, the ring */
	Hws	= Gbase + 0x1000,	/* the status page */
	/*
	 * Batches go in slots, Nslot in turn, so that the CPU fills one
	 * while the GPU draws the others. A slot is Slotsz: its batch at
	 * 0x2000 (the first slot's Ring and Hws below it), state and the
	 * kernel at 0x10000, vertices from 0x20000 (Batch, State, Vbuf).
	 */
	Nslot	= 16,
	Slotsz	= 1<<20,
	Fixedend	= Gbase + Nslot*Slotsz,
	Gmaps	= Gbase + (16<<20),
	Gmapmin	= 256<<20,	/* the least space for them */
	Vidsz	= 256<<20,	/* the last of it, the video engine's (igfxvid.c) */

	Ringsz	= 4096,
	Seqno	= 0x30,		/* the status page's dword the ring stores to */
	Scratch	= 0x40,		/* its eight bytes for writes nothing reads */
	Tstamp	= 0x400,	/* the status page's timestamps, start and end, 16 bytes a slot */
	Tsns	= 80,		/* ns a timestamp tick: Gen6 counts at 12.5 MHz */

	/* state, offsets from State; dynamic state base is State */
	Ssurf	= 0,		/* RENDER_SURFACE_STATE: the target */
	Stex	= 0x20,		/* RENDER_SURFACE_STATE: the texture */
	Sbind	= 0x40,		/* binding table */
	Sccvp	= 0x80,		/* CC_VIEWPORT */
	Sblend	= 0xC0,		/* BLEND_STATE, 64-aligned */
	Sdepth	= 0x100,	/* DEPTH_STENCIL_STATE */
	Scc	= 0x140,	/* COLOR_CALC_STATE */
	Ssamp	= 0x180,	/* SAMPLER_STATE */
	Ssamp1	= 0x190,	/* those of a program's other sources, or a video call's table */
	Ssamp2	= 0x1A0,
	Sborder	= 0x200,	/* border colour: zero, transparent black */
	Syuv	= 0x280,	/* RENDER_SURFACE_STATE: a program's other sources, or u, v and the table of a video call */
	Skern	= 0x400,	/* the pixel shader, 64-aligned */
	Ssize	= 0x10000,

	Vfloats	= 12,		/* x y z w, r g b a, u v, the second u v */
	Vsize	= Vfloats*4,
	Maxv	= (Slotsz-0x20000)/Vsize/3*3,
	Maxside	= 8192,		/* a surface's width or height */
	/*
	 * Gen6 rasterizes wrongly past about 10000 pixels from the
	 * origin: triangles reaching more than Margin past the drawing
	 * rectangle are clipped to it (§7.3), and targets are kept to
	 * Maxrt a side, so that what is sent stays within Maxrt+Margin+
	 * Maxsnap.
	 */
	Margin	= 2000,
	Maxsnap	= 500,	/* the most a clipped vertex moves along its edge */
	Maxrt	= 6000,
	Maxclip	= 9,		/* a triangle clipped by four lines */
};

/* surface formats (isl_format) */
enum {
	B8G8R8A8	= 0x0C0,
	R8G8B8A8	= 0x0C7,
	B8G8R8X8	= 0x0E9,
	R8G8B8X8	= 0x0EB,
	L8	= 0x146,
	R32G32F	= 0x085,
	D24S8	= 2,	/* D24_UNORM_S8_UINT, its stencil unused: D24_UNORM_X8 drops computed depth's conversion */
	D16	= 5,
};

/*
 * An image's pages mapped in the GTT. The mapping stays while the
 * image lives, so that drawing with it again needs no new GTT entries
 * and no wait for the GPU. Its space is taken back, oldest first,
 * when it is wanted, after the last batch that used it; until then
 * a mapping the image let go of (freed, or mapped again elsewhere)
 * stays on the list, with no owner.
 */
typedef struct Gmap Gmap;
struct Gmap
{
	ulong	ga, n;	/* the graphics address, bytes */
	uintptr	p0, p1;	/* the kernel pages mapped */
	u32int	seq;	/* the last batch using them; ig.seq+1, the next one, during a call */
	Gmap	**owner;
	Gmap	*next;	/* made later */
};

/* the GPU's copy of a depth buffer */
typedef struct Zcopy Zcopy;
struct Zcopy
{
	uchar	*t;	/* Y-tiled */
	ulong	size;
	int	pitch;	/* bytes, a multiple of 128 */
	int	bpp;	/* bytes a pixel: 2 Z16, 4 Z24X8 or ZAUTO */
	Gmap	*m;	/* t's pages in the GTT */
	Rectangle	r;	/* the Memimage's */
	int	zero, width;
	int	state;
};

enum {
	Zcpu,	/* memdraw's copy is newer */
	Zgpu,	/* the GPU's copy is newer */
	Zsame,
};

/* Memdata.hw: what the GPU keeps of an image */
typedef struct Hw Hw;
struct Hw
{
	Gmap	*rt, *tex;	/* its pages, as a target and as a texture */
	Zcopy	*z;	/* a depth buffer's copy */
	u32int	seq;	/* the last batch that drew on or with the image */
	uchar	disc;	/* discards' look at the texels, plus 1; 0 not looked */
	Rectangle	discr;	/* of this rectangle of them */
};

static struct {
	int	init;	/* 1 ready, -1 off, 0 to start */
	int	resets;	/* after a batch did not finish, each within Resetgap of the last */
	int	maxthreads;	/* the pixel shader's on this part: 40 GT1, 80 GT2 */
	int	disjoint;	/* the call being made is igfxcopy's */
	uvlong	lastreset;	/* when the last was, in fastticks */
	VGAscr	*scr;
	u32int	*mmio;
	u32int	*gtt;
	ulong	ngtt;	/* entries */
	uvlong	apbase;	/* the aperture's physical address */
	int	swizzle;
	uchar	*fixed;	/* kernel memory at Gbase */
	u32int	seq;	/* the last batch's */
	int	slot;	/* the slot the next batch goes in */
	int	pend[Nslot];	/* the slot's batch not yet in busy */
	uvlong	busy;	/* timestamp ticks the batches took */
	u32int	slotseq[Nslot];	/* the batch last in each */
	Gmap	*ghead, *gtail;	/* the oldest mapping, the newest */
	ulong	glo, ghi, gnext;	/* their space, and where the next goes */
	ulong	vid;	/* the video engine's space; 0 none */
	float	*gv;	/* vertices of one call, before batching */
	int	ngv;
} ig;

#define	gpage(ga)	((void*)(ig.fixed + ((ga) - Gbase)))
#define	Batch	(Gbase + ig.slot*Slotsz + 0x2000)
#define	State	(Gbase + ig.slot*Slotsz + 0x10000)
#define	Vbuf	(Gbase + ig.slot*Slotsz + 0x20000)

static int	gpuidle(void);

/*
 * Draws of an opaque colour through a GREY8 mask (the glyphs of an
 * anti-aliased font), all with the same dst, mask and colour, queued
 * to go out as one batch: a batch a glyph would be slower than
 * memdraw. They go out before anything else touches dst or writes the
 * mask (dqtouch, at memsync), and before the screen is shown.
 */
enum {
	Maxq	= 2048,
	Mindraw	= 64*64,	/* pixels: below, one draw is left to memdraw */
};

typedef struct Dqent Dqent;
struct Dqent
{
	Rectangle	r;
	Point	mp;
};

static struct {
	Memimage	dst, src, mask;	/* copies: their clipr may change */
	ulong	srgba;
	Rectangle	bbox;	/* of the r's */
	int	n;
	int	replay;	/* memdraw draws them: igfxdraw stays out */
	Dqent	e[Maxq];
} dq;

static void	dqflush(void);
static void	dqtouch(Memdata*, int);

static float
uf(u32int u)
{
	union { float f; u32int u; } x;

	x.u = u;
	return x.f;
}

static u32int
fu(float f)
{
	u32int u;

	memmove(&u, &f, 4);
	return u;
}

static int	waitseq(u32int);

/*
 * TEST ONLY: vgactl's igfxtest n, bits of what to change:
 *	1	MI_MODE: timed vertex dispatch
 *	2	UCGCTL1, 2: clock gating off for four units
 *	4	GFX_MODE: translations dropped only when asked
 *	8	render cache, chicken bits, command order as in i915
 *	0x10	8 threads always
 *	0x20	the clock left low
 *	0x40	one batch at a time
 *	0x80	3D stays on, however many resets
 *	0x100	the engine idle before the GTT changes
 *	0x200	the SNB bits of the memory arbiter, as in i915
 *	0x400	no depth buffer: tiled all the same, as in Mesa
 *	0x800	no blit while the 3D engine draws
 *	0x1000	a shader's code stays where it is once written, for the
 *		instruction caches: the batch's slot has it otherwise, new
 *		code over old
 *	0x2000	40 threads in place of 80
 *	0x4000	the render sleep states (RC6) off
 *	0x8000	no blending: wrong pictures
 *	0x10000	the caches not dropped at a batch's start: wrong pictures now and then
 *	0x20000	a depth stall after the draw, too
 *	0x40000	blending as source times one plus target times zero
 *	0x80000	draw to memory of its own, not the image: nothing seen
 *	0x100000	that Y-tiled, 0x200000 X-tiled
 *	0x400000	that not in the last-level cache
 *	0x800000	go on after a page fault, as in i915 (GAB_CTL bit 8)
 *	0x1000000	no power event masked (PMINTRMSK): i915 has "hard hangs on
 *		looping batchbuffer" with GEN6_PM_UP_EI_EXPIRED masked
 *	0x2000000	the hardware's own count of busy time off (RP_CONTROL)
 */
ulong	igfxtest = 0x80;
static ulong	testnow;
static int	nhang;
static ulong	nremap;

typedef struct Treg Treg;
struct Treg {
	int	bit;
	ulong	reg;
	u32int	set, clr;
	int	masked;
	u32int	was;
};
static Treg treg[] = {
	{1, 0x209c, 1<<6, 0, 1},
	{2, 0x9400, 1<<5|1<<7, 0, 0},
	{2, 0x9404, 1<<11|1<<12, 0, 0},
	{4, 0x2520, 1<<13, 0, 1},
	{8, 0x2120, 0, 1<<0|1<<5, 1},
	{8, 0x2084, 1<<10, 0, 1},
	{8, 0x2090, 1<<5, 0, 1},
	{8, 0x20c0, 1<<7, 0, 1},
	{0x200, 0x14090, 1<<13, 0, 0},
	{0x200, 0x4090, 1<<10, 0, 0},
	{0x800000, 0x24000, 1<<8, 0, 0},
	{0x1000000, 0xa168, 0, ~0, 0},
	{0x2000000, 0xa024, 0, ~0, 0},
	{0x4000, 0xa090, 0, ~0, 0},
	{0x4000, 0xa094, 0, ~0, 0},
};

/* the power side: sleep control, state, what it is in, awake asked and had, clock control */
static void
testpower(void)
{
	print("igfxtest: rc %#ux %#ux core %#ux thread %#ux wake %#ux %#ux %#ux rp %#ux fifo %#ux %#ux\n",
		ig.mmio[0xa090/4], ig.mmio[0xa094/4], ig.mmio[0x138060/4], ig.mmio[0x13805c/4],
		ig.mmio[Fwake], ig.mmio[0xa188/4], ig.mmio[Fwack], ig.mmio[0xa024/4],
		ig.mmio[0x120000/4], ig.mmio[0x120008/4]);
	print("igfxtest: error %#ux done %#ux fault %#ux gab %#ux ecochk %#ux arb %#ux mbctl %#ux snpcr %#ux"
		" pmmask %#ux upei %#ux downei %#ux pmimr %#ux pmiir %#ux pmier %#ux limits %#ux\n",
		ig.mmio[0x40a0/4], ig.mmio[0x40b0/4], ig.mmio[0x4094/4], ig.mmio[0x24000/4],
		ig.mmio[0x4090/4], ig.mmio[Arbmode], ig.mmio[0x907c/4], ig.mmio[0x900c/4],
		ig.mmio[0xa168/4], ig.mmio[0xa068/4], ig.mmio[0xa06c/4], ig.mmio[0x44024/4], ig.mmio[0x44028/4], ig.mmio[0x4402c/4],
		ig.mmio[0xa014/4]);
}

enum {
	Privsz	= 8<<20,
	Privbits	= 0x80000|0x100000|0x200000|0x400000,
};
static uchar	*priv;
static ulong	privga;
static ulong	npriv;
/* waits' looks at the clock: gone back, by the most, before the wait's start (a false alarm before), on another processor */
static ulong	nback, nwrap, nmoved;
static vlong	maxback;
static void	testpriv(void);
static void	testheat(void);

/* the engine idle and its ring on */
static void
testapply(int fresh)
{
	Treg *t;
	u32int m, v;

	testnow = igfxtest;
	testpower();
	testheat();
	print("igfxtest %#lux:", testnow);
	for(t = treg; t < treg+nelem(treg); t++){
		if(fresh)
			t->was = ig.mmio[t->reg/4];
		m = t->set | t->clr;
		v = testnow & t->bit ? t->set : t->was & m;
		if(t->masked)
			ig.mmio[t->reg/4] = m<<16 | v;
		else
			ig.mmio[t->reg/4] = ig.mmio[t->reg/4] & ~m | v;
		print(" %lux %ux>%ux", t->reg, t->was, ig.mmio[t->reg/4]);
	}
	print("\n");
	if(testnow & Privbits)
		testpriv();
}

/*
 * GTT entries for the kernel pages of [p, e), from graphics address
 * ga: the physical page, its bits 39:32 in bits 11:4, bits 2:1 2 for
 * last-level cached (coherent with the CPU's caches), bit 0 valid.
 */
/*
 * Have the idle render engine drop its translations, the status
 * page's among them (i915's intel_ring_setup_status_page, Gen6):
 * after a reboot into this kernel the engine still holds the old
 * kernel's, and its batches and stores go to the old pages.
 */
static void
tlbinval(void)
{
	int i;

	ig.mmio[Instpm] = (Tlbinval|Syncflush)<<16 | Tlbinval | Syncflush;
	for(i = 0; i < 1000 && (ig.mmio[Instpm] & Syncflush) != 0; i++)
		microdelay(1);
	if(ig.mmio[Instpm] & Syncflush)
		print("igfx: the TLB invalidation did not finish\n");
}

/* a GTT entry for the page at pa: cached, valid */
static u32int
gttent(uvlong pa)
{
	return (u32int)pa & ~0xFFF | (u32int)(pa>>32 & 0xFF)<<4 | 2<<1 | 1;
}

static void
gttwrite(ulong ga, uintptr p, uintptr e)
{
	u32int *g;
	uvlong pa;

	if((igfxtest & 0x100) && ig.init > 0)
		waitseq(ig.seq);
	nremap++;
	g = ig.gtt + ga/BY2PG;
	for(p &= ~(uintptr)(BY2PG-1); p < e; p += BY2PG){
		pa = PADDR(p);
		if(pa < MiB || pa == 0x20050000 || pa == 0x20110000 || pa == 0x20130000
		|| pa == 0x20138000 || pa == 0x40004000)
			print("igfxtest: page %#llux, at %#lux, is one the GPU can't use\n", pa, ga);
		*g++ = gttent(pa);
	}
	USED(*(g-1));	/* posted: read one back */
	/* and drop the GPU's old translations (GFX_FLSH_CNTL, i915_ggtt_flush) */
	ig.mmio[Gttflush] = 1;
	USED(ig.mmio[Gttflush]);
}

static void
gttmap(ulong ga, uintptr p, uintptr e)
{
	gpuidle();		/* nothing in flight uses the old entries */
	gttwrite(ga, p, e);
	tlbinval();
}

/*
 * The engine reads ahead, past the end of what it is given, so it
 * uses entries next to an image's before anything is mapped there.
 * Until then they hold what was in them at power on, or what a kernel
 * before a kexec left: some are valid and lead to no memory at all,
 * and a read there stops the whole machine. Have every entry the
 * images' mappings may come to use lead to one page, all zeros.
 */
static int
gttfill(void)
{
	void *p;
	u32int e;
	ulong i;

	p = mallocalign(BY2PG, BY2PG, 0, 0);
	if(p == nil)
		return -1;
	memset(p, 0, BY2PG);
	e = gttent(PADDR(p));
	for(i = Gmaps/BY2PG; i < ig.ngtt; i++)
		ig.gtt[i] = e;
	USED(ig.gtt[i-1]);
	ig.mmio[Gttflush] = 1;
	USED(ig.mmio[Gttflush]);
	return 0;
}

/* the test's own target, at the top of the space, mapped anew each time */
static void
testpriv(void)
{
	ulong i;
	u32int e;

	if(priv == nil){
		if(ig.ghi - ig.glo < Gmapmin+Privsz
		|| (priv = mallocalign(Privsz, BY2PG, 0, 0)) == nil){
			print("igfxtest: no memory for a target\n");
			return;
		}
	}
	if(privga == 0){
		print("igfxtest: no space for a target\n");
		return;
	}
	for(i = 0; i < Privsz/BY2PG; i++){
		e = gttent(PADDR(priv + i*BY2PG));
		if(testnow & 0x400000)
			e = e & ~(3<<1) | 1<<1;
		ig.gtt[privga/BY2PG + i] = e;
	}
	USED(ig.gtt[privga/BY2PG]);
	ig.mmio[Gttflush] = 1;
	USED(ig.mmio[Gttflush]);
	tlbinval();
	print("igfxtest: a target at %#lux, entry %#ux\n", privga, ig.gtt[privga/BY2PG]);
}

static int	waitseq(u32int);

static void	hangdump(u32int);
int	igfxbltpending(void);
void	igfxbltwait(void);

/* an image lets go of its mapping */
static void
gdrop(Gmap **o)
{
	if(*o != nil){
		(*o)->owner = nil;
		*o = nil;
	}
}

/*
 * Take back the oldest mapping's space, after its last batch: 0, or -1.
 * One that the call being made uses stays: the next space is past it,
 * and it is the last to come round again. So does one of a call that
 * was left to memdraw half way, which looks the same.
 */
static int
gevict(void)
{
	Gmap *m;

	m = ig.ghead;
	if((int)(m->seq - ig.seq) > 0){
		ig.gnext = m->ga + m->n;
		if(m->next != nil){
			ig.ghead = m->next;
			m->next = nil;
			ig.gtail->next = m;
			ig.gtail = m;
		}
		return 0;
	}
	if(waitseq(m->seq) < 0)
		return -1;
	if(m->owner != nil)
		*m->owner = nil;
	ig.ghead = m->next;
	if(ig.ghead == nil)
		ig.gtail = nil;
	free(m);
	return 0;
}

/*
 * Map the pages [p0, p1) for *o. The space is taken in turn, and
 * what lies there was mapped longest ago, so the list stays in the
 * order of the addresses from gnext on, round to the start. The
 * space is not in use, so the batches in flight need not finish; the
 * next batch drops the GPU's old translations and texture cache
 * (mkbatch's TLB invalidation).
 */
static Gmap*
gmapnew(Gmap **o, uintptr p0, uintptr p1)
{
	Gmap *m;
	ulong n;
	int round;

	n = p1 - p0;
	if(n > ig.ghi - ig.glo)
		return nil;
	round = 0;
	for(;;){
		m = ig.ghead;
		if(n > ig.ghi - ig.gnext){
			if(m == nil || m->ga < ig.gnext){
				if(++round > 2)
					return nil;	/* no room between those in use */
				ig.gnext = ig.glo;
				continue;
			}
		}else if(m == nil || m->ga < ig.gnext || m->ga >= ig.gnext + n)
			break;
		if(gevict() < 0)
			return nil;
	}
	m = malloc(sizeof *m);
	if(m == nil)
		return nil;
	m->ga = ig.gnext;
	m->n = n;
	m->p0 = p0;
	m->p1 = p1;
	m->seq = ig.seq;
	m->owner = o;
	m->next = nil;
	gttwrite(m->ga, p0, p1);
	ig.gnext += n;
	if(ig.gtail != nil)
		ig.gtail->next = m;
	else
		ig.ghead = m;
	ig.gtail = m;
	*o = m;
	return m;
}

/*
 * The graphics address of the bytes [a, a+n) of an image's pixels,
 * in the aperture, or in its mapping *o, made if it does not hold
 * them; ~0 if they can't be mapped. The mapping is the next batch's
 * until gstamp.
 */
static ulong
gaddr(Gmap **o, uchar *a, ulong n)
{
	uintptr p0, p1, v;
	Gmap *m;

	v = (uintptr)ig.scr->vaddr;
	if(v != 0 && (uintptr)a >= v && (uintptr)a + n <= v + ig.scr->apsize)
		return ig.scr->paddr - ig.apbase + ((uintptr)a - v);
	if((uintptr)a < KZERO)
		return ~0;
	p0 = (uintptr)a & ~(uintptr)(BY2PG-1);
	p1 = ((uintptr)a + n + BY2PG-1) & ~(uintptr)(BY2PG-1);
	m = *o;
	if(m == nil || p0 < m->p0 || p1 > m->p1){
		gdrop(o);
		if((m = gmapnew(o, p0, p1)) == nil)
			return ~0;
	}
	m->seq = ig.seq + 1;
	return m->ga + ((uintptr)a - m->p0);
}

/* the mapping was used by the batches up to the last one sent */
static void
gstamp(Gmap *m)
{
	if(m != nil)
		m->seq = ig.seq;
}

/* the image's Hw, made if it has none; nil if it can't be */
static Hw*
gethw(Memdata *md)
{
	if(md->hw == nil)
		md->hw = mallocz(sizeof(Hw), 1);
	return md->hw;
}

/*
 * Wait for the batches that drew on or with an image (h its Hw): one
 * with no Hw never was. memsyncall goes off once none is in flight.
 */
static int
hwwait(Hw *h)
{
	if(h != nil && waitseq(h->seq) < 0)
		return -1;
	if(ig.init > 0 && (int)(((u32int*)gpage(Hws))[Seqno] - ig.seq) >= 0)
		memsyncall = igfxbltpending() != 0 || dq.n != 0;
	return 0;
}

/* the image's depth copy, if any */
static Zcopy*
zof(Memdata *md)
{
	Hw *h;

	h = md->hw;
	return h != nil ? h->z : nil;
}

/*
 * Reset the render engine alone (the blitter and the display go on),
 * as i915 does on a hang: 0, or -1 if it did not come out of reset.
 */
static int
engreset(void)
{
	int i;

	ig.mmio[Gdrst] = 1<<1;
	for(i = 0; i < 500 && (ig.mmio[Gdrst] & 1<<1) != 0; i++)
		microdelay(1000);
	return (ig.mmio[Gdrst] & 1<<1) != 0 ? -1 : 0;
}

/* TEST ONLY: did batch s end within us microseconds? */
static int
pokewait(u32int s, ulong us, char *what)
{
	u32int *h;
	uvlong t0, t;

	h = gpage(Hws);
	t0 = fastticks(nil);
	do{
		if((int)(h[Seqno] - s) >= 0){
			print("igfxtest: FREED by %s, after %llud us\n", what, fastticks2us(fastticks(nil) - t0));
			return 1;
		}
		t = fastticks2us(fastticks(nil) - t0);
		if(islo())
			sched();
	}while(t < us);
	return 0;
}

/* TEST ONLY: the units still busy, ten times over 100 ms, a line only when they change */
static void
pokeunits(void)
{
	int i;
	u32int a, b, p, h, a0, b0, p0, h0;

	a0 = b0 = p0 = h0 = 0;
	for(i = 0; i < 10; i++){
		a = ig.mmio[Instdone];
		b = ig.mmio[Instdone1];
		p = ig.mmio[Instps];
		h = ig.mmio[Acthd];
		if(i == 0 || a != a0 || b != b0 || p != p0 || h != h0)
			print("igfxtest: units %d: %#ux %#ux %#ux acthd %#ux\n", i, a, b, p, h);
		a0 = a; b0 = b; p0 = p; h0 = h;
		microdelay(10000);
	}
}

/* TEST ONLY: heat and power limits, in the log bits since last read */
static void
testheat(void)
{
	vlong c, p;

	c = p = 0;
	rdmsr(0x19c, &c);	/* IA32_THERM_STATUS */
	rdmsr(0x1b1, &p);	/* IA32_PACKAGE_THERM_STATUS */
	print("igfxtest: heat core %#llux package %#llux perf %#ux cap %#ux asked %#ux at %#ux\n",
		c, p, ig.mmio[0x145948/4], ig.mmio[0x145998/4], ig.mmio[Rpnswreq], ig.mmio[Rpstat1]);
	wrmsr(0x19c, 0);
	wrmsr(0x1b1, 0);
}

/*
 * TEST ONLY: the engine stands in batch s. Try one thing after the
 * other and see whether one makes it go on: which tells what it
 * waits for. 1 if one did.
 */
static int
testpoke(u32int s)
{
	int i;

	pokeunits();
	testheat();
	if(pokewait(s, 5000000, "waiting"))
		return 1;
	pokeunits();
	testpower();
	if(pokewait(s, 200000, "reading registers"))
		return 1;
	ig.mmio[Gttflush] = 1;
	USED(ig.mmio[Gttflush]);
	if(pokewait(s, 200000, "a GTT flush"))
		return 1;
	wbinvd();
	if(pokewait(s, 200000, "wbinvd"))
		return 1;
	ig.mmio[Rpnswreq] = (ig.mmio[0x145998/4] & 0xFF)<<25;
	if(pokewait(s, 200000, "the top clock"))
		return 1;
	ig.mmio[Rpnswreq] = (ig.mmio[0x145998/4]>>16 & 0xFF)<<25;
	if(pokewait(s, 200000, "the low clock"))
		return 1;
	ig.mmio[Fwake] = 0;
	USED(ig.mmio[Fwake]);
	i = pokewait(s, 200000, "letting it sleep");
	ig.mmio[Fwake] = 1;
	USED(ig.mmio[Fwake]);
	if(i || pokewait(s, 200000, "waking it"))
		return 1;
	ig.mmio[0xa090/4] = 0;
	ig.mmio[0xa094/4] = 0;
	ig.mmio[0xa024/4] = 0;
	if(pokewait(s, 200000, "sleep and busy control off"))
		return 1;
	ig.mmio[Instpm] = (Tlbinval|Syncflush)<<16 | Tlbinval | Syncflush;
	if(pokewait(s, 200000, "a TLB invalidation"))
		return 1;
	pokeunits();
	print("igfxtest: nothing freed it\n");
	return 0;
}

/*
 * Wait for the batch numbered s: 0, or -1 if it did not finish in 2 s.
 * Then the engine is reset, the batches in flight count as done (what
 * they drew may be partly lost), and igfxgo starts it again on the next
 * call. After Maxreset resets each within Resetgap seconds of the
 * one before, or a failed one, the driver stays off: a client that
 * hangs the engine again and again would stall the screen 2 s each
 * time. Hangs farther apart start the count again. The engine is
 * reset before it is left off, so that a kernel booted after (fshalt
 * -r) finds the ring idle and can take it.
 * The batches in flight may touch any image, and memsyncall has
 * memdraw call igfxsync, which waits, before it touches one.
 */
static int
waitseq(u32int s)
{
	u32int *h;
	uvlong t0, t1;
	vlong d;
	int i, m0;

	if(ig.init < 0)
		return -1;
	h = gpage(Hws);
	t0 = fastticks(nil);
	t1 = t0;
	m0 = m->machno;
	for(i = 0;; i++){
		if((int)(h[Seqno] - s) >= 0)
			return 0;
		if((i & 1023) == 1023){
			d = fastticks(nil) - t0;
			if((vlong)(t0 + d - t1) < 0){	/* since the last look */
				nback++;
				if((vlong)(t1 - t0) - d > maxback)
					maxback = (vlong)(t1 - t0) - d;
			}
			t1 = t0 + d;
			if(m->machno != m0){
				nmoved++;
				m0 = m->machno;
			}
			if(d < 0)
				nwrap++;
			else if(fastticks2us(d) > 2000000)	/* 2 s */
				break;
			if(islo())
				sched();
		}
	}
	print("igfx: the 3D engine did not finish batch %ud in 2 s: head %#ux tail %#ux acthd %#ux ipehr %#ux eir %#ux\n",
		s, ig.mmio[Rhead], ig.mmio[Rtail], ig.mmio[Acthd], ig.mmio[Ipehr], ig.mmio[Eir]);
	print("igfx: last done %ud, last sent %ud, hws %#ux\n", h[Seqno], ig.seq, ig.mmio[Hwspga]);
	print("igfxtest: hang %d with %#lux, %lud s after boot\n", ++nhang, testnow, TK2SEC(MACHP(0)->ticks));
	i = testpoke(s);
	if(i){
		testapply(0);
		return waitseq(s);
	}
	hangdump(ig.mmio[Acthd]);
	memsyncall = dq.n != 0;
	t0 = fastticks(nil);
	if(ig.resets > 0 && fastticks2us(t0 - ig.lastreset) > Resetgap*1000000ULL)
		ig.resets = 0;
	ig.lastreset = t0;
	/* reset even to turn off: a hung ring left to the next kernel keeps 3D off there too */
	if(engreset() < 0){
		print("igfx: 3D off, the engine did not come out of reset\n");
		ig.init = -1;
		return -1;
	}
	if(++ig.resets > Maxreset && (igfxtest & 0x80) == 0){
		print("igfx: 3D off, after %d resets\n", ig.resets-1);
		ig.init = -1;
		return -1;
	}
	h[Seqno] = ig.seq;
	memset(ig.pend, 0, sizeof ig.pend);
	ig.init = 0;
	print("igfx: the 3D engine reset, %d of %d\n", ig.resets, Maxreset);
	return -1;
}

void	igfxclkup(void);

/* wait for every batch; blits (vgaigfx) keep memsyncall set */
static int
gpuidle(void)
{
	if(!memsyncall)
		return 0;
	if(waitseq(ig.seq) < 0)
		return -1;
	memsyncall = igfxbltpending() != 0 || dq.n != 0;
	return 0;
}

/* TEST ONLY, before a blit */
void
igfxtestblt(void)
{
	if((igfxtest & 0x800) && ig.init > 0)
		waitseq(ig.seq);
}

/* TEST ONLY, for vgactl's reading */
char*
igfxtestread(char *p, char *e)
{
	return seprint(p, e, "igfxtest %#lux batches %lud hangs %d remaps %lud own %lud moved %lud back %lud max %lld wrap %lud %s\n", igfxtest, (ulong)ig.seq, nhang, nremap, npriv,
		nmoved, nback, maxback, nwrap,
		ig.init > 0 ? "on" : ig.init < 0 ? "off" : "to start");
}

/*
 * A batch's time from its start and end timestamps. The counter is
 * 36 bits (about 92 minutes at 12.5 MHz): a batch across its wrap
 * would count as 2^64 less a little, and gpubusy would go back.
 */
static uvlong
tdiff(uvlong *t)
{
	return (t[1] - t[0]) & ((1ULL<<36) - 1);
}

/* wait for the slot's last batch, before filling it */
static int
slotfree(void)
{
	uvlong *t;

	if(waitseq(ig.slotseq[ig.slot]) < 0)
		return -1;
	if(ig.pend[ig.slot]){
		t = (uvlong*)((uchar*)gpage(Hws) + Tstamp + 16*ig.slot);
		ig.busy += tdiff(t);
		ig.pend[ig.slot] = 0;
	}
	return 0;
}

/* vgactl's gpubusy: the batches' time on the GPU, done ones still in their slots too */
static uvlong
igfxbusy(void)
{
	u32int *h;
	uvlong *t, b;
	int s;

	h = gpage(Hws);
	b = ig.busy;
	for(s = 0; s < Nslot; s++){
		t = (uvlong*)((uchar*)h + Tstamp + 16*s);
		if(ig.pend[s] && (int)(h[Seqno] - ig.slotseq[s]) >= 0)
			b += tdiff(t);
	}
	return b*Tsns;
}

/* start the batch of n dwords in the slot, and move to the next */
static void
run(int n)
{
	u32int *r;
	int t;

	if(n*4 > State-Batch)
		panic("igfx: batch too long");
	igfxbltwait();		/* the batch may touch the screen */
	if(testnow != igfxtest){
		if(waitseq(ig.seq) >= 0)
			testapply(0);
	}
	if(ig.init <= 0){	/* reset just now: count it as sent */
		ig.seq++;
		((u32int*)gpage(Hws))[Seqno] = ig.seq;
		return;
	}
	r = gpage(Ring);
	t = ig.mmio[Rtail]/4;
	if(t + 8 > Ringsz/4){
		while(t < Ringsz/4)
			r[t++] = 0;
		t = 0;
	}
	ig.seq++;
	r[t++] = 0x31<<23 | 2<<6;	/* MI_BATCH_BUFFER_START, in the GTT */
	r[t++] = Batch;
	/*
	 * Flush the target and depth to memory, and only then store the
	 * batch's number: the flush's own post-sync write, as i915 does.
	 * A store after the flush may be seen before the last pixels are
	 * written.
	 */
	r[t++] = 0x7a000003;		/* PIPE_CONTROL */
	r[t++] = 1<<20 | 1<<14 | 1<<12 | 1<<1 | 1<<0;
	r[t++] = (Hws + Seqno*4) | 1<<2;	/* global GTT */
	r[t++] = ig.seq;
	r[t++] = 0;
	r[t++] = 0;			/* the tail is on 8 bytes */
	coherence();
	ig.mmio[Rtail] = (t*4) % Ringsz;
	ig.slotseq[ig.slot] = ig.seq;
	ig.pend[ig.slot] = 1;
	ig.slot = (ig.slot + 1) % Nslot;
	if((igfxtest & 0x20) == 0)
		igfxclkup();
	memsyncall = 1;
	if(igfxtest & 0x40)
		waitseq(ig.seq);
}

static int
igfxinit(void)
{
	VGAscr *scr;
	Pcidev *p;
	char *s;
	int i;

	if((s = getconf("*igfx3d")) != nil && atoi(s) == 0)
		return -1;
	scr = &vgascreen[0];
	if(scr->dev == nil || strcmp(scr->dev->name, "igfx") != 0 || scr->mmio == nil)
		return -1;
	p = scr->pci;
	switch(p->did){
	default:
		return -1;
	case 0x0102: case 0x0106: case 0x010a:	/* Sandy Bridge GT1 */
		ig.maxthreads = 40;
		break;
	case 0x0112: case 0x0116: case 0x0122: case 0x0126:	/* GT2 */
		ig.maxthreads = 80;
		break;
	}
	ig.scr = scr;
	ig.mmio = (u32int*)scr->mmio;
	ig.gtt = (u32int*)((uchar*)scr->mmio + p->mem[0].size/2);
	ig.ngtt = p->mem[0].size/2/4;
	ig.apbase = p->mem[2].bar & ~0xFULL;
	if((uvlong)ig.ngtt*BY2PG < (uvlong)Gmaps + Gmapmin){
		print("igfx: a GTT of %lud pages is too small\n", ig.ngtt);
		return -1;
	}
	if((ig.mmio[Fwack] & 1) == 0){
		ig.mmio[Fwake] = 1;
		for(i = 0; i < 1000 && (ig.mmio[Fwack] & 1) == 0; i++)
			microdelay(10);
		if((ig.mmio[Fwack] & 1) == 0){
			print("igfx: no forcewake\n");
			return -1;
		}
	}
	/*
	 * A kernel before a reboot (fshalt -r) may have left the ring
	 * on; idle, it is ours to take. A busy one is left alone: a
	 * reset of a ring hung across a kexec hung the machine.
	 */
	if(ig.mmio[Rctl] & 1){
		if((ig.mmio[Rhead] & 0x1FFFFC) != (ig.mmio[Rtail] & 0x1FFFF8)){
			print("igfx: the render ring is busy\n");
			return -1;
		}
		ig.mmio[Rctl] = 0;
		USED(ig.mmio[Rctl]);
	}
	ig.swizzle = (ig.mmio[Arbmode] & 1<<4) != 0;
	if(ig.fixed == nil){
		ig.fixed = mallocalign(Fixedend-Gbase, BY2PG, 0, 0);
		if(ig.fixed == nil)
			return -1;
		memset(ig.fixed, 0, Fixedend-Gbase);
	}
	gttmap(Gbase, (uintptr)ig.fixed, (uintptr)ig.fixed + (Fixedend-Gbase));
	if(ig.glo == 0 && gttfill() < 0)
		return -1;
	if(ig.glo == 0){	/* kept, and the mappings, if 3D starts again */
		ig.glo = ig.gnext = Gmaps;
		ig.ghi = (uvlong)ig.ngtt*BY2PG > 0xFFFFF000ULL ? 0xFFFFF000 : ig.ngtt*BY2PG;
		if(ig.ghi - ig.glo >= Gmapmin+Vidsz){
			ig.ghi -= Vidsz;
			ig.vid = ig.ghi;
		}
		if(ig.ghi - ig.glo >= Gmapmin+Privsz){	/* TEST ONLY */
			ig.ghi -= Privsz;
			privga = ig.ghi;
		}
	}
	ig.mmio[Hwspga] = Hws;
	USED(ig.mmio[Hwspga]);
	tlbinval();
	ig.mmio[Rctl] = 0;
	ig.mmio[Rhead] = 0;
	ig.mmio[Rtail] = 0;
	ig.mmio[Rstart] = Ring;
	ig.mmio[Rctl] = 1;	/* enabled, one page */
	for(i = 0; i < 1000 && (ig.mmio[Rctl] & 1) == 0; i++)
		microdelay(10);
	if((ig.mmio[Rctl] & 1) == 0){
		print("igfx: the render ring did not start\n");
		return -1;
	}
	{
		static int once;

		testapply(!once);
		once = 1;
	}
	print("igfx: 3D engine on%s\n", ig.swizzle ? ", swizzled tiles" : "");
	return 1;
}

/*
 * The pixel shader, assembled. A Gen6 instruction is four dwords,
 * here in align1 mode (Sandy Bridge PRM vol. 4 part 2; Mesa's
 * elk_inst.h, Gfx6 column):
 *
 *	dw0	bits 6:0 opcode; 8 access mode 0, align1; 13:12 quarter
 *		control, which eight channels of the execution mask an
 *		instruction of eight in a SIMD16 thread uses (1: the
 *		second); 23:21 execution size, 3 for 8 channels, 4 for
 *		16; 27:24, for send, the shared function (SFID).
 *	dw1	1:0 dst register file (0 ARF, 1 GRF, 2 MRF), 4:2 dst
 *		type (1 D, 2 UW, 7 F); 6:5 src0 file, 9:7 src0 type;
 *		11:10 src1 file (3 immediate), 14:12 src1 type; 20:16
 *		dst subregister, in bytes; 28:21 dst register; 30:29 dst
 *		horizontal stride, 1.
 *	dw2	src0: 4:0 subregister in bytes; 12:5 register; 17:16
 *		horizontal stride, 20:18 width, 24:21 vertical stride,
 *		each as log2+1 (0 for 0). <0;1,0> is all 0, one value
 *		for every channel; <8;8,1> is 0x8D, eight consecutive
 *		floats a register, as a SIMD16 operand over two.
 *	dw3	src1, as dw2; or a send's message descriptor.
 *
 * The thread's payload (3DSTATE_WM below), SIMD16: g0-g1 the header;
 * then four registers for each set of barycentrics enabled,
 * perspective first (the u, v plane's), then non-perspective (c's,
 * linear on the screen, §5.2): pixels 0-7 in the first two, 8-15 in
 * the next. Then the attributes' setup: c, attribute 0, in two
 * registers, a channel's plane (dx, dy, -, C0) in four floats, R at
 * byte 0, G 16, B 0 of the next, A 16; u v, attribute 1, in one, u's
 * plane at byte 0, v's at 16. Constant interpolation (flat c) leaves
 * the provoking vertex's value as C0. A shader that kills pixels gets
 * the source depth, two registers, between the barycentrics and the
 * setup: killing makes Gen6 test and write depth after the shader,
 * from the depth the shader returns, and without that the depth it
 * writes is wrong.
 *
 * The message registers: m2-m5 u, v for the sampler; m2-m9 R, G, B, A
 * for the render target write, two registers a channel.
 */
enum {
	Ofmov	= 0x01,
	Ofmul	= 0x41,
	Ofadd	= 0x40,
	Ofsel	= 0x02,
	Sat	= 1<<31,	/* dw0: saturate the result to [0, 1] */
	Cge	= 4<<24,	/* dw0: conditional modifier ge; sel.ge is max */
	Ofsend	= 0x31,
	Ofpln	= 0x5a,
	Ofnop	= 0x7e,

	Farf	= 0,
	Fgrf	= 1,
	Fmrf	= 2,
	Fimm	= 3,
	Fnone	= 4,	/* an unused src1: encoded as ARF, type 0 */

	Td	= 1,
	Tuw	= 2,
	Tf	= 7,

	Rscalar	= 0,		/* <0;1,0> */
	Rvec8	= 0x8D,		/* <8;8,1> */

	Sfsampler	= 2,
	Sfrender	= 5,
};

typedef struct Op Op;
struct Op
{
	int	file, type, nr, sub, region;
};

static Op
operand(int file, int nr, int sub, int region)
{
	Op o;

	o.file = file;
	o.type = Tf;
	if(file == Fnone){
		file = Farf;
		o.type = 0;
	}
	o.file = file;
	o.nr = nr;
	o.sub = sub;
	o.region = region;
	return o;
}

#define	grf(nr, sub, region)	operand(Fgrf, nr, sub, region)
#define	mrf(nr)	operand(Fmrf, nr, 0, 0)
#define	none	operand(Fnone, 0, 0, 0)
#define	imm	operand(Fimm, 0, 0, 0)	/* a float; dw3 set after */

static u32int*
inst(u32int *k, int op, int esize, int qtr, Op d, Op s0, Op s1)
{
	k[0] = op | qtr<<12 | esize<<21;
	k[1] = d.file | d.type<<2 | s0.file<<5 | s0.type<<7
		| s1.file<<10 | s1.type<<12 | d.sub<<16 | d.nr<<21 | 1<<29;
	k[2] = s0.sub | s0.nr<<5 | s0.region<<16;
	k[3] = s1.sub | s1.nr<<5 | s1.region<<16;
	return k+4;
}

/* a plane (attribute channel) at the pixels' barycentrics b, into d and d+1 */
static u32int*
pln(u32int *k, Op d, int reg, int sub, int b)
{
	Op d1;

	d1 = d;
	d1.nr++;
	k = inst(k, Ofpln, 3, 0, d, grf(reg, sub, Rscalar), grf(b, 0, Rvec8));
	return inst(k, Ofpln, 3, 1, d1, grf(reg, sub, Rscalar), grf(b+2, 0, Rvec8));
}

/*
 * send(16) d m(msg), the descriptor desc: dw0 bits 27:24 the shared
 * function; src1 an immediate D, the descriptor, whose bits are:
 * 31 end of thread; 28:25 message length in registers; 24:20
 * reply length; 19 header present; and the function's own below 19.
 */
static u32int*
send(u32int *k, int sfid, int dreg, int dfile, int msg, u32int desc)
{
	k[0] = Ofsend | 4<<21 | sfid<<24;
	k[1] = dfile | Tuw<<2 | Fmrf<<5 | Td<<7 | Fimm<<10 | Td<<12 | dreg<<21 | 1<<29;
	k[2] = msg<<5;
	k[3] = desc;
	return k+4;
}

/*
 * The kernel for a 'V'. Attribute 1 is the pixel's column and row in
 * a table of two rows, then the constants 1/4 and 3/4, the middles of
 * those: a column's or a row's texel holds where to sample the luma
 * plane, and where the chroma planes, worked out by memdraw's code so
 * that both take the same samples; only the sampler's fractions, of 8
 * bits, differ. m holds what each channel takes of y, u, v and 1.
 *
 * g20 is the column's texel, g28 the row's, g36 y, g44 u, g52 v.
 */
static void
mkyuvkernel(u32int *k, double m[3][4])
{
	int i, ch;
	Op t;

	for(i = 0; i < 2; i++){		/* sampler 1, entry 4 */
		k = pln(k, mrf(2), 8, 16*i, 2);
		k = inst(k, Ofmov, 4, 0, mrf(4), grf(9, 16*i+12, Rscalar), none);
		k = send(k, Sfsampler, 20+8*i, Fgrf, 2, 4<<25 | 8<<20 | 2<<16 | 0<<12 | 1<<8 | 4);
	}
	for(i = 0; i < 3; i++){		/* sampler 0, entries 1 to 3 */
		ch = 2*(i != 0);
		k = inst(k, Ofmov, 4, 0, mrf(2), grf(20+ch, 0, Rvec8), none);
		k = inst(k, Ofmov, 4, 0, mrf(4), grf(28+ch, 0, Rvec8), none);
		k = send(k, Sfsampler, 36+8*i, Fgrf, 2, 4<<25 | 8<<20 | 2<<16 | 0<<12 | 0<<8 | i+1);
	}
	for(ch = 0; ch < 3; ch++){
		t = grf(60, 0, 0);
		k = inst(k, Ofmul, 4, 0, t, grf(36, 0, Rvec8), imm);
		k[-1] = fu(m[ch][0]);
		for(i = 1; i < 3; i++){
			if(m[ch][i] == 0)
				continue;
			k = inst(k, Ofmul, 4, 0, grf(62, 0, 0), grf(36+8*i, 0, Rvec8), imm);
			k[-1] = fu(m[ch][i]);
			k = inst(k, Ofadd, 4, 0, t, grf(60, 0, Rvec8), grf(62, 0, Rvec8));
		}
		k = inst(k, Ofadd, 4, 0, mrf(2+2*ch), grf(60, 0, Rvec8), imm);
		k[-4] |= Sat;
		k[-1] = fu(m[ch][3]);
	}
	/* alpha: c's, 1; then the write, as mkkernel's */
	k = inst(k, Ofmov, 4, 0, mrf(8), grf(7, 16+12, Rscalar), none);
	k = send(k, Sfrender, 0x20, Farf, 2, 1<<31 | 8<<25 | 0<<20 | 12<<13 | 1<<12);
	for(ch = 0; ch < 8; ch++){	/* the EU prefetches past the end */
		k[0] = Ofnop;
		k[1] = k[2] = k[3] = 0;
		k += 4;
	}
}

/*
 * What the discard rule (§4) does to the call's fragments: Kclear if
 * none has alpha 0, Kkill if some may be transparent black, which it
 * drops, Kadd if some may be additive (alpha 0, colour not), which
 * it draws but keeps out of the depth buffer.
 */
enum {
	Kclear,
	Kkill,
	Kadd,
};

static int
alphazero(u32int t)
{
	return (t & 0xFF) == 0 ? (t == 0 ? Kkill : Kadd) : Kclear;
}

/* the rule for the texels of src alone: a plain loop over words */
static int
texdiscards(Memimage *src)
{
	int x, y, r, sh, w;
	u32int t, *p;

	r = Kclear;
	sh = src->chan == RGBA32 ? 0 : 24;
	w = Dx(src->r);
	for(y = src->r.min.y; y < src->r.max.y; y++){
		p = (u32int*)byteaddr(src, Pt(src->r.min.x, y));
		for(x = 0; x < w; x++){
			t = p[x];
			if((t>>sh & 0xFF) == 0 && t != 0)
				return Kadd;
			if(t == 0)
				r = Kkill;
		}
	}
	return r;
}

static int
discards(Memimage *src, Vertex *v, int n, int plain, ulong srgba)
{
	int i, k, r;
	Hw *h;

	r = Kclear;
	for(i = 0; i < n; i++)
		if((k = alphazero(v[i].c)) > r)
			r = k;
	if(plain){
		if((k = alphazero(srgba)) > r)
			r = k;
		return r;
	}
	if(src->depth != 32 || src->chan == XRGB32 || src->chan == XBGR32 || r == Kadd)
		return r;
	/*
	 * Looking at every texel takes long for a big texture drawn
	 * often (Warzone 2100's take a whole CPU): the answer is kept
	 * with the image until it is drawn on (igfxsync, or by the GPU).
	 */
	h = ishwimage(src) ? nil : gethw(src->data);
	if(h != nil && h->disc != 0 && eqrect(h->discr, src->r))
		k = h->disc - 1;
	else{
		k = texdiscards(src);
		if(h != nil){
			h->disc = k + 1;
			h->discr = src->r;
		}
	}
	return k > r ? k : r;
}

/*
 * Tiled depth: a 4K tile is 128 bytes by 32 rows, stored as columns
 * 16 bytes wide; tiles go row by row across the pitch. With swizzling
 * on, address bit 6 is xored with bit 9.
 */
static ulong
ztile(Zcopy *z, int x, int y)
{
	ulong o, xb;

	xb = x*z->bpp;
	o = (y/32)*z->pitch*32 + (xb/128)*4096 + (xb%128/16)*512 + (y%32)*16 + xb%16;
	if(ig.swizzle)
		o ^= o>>3 & 64;
	return o;
}

/* memdraw's depth (Z24X8: the top 24 bits) to the GPU's, and back */
static void
zupload(Memimage *i, Zcopy *z)
{
	int x, y;
	uchar *p;
	u32int v;

	for(y = 0; y < Dy(z->r); y++){
		p = byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		for(x = 0; x < Dx(z->r); x++){
			if(z->bpp == 2){
				*(u16int*)(z->t + ztile(z, x, y)) = p[0] | p[1]<<8;
				p += 2;
			}else{
				v = p[0] | p[1]<<8 | p[2]<<16 | p[3]<<24;
				*(u32int*)(z->t + ztile(z, x, y)) = v>>8;
				p += 4;
			}
		}
	}
}

static void
zdownload(Memimage *i, Zcopy *z)
{
	int x, y;
	uchar *p;
	u32int v;

	for(y = 0; y < Dy(z->r); y++){
		p = byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		for(x = 0; x < Dx(z->r); x++){
			if(z->bpp == 2){
				v = *(u16int*)(z->t + ztile(z, x, y));
				p[0] = v;
				p[1] = v>>8;
				p += 2;
			}else{
				v = *(u32int*)(z->t + ztile(z, x, y)) << 8;
				p[0] = v;
				p[1] = v>>8;
				p[2] = v>>16;
				p[3] = v>>24;
				p += 4;
			}
		}
	}
}

/* the GPU's copy of zbuf, made the first time; nil if it can't be */
static Zcopy*
getz(Memimage *zb)
{
	Zcopy *z;
	Hw *h;
	int bpp, rows;

	if((h = gethw(zb->data)) == nil)
		return nil;
	z = h->z;
	if(z != nil){
		if(!eqrect(z->r, zb->r) || z->zero != zb->zero || z->width != zb->width)
			return nil;	/* another image of the same data */
		return z;
	}
	switch(zb->chan){
	case Z16:
		bpp = 2;
		break;
	case Z24X8:
	case ZAUTO:	/* the best the GPU has: D24, as Z24X8 */
		bpp = 4;
		break;
	default:
		return nil;
	}
	if(Dx(zb->r) > Maxside || Dy(zb->r) > Maxside)
		return nil;
	z = mallocz(sizeof *z, 1);
	if(z == nil)
		return nil;
	z->bpp = bpp;
	z->r = zb->r;
	z->zero = zb->zero;
	z->width = zb->width;
	z->pitch = (Dx(zb->r)*bpp + 127) & ~127;
	rows = (Dy(zb->r) + 31) & ~31;
	z->size = z->pitch*rows;
	if(z->size > ig.ghi - ig.glo || (z->t = mallocalign(z->size, BY2PG, 0, 0)) == nil){
		free(z);
		return nil;
	}
	z->state = Zcpu;
	h->z = z;
	return z;
}

static int	seqdone(ulong);
static void	drophw(Memdata*);

/* memsynchook: memdraw is about to touch r of i */
static void
igfxsync(Memimage *i, Rectangle r, int mode)
{
	Zcopy *z;

	if(dq.n != 0)
		dqtouch(i != nil ? i->data : nil, mode);
	if(i == nil){		/* the image pool may move blocks */
		gpuidle();
		igfxbltwait();
		memreap(seqdone, drophw);
		return;
	}
	if(ishwimage(i))
		igfxbltwait();	/* the blits, on the screen */
	hwwait(i->data->hw);
	if(mode == Mwait)
		return;
	if(mode != Mread && i->data->hw != nil)
		((Hw*)i->data->hw)->disc = 0;	/* the CPU draws on it */
	z = zof(i->data);
	if(z == nil || !eqrect(z->r, i->r))
		return;
	switch(mode){
	case Mread:
		if(z->state == Zgpu){
			zdownload(i, z);
			z->state = Zsame;
		}
		break;
	case Mwrite:
		if(z->state == Zgpu)
			zdownload(i, z);
		z->state = Zcpu;
		break;
	case Mover:
		if(z->state == Zgpu && !rectinrect(z->r, r))
			zdownload(i, z);	/* the rest of it */
		z->state = Zcpu;
		break;
	}
}

/* s's batch is done, or the engine is off */
static int
seqdone(ulong s)
{
	return ig.init <= 0 || (int)(((u32int*)gpage(Hws))[Seqno] - (u32int)s) >= 0;
}

/* the GPU is done with md, and md is about to go */
static void
drophw(Memdata *md)
{
	Hw *h;
	Zcopy *z;

	h = md->hw;
	md->hw = nil;
	if(h == nil)
		return;
	gdrop(&h->rt);
	gdrop(&h->tex);
	z = h->z;
	if(z != nil){
		gdrop(&z->m);
		free(z->t);
		free(z);
	}
	free(h);
}

/* memfreehook: 1 if the pixels are still used and freed later */
static int
igfxfreed(Memdata *md)
{
	Hw *h;

	if(dq.n != 0)
		dqtouch(md, Mwrite);
	memreap(seqdone, drophw);
	h = md->hw;
	if(h != nil && md->allocd && !seqdone(h->seq)){
		memkeep(md, h->seq);
		return 1;
	}
	hwwait(h);
	drophw(md);
	return 0;
}

/*
 * gpudraw: a depth buffer the GPU keeps, cleared whole from a 1×1
 * replicated buffer of its format (the raw copy of §2.2), is cleared
 * in the GPU's copy alone.
 */
static int	igfxzclear(Zcopy*, u32int);
static int	igfxtri(Memtriparam*, Rectangle, Point);
static int	igfxon(void);

enum {
	Mincopy	= 256*256,	/* pixels: below, the CPU's copy is as fast */
};

/*
 * gpudraw: a copy of an image the GPU drew on (a finished frame, at
 * swap) to another, as two 1:1 triangles sampled at the nearest
 * texel, which is exact. It is queued after the batches that drew
 * the frame, with no wait. The triangles share no pixel, so the call
 * takes every pixel shader thread (Call.disjoint); 0 leaves it to
 * the CPU.
 */
static int
igfxcopy(Memdrawparam *par)
{
	Memimage *src, *dst;
	Memtriparam t;
	Vertex v[6];
	Point d;
	Hw *h;
	int i, r;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	src = par->src;
	dst = par->dst;
	h = src->data->hw;
	if(!hwaccel || ig.init <= 0 || h == nil || h->rt == nil)
		return 0;	/* the GPU never drew on it */
	if(src->chan != dst->chan || (src->flags & Frepl) != 0
	|| (par->state & Fullmask) != Fullmask)
		return 0;
	if(par->op != S && !(par->op == SoverD && (src->flags & Falpha) == 0))
		return 0;
	d = subpt(par->r.max, par->r.min);
	if(d.x*d.y < Mincopy || !eqpt(d, subpt(par->sr.max, par->sr.min)))
		return 0;
	memset(v, 0, sizeof v);
	for(i = 0; i < 6; i++){
		v[i].xy.x = (corner[i] & 1 ? par->r.max.x : par->r.min.x) << 4;
		v[i].xy.y = (corner[i] & 2 ? par->r.max.y : par->r.min.y) << 4;
		v[i].uv.x = (corner[i] & 1 ? d.x : 0) << 16;
		v[i].uv.y = (corner[i] & 2 ? d.y : 0) << 16;
		v[i].q = ~0;
		v[i].c = ~0;
	}
	memset(&t, 0, sizeof t);
	t.dst = dst;
	t.src = src;
	t.sp = par->sr.min;
	t.v = v;
	t.n = 6;
	t.op = S;
	t.r = par->r;
	ig.disjoint = 1;
	r = igfxtri(&t, par->r, ZP);
	ig.disjoint = 0;
	return r;
}

/*
 * gpudraw: a big SoverD through a full mask, of an image with alpha
 * or a translucent colour, as igfxcopy's two triangles. The shader's
 * colour is the source's, and the blender rounds the rest once; near
 * a half it may go the other way than memdraw, one off.
 */
static int
igfxblend(Memdrawparam *par)
{
	Memimage *src;
	Memtriparam t;
	Vertex v[6];
	Point d;
	int i, r;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	src = par->src;
	if(par->op != SoverD || (par->state & Fullmask) != Fullmask)
		return 0;
	if(par->state & Simplesrc){
		if((par->srgba & 0xFF) == 0xFF)
			return 0;
	}else if((src->flags & Falpha) == 0 || src->depth != 32)
		return 0;
	d = subpt(par->r.max, par->r.min);
	if(d.x*d.y < Mindraw)
		return 0;
	memset(v, 0, sizeof v);
	for(i = 0; i < 6; i++){
		v[i].xy.x = (corner[i] & 1 ? par->r.max.x : par->r.min.x) << 4;
		v[i].xy.y = (corner[i] & 2 ? par->r.max.y : par->r.min.y) << 4;
		v[i].uv.x = (corner[i] & 1 ? d.x : 0) << 16;
		v[i].uv.y = (corner[i] & 2 ? d.y : 0) << 16;
		v[i].q = ~0;
		v[i].c = ~0;
	}
	memset(&t, 0, sizeof t);
	t.dst = par->dst;
	t.src = src;
	t.sp = par->sr.min;
	t.v = v;
	t.n = 6;
	t.op = SoverD;
	t.r = par->r;
	ig.disjoint = 1;
	r = igfxtri(&t, par->r, ZP);
	ig.disjoint = 0;
	if(r){
		gpu2ddraws++;
		gpu2dcalls++;
	}
	return r;
}

/* gpudraw: queue a draw of an opaque colour through a GREY8 mask */
static int
dqadd(Memdrawparam *par)
{
	Memimage *dst, *mask;

	dst = par->dst;
	mask = par->mask;
	if(par->op != SoverD || mask == nil || (par->state & Fullmask) == Fullmask)
		return 0;
	if((par->state & Simplesrc) == 0 || (par->srgba & 0xFF) != 0xFF)
		return 0;
	if(mask->chan != GREY8 || (mask->flags & Frepl) != 0)
		return 0;
	if(dst->chan != XRGB32 && dst->chan != ARGB32 || dst->flags & Fbuf
	|| !memapart(dst->data))
		return 0;
	if(mask->data == dst->data || Dx(mask->r) > Maxside || Dy(mask->r) > Maxside
	|| Dx(dst->r) > Maxrt || Dy(dst->r) > Maxrt)
		return 0;
	if(dq.n != 0 && (dq.n == Maxq || par->srgba != dq.srgba
	|| dst->data != dq.dst.data || dst->zero != dq.dst.zero
	|| dst->width != dq.dst.width || !eqrect(dst->r, dq.dst.r)
	|| mask->data != dq.mask.data || mask->zero != dq.mask.zero
	|| mask->width != dq.mask.width || !eqrect(mask->r, dq.mask.r)))
		dqflush();
	if(dq.n == 0){
		dq.dst = *dst;
		dq.dst.clipr = dst->r;
		dq.dst.layer = nil;
		dq.src = *par->src;
		dq.src.layer = nil;
		dq.mask = *mask;
		dq.mask.clipr = mask->r;
		dq.mask.layer = nil;
		dq.srgba = par->srgba;
		dq.bbox = par->r;
	}else
		combinerect(&dq.bbox, par->r);
	dq.e[dq.n].r = par->r;
	dq.e[dq.n].mp = par->mr.min;
	dq.n++;
	gpu2ddraws++;
	memsyncall = 1;		/* memdraw asks before it touches them */
	return 1;
}

/*
 * Whether a 'd' may go to the GPU now. Not with a Lock held: the
 * console draws under one, where starting the engine, which prints,
 * would wait for that lock for ever, and nothing may sleep.
 */
static int
may2d(void)
{
	return gpu2d && hwaccel && up != nil && islo() && up->nlocks == 0;
}

static int
igfx2d(Memdrawparam *par)
{
	if(!may2d())
		return 0;
	if(ig.init <= 0 && !igfxon())
		return 0;
	return dqadd(par) || igfxblend(par);
}

static int
igfxdraw(Memdrawparam *par)
{
	Memimage *dst;
	Zcopy *z;
	u32int v;
	ulong i;

	if(dq.replay)
		return 0;
	dst = par->dst;
	z = zof(dst->data);
	if(hwaccel && ig.init > 0 && z != nil && eqrect(par->r, dst->r) && eqrect(z->r, dst->r)
	&& par->op == S && (par->state & (Simplesrc|Fullmask)) == (Simplesrc|Fullmask)
	&& par->src->chan == dst->chan){
		v = par->sval;
		v = z->bpp == 2 ? v & 0xFFFF : v >> 8;
		/* on the ring, after the batches using it */
		if(igfxzclear(z, v)){
			((Hw*)dst->data->hw)->seq = ig.seq;
			return 1;
		}
		/* else on the CPU, after them */
		if(hwwait(dst->data->hw) < 0)
			return 0;
		if(z->bpp == 2)
			v |= v<<16;
		for(i = 0; i < z->size; i += 4)
			*(u32int*)(z->t + i) = v;
		z->state = Zgpu;
		return 1;
	}
	if(igfxcopy(par) || igfx2d(par))
		return 1;
	if(dq.n != 0){
		dqtouch(dst->data, Mwrite);
		if(par->src != nil)
			dqtouch(par->src->data, Mread);
		if(par->mask != nil)
			dqtouch(par->mask->data, Mread);
	}
	/* what the CPU or the blitter draws waits for the batches using its images */
	hwwait(dst->data->hw);
	if(par->src != nil)
		hwwait(par->src->data->hw);
	if(par->mask != nil)
		hwwait(par->mask->data->hw);
	return 0;
}

/* a source's place in the texture unit */
typedef struct Mtex Mtex;
struct Mtex
{
	int	wrapu, wrapv;	/* replicated, and not clamped */
	int	nearest;
	int	mixed;		/* of the planes read by its u, v, some are nearest, some not */
	int	bx, by;		/* sp - src->r.min */
	int	tw, th;
	double	itw, ith;	/* 1/tw, 1/th */
};

typedef struct Map Map;
struct Map
{
	Point	o;		/* the target's origin, in dst */
	int	tex;		/* textures, 0 to 2 */
	Mtex	t[2];		/* the second for a second u, v (Pmul) */
	int	zbits;		/* 16, 24, or 0 */
	int	flat;		/* c the same at the vertices: kept exact */
	double	zs, zb;		/* depth as z·zs + zb (emit) */
	ulong	srgba;		/* a plain colour, when !tex */
	Rectangle	clip;	/* r and Margin round it, from o */
};

typedef struct Pt2 Pt2;
struct Pt2
{
	double	x, y;
	int	on;	/* edges of the triangle it is on: bit i, v[i] to v[i+1] */
};

static int
calc11(int a, int b)
{
	int t;

	t = a*b + 128;
	return (t + (t>>8)) >> 8;
}

/* a vertex for the GPU; x, y in 28.4 from the origin, q in (0, 1] */
static void
emit(Map *m, float *g, double x, double y, double z, double c[4], double q, double *u, double *v)
{
	double k;
	int i;

	g[0] = x*(1.0/16);
	g[1] = y*(1.0/16);
	g[2] = z*m->zs + m->zb;		/* the depth mapping, set in igfxtri */
	g[3] = q;
	for(i = 0; i < 4; i++){
		k = c[i];
		if(!m->tex)
			k = calc11(k, m->srgba >> (24-8*i) & 0xFF);
		g[4+i] = k*(1.0/255);
	}
	g[8] = u[0]*m->t[0].itw;
	g[9] = v[0]*m->t[0].ith;
	g[10] = u[1]*m->t[1].itw;
	g[11] = v[1]*m->t[1].ith;
}

static double
grid(double x)
{
	return x < 0 ? -(vlong)(-x+0.5) : (vlong)(x+0.5);
}

static vlong
gcd(vlong a, vlong b)
{
	vlong t;

	if(a < 0)
		a = -a;
	if(b < 0)
		b = -b;
	while(b != 0){
		t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/*
 * A clipped vertex to the 28.4 grid. One on an edge of the triangle
 * goes to the nearest grid point on that edge, so that the edge, and
 * the pixel centres it passes through (ties), stay exactly as they
 * were; the grid points on it are (dx, dy)/gcd(dx, dy) apart. Where
 * they are too far apart, or off the edges, the nearest grid point.
 */
static void
snap(Pt2 *p, vlong *x, vlong *y)
{
	vlong dx, dy, k, d;
	double t;
	int e, f;

	e = p->on == 1 ? 0 : p->on == 2 ? 1 : p->on == 4 ? 2 : -1;
	if(e >= 0){
		f = (e+1)%3;
		dx = x[f] - x[e];
		dy = y[f] - y[e];
		d = gcd(dx, dy);
		if(d != 0){
			dx /= d;
			dy /= d;
			if((double)dx*dx + (double)dy*dy <= 16.0*Maxsnap*16*Maxsnap){
				t = ((p->x - x[e])*dx + (p->y - y[e])*dy) / ((double)dx*dx + (double)dy*dy);
				k = t < 0 ? -(vlong)(-t+0.5) : (vlong)(t+0.5);
				p->x = x[e] + k*dx;
				p->y = y[e] + k*dy;
				return;
			}
		}
	}
	p->x = grid(p->x);
	p->y = grid(p->y);
}

/* a polygon's part on one side of a line x or y = lim */
static int
cliphalf(Pt2 *in, int n, Pt2 *out, int axis, double lim, int keepless)
{
	Pt2 a, b, p;
	double ac, bc, t;
	int i, k, ain, bin;

	k = 0;
	for(i = 0; i < n; i++){
		a = in[i];
		b = in[(i+1)%n];
		ac = axis ? a.y : a.x;
		bc = axis ? b.y : b.x;
		ain = keepless ? ac <= lim : ac >= lim;
		bin = keepless ? bc <= lim : bc >= lim;
		if(ain)
			out[k++] = a;
		if(ain != bin){
			t = (lim - ac)/(bc - ac);
			if(axis){
				p.y = lim;
				p.x = a.x + (b.x - a.x)*t;
			}else{
				p.x = lim;
				p.y = a.y + (b.y - a.y)*t;
			}
			p.on = a.on & b.on;
			out[k++] = p;
		}
	}
	return k;
}

/*
 * The texels uv[0..3) of t, by src's r.min. The base is wrapped: a
 * float keeps the fractions near it. One point for the whole triangle
 * is read at its texel's centre: on an edge, as a client picks a
 * colour from a palette, the sampler's rounding could take the next.
 * If mixed it only goes off the edge, by what a smooth plane won't show.
 */
static void
texels(Mtex *t, Point *uv, double *u, double *v)
{
	vlong eu, ev;
	int i, bu, bv, one;

	bu = uv[0].x >> 16;
	bv = uv[0].y >> 16;
	eu = bu + t->bx;
	ev = bv + t->by;
	one = (t->nearest || t->mixed) && eqpt(uv[0], uv[1]) && eqpt(uv[0], uv[2]);
	if(t->wrapu)
		eu = (eu % t->tw + t->tw) % t->tw;
	if(t->wrapv)
		ev = (ev % t->th + t->th) % t->th;
	for(i = 0; i < 3; i++){
		u[i] = eu + ((vlong)uv[i].x - ((vlong)bu<<16)) / 65536.0;
		v[i] = ev + ((vlong)uv[i].y - ((vlong)bv<<16)) / 65536.0;
		if(one && t->mixed){
			u[i] += 1/256.0;
			v[i] += 1/256.0;
		}else if(one){
			u[i] = eu + 0.5;
			v[i] = ev + 0.5;
		}
	}
}

/* one triangle into g, uv2 its second u, v if any; returns its vertices, 0, 3, or a fan's */
static int
tri(Map *m, Vertex *v, Point *uv2, ulong mode, float *g)
{
	vlong x[3], y[3], o;
	double c[3][4], q[3], u[2][3], vv[2][3], lam[3], A, lc[4], lq, lu[2], lv[2], lz;
	Point uv[3];
	Pt2 a[Maxclip+2], b[Maxclip+2];
	u32int qmax;
	int i, j, k, n, p, r, front, cull, inside;

	o = ((vlong)v[1].xy.x - v[0].xy.x)*((vlong)v[2].xy.y - v[0].xy.y)
		- ((vlong)v[1].xy.y - v[0].xy.y)*((vlong)v[2].xy.x - v[0].xy.x);
	if(o == 0)
		return 0;
	front = (mode&Gcw) ? o > 0 : o < 0;
	cull = mode&Cullmask;
	if((cull == Noback && !front) || (cull == Nofront && front))
		return 0;

	qmax = v[0].q;
	if(v[1].q > qmax)
		qmax = v[1].q;
	if(v[2].q > qmax)
		qmax = v[2].q;
	memset(u, 0, sizeof u);
	memset(vv, 0, sizeof vv);
	for(i = 0; i < 3; i++)
		uv[i] = v[i].uv;
	if(m->tex > 0)
		texels(&m->t[0], uv, u[0], vv[0]);
	if(m->tex > 1)
		texels(&m->t[1], uv2, u[1], vv[1]);
	inside = 1;
	for(i = 0; i < 3; i++){
		x[i] = v[i].xy.x - 16*(vlong)m->o.x;
		y[i] = v[i].xy.y - 16*(vlong)m->o.y;
		if(x[i] < 16*m->clip.min.x || x[i] > 16*m->clip.max.x
		|| y[i] < 16*m->clip.min.y || y[i] > 16*m->clip.max.y)
			inside = 0;
		for(j = 0; j < 4; j++)
			c[i][j] = v[i].c >> (24-8*j) & 0xFF;
		q[i] = m->tex && qmax != 0 ? (double)v[i].q / qmax : 1;
	}
	if(inside){
		for(i = 0; i < 3; i++){
			for(k = 0; k < 2; k++){
				lu[k] = u[k][i];
				lv[k] = vv[k][i];
			}
			emit(m, g+i*Vfloats, x[i], y[i], v[i].z, c[i], q[i], lu, lv);
		}
		return 3;
	}

	/* clip (§7.3); the vertices the clipping makes to the grid */
	for(i = 0; i < 3; i++){
		a[i].x = x[i];
		a[i].y = y[i];
		a[i].on = 1<<i | 1<<(i+2)%3;
	}
	n = cliphalf(a, 3, b, 0, 16*m->clip.min.x, 0);
	n = cliphalf(b, n, a, 0, 16*m->clip.max.x, 1);
	n = cliphalf(a, n, b, 1, 16*m->clip.min.y, 0);
	n = cliphalf(b, n, a, 1, 16*m->clip.max.y, 1);
	if(n < 3)
		return 0;
	for(j = 0; j < n; j++)
		if(a[j].on != 3 && a[j].on != 6 && a[j].on != 5)	/* not one of v */
			snap(&a[j], x, y);
	A = o;
	for(j = 0; j < n; j++){
		/* the new vertex's attributes from its barycentrics; u·q, v·q, q, z, c linear */
		for(i = 0; i < 3; i++){
			p = (i+1)%3;
			r = (i+2)%3;
			lam[i] = ((double)(x[r] - x[p])*(a[j].y - y[p])
				- (double)(y[r] - y[p])*(a[j].x - x[p])) / A;
		}
		lz = lq = 0;
		lu[0] = lu[1] = lv[0] = lv[1] = 0;
		lc[0] = lc[1] = lc[2] = lc[3] = 0;
		for(i = 0; i < 3; i++){
			lz += lam[i]*v[i].z;
			lq += lam[i]*q[i];
			for(k = 0; k < 2; k++){
				lu[k] += lam[i]*q[i]*u[k][i];
				lv[k] += lam[i]*q[i]*vv[k][i];
			}
			for(k = 0; k < 4; k++)
				lc[k] += lam[i]*c[i][k];
		}
		if(m->flat)
			for(k = 0; k < 4; k++)
				lc[k] = c[0][k];
		for(k = 0; k < 2; k++){
			lu[k] /= lq;
			lv[k] /= lq;
		}
		emit(m, g+(3*n+j)*Vfloats, a[j].x, a[j].y, lz, lc, lq, lu, lv);
	}
	/* a fan; the polygon's vertices are after the 3(n-2) it needs */
	k = 0;
	for(j = 1; j+1 < n; j++){
		memmove(g+(k++)*Vfloats, g+(3*n)*Vfloats, Vsize);
		memmove(g+(k++)*Vfloats, g+(3*n+j)*Vfloats, Vsize);
		memmove(g+(k++)*Vfloats, g+(3*n+j+1)*Vfloats, Vsize);
	}
	return k;
}

/*
 * The texels the call can sample, in the source's coordinates, before
 * wrapping: at the vertices' second u, v or their first.
 */
static Rectangle
reach(Memtriparam *p, int second, Point sp)
{
	vlong u0, u1, v0, v1;
	Point uv;
	int i;

	u0 = v0 = 1LL<<40;
	u1 = v1 = -(1LL<<40);
	for(i = 0; i < p->n; i++){
		uv = second ? p->uv2[i] : p->v[i].uv;
		if(uv.x < u0) u0 = uv.x;
		if(uv.x > u1) u1 = uv.x;
		if(uv.y < v0) v0 = uv.y;
		if(uv.y > v1) v1 = uv.y;
	}
	return Rect(sp.x + (u0>>16) - 2, sp.y + (v0>>16) - 2,
		sp.x + (u1>>16) + 3, sp.y + (v1>>16) + 3);
}

/*
 * src, read at sp as how says, as t. The sampler's wrapping or edge
 * is src->r's (§5.3): clipr may cut nothing that is reached.
 */
static int
settex(Mtex *t, Memimage *src, Point sp, int how, Rectangle reach)
{
	Rectangle r;

	r = src->r;
	t->wrapu = (src->flags & Frepl) != 0 && !(how & Gclampu);
	t->wrapv = (src->flags & Frepl) != 0 && !(how & Gclampv);
	if(t->wrapu){
		r.min.x = reach.min.x;
		r.max.x = reach.max.x;
	}
	if(t->wrapv){
		r.min.y = reach.min.y;
		r.max.y = reach.max.y;
	}
	if(!rectinrect(r, src->clipr))
		return 0;
	t->nearest = (how & Gsmooth) == 0;
	t->tw = Dx(src->r);
	t->th = Dy(src->r);
	t->itw = 1.0/t->tw;
	t->ith = 1.0/t->th;
	t->bx = sp.x - src->r.min.x;
	t->by = sp.y - src->r.min.y;
	return 1;
}

/* a sampler format for chan, and where its reply puts R G B A */
static int
texfmt(ulong chan, int *sw)
{
	int i;

	for(i = 0; i < 4; i++)
		sw[i] = i;
	switch(chan){
	case ARGB32:	/* bytes B G R A */
		return B8G8R8A8;
	case XRGB32:
		return B8G8R8X8;
	case ABGR32:	/* bytes R G B A */
		return R8G8B8A8;
	case XBGR32:
		return R8G8B8X8;
	case RGBA32:	/* bytes A B G R, read as R G B A */
		sw[0] = 3;
		sw[1] = 2;
		sw[2] = 1;
		sw[3] = 0;
		return R8G8B8A8;
	case GREY8:
		return L8;
	}
	return -1;
}

typedef struct Call Call;
struct Call
{
	Map	m;
	ulong	rtga, texga, zga;
	int	rtpitch, rtw, rth;
	int	texfmt, texpitch;
	int	sw[4];
	int	gouraud;
	int	op;
	ulong	mode;
	int	how[3];		/* each texture's Gsmooth, Gclampu, Gclampv */
	int	lod[3];		/* and its levels past the first (Gmip) */
	int	zdiscard;	/* the discard rule in the shader, as depth */
	int	opaque;		/* every fragment's alpha 1: SoverD is S */
	Zcopy	*z;
	Gmap	*gm[5];	/* the mappings it uses */
	Rectangle	dr;	/* the drawing rectangle, from the origin */
	int	zonly;	/* depth alone: no colour target (igfxzclear) */
	int	disjoint;	/* no two fragments on one pixel: every thread (igfxcopy) */
	int	yuv;	/* a 'V': the texture is y, and s are u, v and the table */
	int	prog;	/* a program's: the texture is its first source, s the others */
	int	ns;
	struct {
		ulong	ga;
		int	fmt, w, h, pitch;
	} s[3];
	int	sw2[4];		/* sw of Pmul's second source */
	double	mat[3][4];	/* what each channel takes of y, u, v and 1, for 0..1 */
	double	su, sv;		/* Pyuv: u, v of the planes u and v by those of y */
};

/*
 * sample (message type 0, bits 15:12) with sampler i (11:8) from
 * binding table entry i+1 (7:0), SIMD16 (17:16 2), no header, mlen 4,
 * rlen 8: u and v in m2-m5, R G B A into g(d)-g(d+7).
 */
static u32int*
sample(u32int *k, int i, int d)
{
	return send(k, Sfsampler, d, Fgrf, 2, 4<<25 | 8<<20 | 2<<16 | 0<<12 | i<<8 | i+1);
}

/*
 * The colour of a program ('G', draw3d §10.4) into g52-g59, R G B A.
 * The u, v's setup is from g(s) on, the second's in the register after.
 *
 * Pmul: the product of g20-g27 and g28-g35, a sample of each source.
 * Pyuv: the planes' samples are R of g20, g28 and g36, 0..1; each of
 * red, green and blue takes of them what c->mat says.
 */
static u32int*
progkernel(u32int *k, Call *c, int s)
{
	int i, ch;
	Op d;

	if(c->prog == Pmul){
		for(i = 0; i < 2; i++){
			k = pln(k, mrf(2), s+i, 0, 2);
			k = pln(k, mrf(4), s+i, 16, 2);
			k = sample(k, i, 20+8*i);
		}
		for(ch = 0; ch < 4; ch++)
			k = inst(k, Ofmul, 4, 0, grf(52+2*ch, 0, 0),
				grf(20+2*c->sw[ch], 0, Rvec8), grf(28+2*c->sw2[ch], 0, Rvec8));
		return k;
	}
	k = pln(k, grf(60, 0, 0), s, 0, 2);
	k = pln(k, grf(62, 0, 0), s, 16, 2);
	for(i = 0; i < 3; i++){
		k = inst(k, Ofmul, 4, 0, mrf(2), grf(60, 0, Rvec8), imm);
		k[-1] = fu(i == 0 ? 1 : c->su);
		k = inst(k, Ofmul, 4, 0, mrf(4), grf(62, 0, Rvec8), imm);
		k[-1] = fu(i == 0 ? 1 : c->sv);
		k = sample(k, i, 20+8*i);
	}
	for(ch = 0; ch < 3; ch++){
		d = grf(52+2*ch, 0, 0);
		k = inst(k, Ofmul, 4, 0, d, grf(20, 0, Rvec8), imm);
		k[-1] = fu(c->mat[ch][0]);
		for(i = 1; i < 3; i++){
			k = inst(k, Ofmul, 4, 0, grf(62, 0, 0), grf(20+8*i, 0, Rvec8), imm);
			k[-1] = fu(c->mat[ch][i]);
			k = inst(k, Ofadd, 4, 0, d, grf(52+2*ch, 0, Rvec8), grf(62, 0, Rvec8));
		}
		k = inst(k, Ofadd, 4, 0, d, grf(52+2*ch, 0, Rvec8), imm);
		k[-4] |= Sat;
		k[-1] = fu(c->mat[ch][3]);
	}
	/* alpha 1 */
	k = inst(k, Ofmul, 4, 0, grf(58, 0, 0), grf(20, 0, Rvec8), imm);
	k[-1] = fu(0);
	k = inst(k, Ofadd, 4, 0, grf(58, 0, 0), grf(58, 0, Rvec8), imm);
	k[-1] = fu(1);
	return k;
}

/*
 * The kernel for a call: with a texture, its sample, or what a
 * program makes of several, times c; gouraud interpolates c, else c
 * is flat; c->sw[ch] is the sampler's reply channel holding colour
 * channel ch (R, G, B, A), for formats whose bytes the sampler reads
 * in another order.
 */
static void
mkkernel(u32int *k, Call *c)
{
	int s, cb, ch, p, sub, mlen, tex, gouraud, zout;
	Op d, t;

	tex = c->m.tex;
	gouraud = c->gouraud;
	zout = c->zdiscard;
	s = tex && gouraud ? 10 : 6;	/* setup data, or source depth */
	if(zout)
		s += 2;			/* setup data past source depth */
	cb = tex ? 6 : 2;		/* c's barycentrics */
	if(c->prog != 0)
		k = progkernel(k, c, s+2);
	else if(tex){
		k = pln(k, mrf(2), s+2, 0, 2);	/* u: m2 m3 */
		k = pln(k, mrf(4), s+2, 16, 2);	/* v: m4 m5 */
		k = sample(k, 0, 20);
	}
	for(ch = 0; ch < 4; ch++){
		p = s + ch/2;
		sub = (ch%2)*16;
		/* with zout, alpha goes to g40-g41 first, as an operand below */
		t = c->prog != 0 ? grf(52+2*ch, 0, Rvec8) : grf(20+2*c->sw[ch], 0, Rvec8);
		d = zout && ch == 3 ? grf(40, 0, 0) : mrf(2+2*ch);
		if(gouraud){
			if(tex)
				k = pln(k, grf(30+2*ch, 0, 0), p, sub, cb);
			else
				k = pln(k, d, p, sub, cb);
		}
		if(tex && gouraud)
			k = inst(k, Ofmul, 4, 0, d, t, grf(30+2*ch, 0, Rvec8));
		else if(tex)
			k = inst(k, Ofmul, 4, 0, d, t, grf(p, sub+12, Rscalar));
		else if(!gouraud)
			k = inst(k, Ofmov, 4, 0, d, grf(p, sub+12, Rscalar), none);
	}
	mlen = 8;
	if(zout){
		/*
		 * The discard rule: a fragment of alpha 0 (below half of
		 * 1/255) gets depth 1.0, the farthest, which fails Zless
		 * and Zless|Zequal against what is there, so that neither
		 * its colour nor its depth is written; the others keep
		 * their source depth.
		 *	mov(16) m8 g40		alpha, to the message
		 *	mul(16) g42 g40 -1e6
		 *	add.sat(16) g42 g42 1960	1 below 0.00196, 0 above
		 *	sel.ge(16) m10 g(s-2) g42	max: depth m10 m11
		 */
		k = inst(k, Ofmov, 4, 0, mrf(8), grf(40, 0, Rvec8), none);
		k = inst(k, Ofmul, 4, 0, grf(42, 0, 0), grf(40, 0, Rvec8), imm);
		k[-1] = fu(-1e6);
		k = inst(k, Ofadd, 4, 0, grf(42, 0, 0), grf(42, 0, Rvec8), imm);
		k[-4] |= Sat;
		k[-1] = fu(1960);
		k = inst(k, Ofsel, 4, 0, mrf(10), grf(s-2, 0, Rvec8), grf(42, 0, Rvec8));
		k[-4] |= Cge;
		mlen += 2;
	}
	/*
	 * Render target write (message type 12, bits 16:13) to entry 0,
	 * the last (bit 12), SIMD16 single source (10:8 0), mlen 8 (10
	 * with depth), no reply, end of thread. Its dst is the null register's encoding
	 * as tested (ARF 0x20).
	 */
	k = send(k, Sfrender, 0x20, Farf, 2, 1<<31 | mlen<<25 | 0<<20 | 12<<13 | 1<<12);
	for(ch = 0; ch < 8; ch++){	/* the EU prefetches past the end */
		k[0] = Ofnop;
		k[1] = k[2] = k[3] = 0;
		k += 4;
	}
}

/* RENDER_SURFACE_STATE of a linear texture of one level */
static void
texsurf(u32int *s, int fmt, ulong ga, int w, int h, int pitch, int lod)
{
	s[0] = 1<<29 | fmt<<18;		/* SURFTYPE_2D */
	s[1] = ga;
	s[2] = (h-1)<<19 | (w-1)<<6 | lod<<2;	/* the levels lie as mip.c puts them */
	s[3] = (pitch-1)<<3;
}

/* SAMPLER_STATE, lod levels past the first: wrap, or §5.3's 0 outside, or the edge */
static void
sampler(u32int *s, int how, int wrapu, int wrapv, int lod)
{
	int smooth;

	smooth = (how & Gsmooth) != 0;
	s[0] = (lod != 0)<<20		/* mip filter: 1 the nearest level, 0 none */
		| smooth<<17		/* mag filter: 1 linear, 0 nearest */
		| smooth<<14;		/* min filter */
	/* TCX, TCY: 0 wrap, 2 clamp to the edge, 4 to the border */
	s[1] = lod<<18			/* max LOD, U4.6 */
		| (how & Gclampu ? 2 : wrapu ? 0 : 4)<<6
		| (how & Gclampv ? 2 : wrapv ? 0 : 4)<<3;
	s[2] = Sborder;			/* border colour pointer */
	if(smooth)
		s[3] = 0x3F<<13;	/* address rounding, as Mesa for linear */
}

/*
 * TEST ONLY: the code of k, 2K, in the first slot's state from 0x2000
 * on: where it is already, or in the next free place. Its offset from
 * that state.
 */
enum {
	Kernsz	= 2048,
	Nkern	= (0x10000-0x2000)/Kernsz,
};
static int	nkern;
static ulong	curkern;
static ulong	kernfull;

static ulong
keepkern(u32int *k)
{
	int i;
	uchar *a;

	a = (uchar*)gpage(Gbase + 0x10000 + 0x2000);
	for(i = 0; i < nkern; i++)
		if(memcmp(a + i*Kernsz, k, Kernsz) == 0)
			return 0x2000 + i*Kernsz;
	if(nkern == Nkern){
		waitseq(ig.seq);
		nkern = 0;
		kernfull++;
	}
	i = nkern++;
	memmove(a + i*Kernsz, k, Kernsz);
	print("igfxtest: kernel %d, full %lud times\n", i, kernfull);
	return 0x2000 + i*Kernsz;
}

/* the state of a call, and its kernel */
static void
setstate(Call *c)
{
	u32int *s;
	int i, zf;

	memset(gpage(State), 0, Skern);
	s = gpage(State + Ssurf);
	if(c->zonly)
		s[0] = 7<<29 | B8G8R8A8<<18;	/* SURFTYPE_NULL */
	else{
		s[0] = 1<<29 | B8G8R8A8<<18;	/* SURFTYPE_2D */
		s[1] = c->rtga;
		s[2] = (c->rth-1)<<19 | (c->rtw-1)<<6;
		s[3] = (c->rtpitch-1)<<3;	/* linear */
		i = (c->rtpitch + 511) & ~511;
		if((testnow & Privbits) && priv != nil && privga != 0
		&& i*((c->rth + 31) & ~31) <= Privsz){
			s[1] = privga;
			s[3] = (i-1)<<3;
			if(testnow & 0x100000)
				s[3] |= 3;
			else if(testnow & 0x200000)
				s[3] |= 2;
			npriv++;
		}
	}
	s = gpage(State + Sbind);
	s[0] = Ssurf;			/* entry 0: the target */
	s[1] = Stex;			/* entry 1: the texture */
	if(c->m.tex){
		texsurf(gpage(State + Stex), c->texfmt, c->texga, c->m.t[0].tw, c->m.t[0].th, c->texpitch, c->lod[0]);
		sampler(gpage(State + Ssamp), c->how[0], c->m.t[0].wrapu, c->m.t[0].wrapv, c->lod[0]);
	}
	s = gpage(State + Sbind);
	for(i = 0; i < c->ns; i++){
		s[2+i] = Syuv + i*0x20;
		texsurf(gpage(State + Syuv + i*0x20), c->s[i].fmt,
			c->s[i].ga, c->s[i].w, c->s[i].h, c->s[i].pitch, c->lod[i+1]);
	}
	for(i = 1; i < 3; i++)
		sampler(gpage(State + Ssamp + i*0x10), c->how[i], c->m.t[1].wrapu, c->m.t[1].wrapv, c->lod[i]);
	s = gpage(State + Sccvp);
	s[0] = fu(-1e35);		/* min depth */
	s[1] = fu(1e35);		/* max depth */
	s = gpage(State + Sblend);	/* BLEND_STATE, target 0 */
	if(c->op == SoverD && !c->opaque && (testnow & 0x8000) == 0){
		s[0] = 1<<31			/* colour blend enable */
			| 0x01<<20		/* alpha: one */
			| 0x13<<15		/* + (1 - source alpha)·destination */
			| 0x01<<5		/* colour: one, premultiplied */
			| 0x13;			/* + (1 - source alpha)·destination */
		if(testnow & 0x40000)
			s[0] = 1<<31 | 0x01<<20 | 0x11<<15 | 0x01<<5 | 0x11;
		s[1] = 1<<1 | 1<<0;		/* clamp to unorm before and after: saturate */
	}
	if(c->zonly)
		s[1] |= 0xF<<24;		/* write disable: alpha, red, green, blue */
	if(c->z != nil){
		s = gpage(State + Sdepth);	/* DEPTH_STENCIL_STATE */
		/* Zless 1, Zequal 2, Zgreater 4 to the compare functions */
		zf = "\1\2\3\4\5\6\7\0"[c->mode & Zfuncmask];
		s[2] = 1<<31 | zf<<27 | ((c->mode & Zwrite) != 0)<<26;
	}
	if(testnow & 0x1000)
		memset(gpage(State + Skern), 0, Kernsz);
	if(c->yuv)
		mkyuvkernel(gpage(State + Skern), c->mat);
	else
		mkkernel(gpage(State + Skern), c);
	if(testnow & 0x1000)
		curkern = keepkern(gpage(State + Skern));
}

/* each slot's last call and its vertices, for hangdump */
static Call	slotcall[Nslot];
static int	slotn[Nslot];

/* the batch drawing the n vertices at Vbuf; returns its length */
static int
mkbatch(Call *c, int n)
{
	u32int *b;
	int i, attrs;

	slotcall[ig.slot] = *c;
	slotn[ig.slot] = n;
	b = gpage(Batch);
	i = 0;
	/*
	 * Sandy Bridge, 3DSTATE_VS: a pipeline flush, CS stall and a
	 * post-sync operation, before VS Function Enable changes; and
	 * before a render cache flush, a post-sync operation.
	 */
	b[i++] = 0x7a000003;		/* PIPE_CONTROL */
	b[i++] = 1<<20 | 1<<1;		/* CS stall, stall at the pixel scoreboard */
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;
	b[i++] = 3<<14;			/* post-sync: write the timestamp, the batch's start */
	b[i++] = (Hws + Tstamp + 16*ig.slot) | 1<<2;	/* global GTT */
	b[i++] = 0; b[i++] = 0;
	/*
	 * The CPU wrote the images: drop what the GPU holds of them
	 * (its render and depth caches keep lines across batches), and
	 * the windows' GTT entries changed. Dropping the translations
	 * needs a post-sync write, as i915's gen6_emit_flush_rcs has it.
	 */
	b[i++] = 0x7a000003;
	b[i++] = testnow & 0x10000 ? 1<<20 | 1<<14 | 1<<12 | 1<<0 : 1<<20 | 1<<18 | 1<<14 | 1<<12 | 1<<11 | 1<<10 | 1<<4 | 1<<3 | 1<<2 | 1<<0;
	b[i++] = (Hws + Scratch*4) | 1<<2;
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x69040000;		/* PIPELINE_SELECT 3D */
	b[i++] = 0x680b0001;		/* 3DSTATE_VF_STATISTICS */
	b[i++] = 0x790d0001;		/* 3DSTATE_MULTISAMPLE: one sample, centre */
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78180000;		/* 3DSTATE_SAMPLE_MASK */
	b[i++] = 1;
	b[i++] = 0x61010008;		/* STATE_BASE_ADDRESS, all at State */
	b[i++] = State | 1;		/* general */
	b[i++] = State | 1;		/* surface */
	b[i++] = State | 1;		/* dynamic */
	b[i++] = State | 1;		/* indirect */
	b[i++] = (testnow & 0x1000 ? Gbase+0x10000 : State) | 1;		/* instruction */
	b[i++] = 0xfffff001; b[i++] = 0xfffff001; b[i++] = 0xfffff001; b[i++] = 0xfffff001;
	b[i++] = 0x61020000;		/* STATE_SIP */
	b[i++] = 0;
	b[i++] = 0x78050001;		/* 3DSTATE_URB: VS 24 entries of 128 bytes, no GS */
	b[i++] = 0<<16 | 24;
	b[i++] = 0;
	b[i++] = 0x780d1002;		/* 3DSTATE_VIEWPORT_STATE_POINTERS: CC */
	b[i++] = 0; b[i++] = 0;
	b[i++] = Sccvp;
	b[i++] = 0x78150003;		/* 3DSTATE_CONSTANT_VS: none */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78100004;		/* 3DSTATE_VS: off */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78160003;		/* 3DSTATE_CONSTANT_GS */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78110005;		/* 3DSTATE_GS: off */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78120002;		/* 3DSTATE_CLIP */
	b[i++] = 1<<10;			/* statistics */
	b[i++] = 0<<31			/* clipping off, as blorp: tri() clips */
		| 4<<13			/* CLIPMODE_ACCEPT_ALL */
		| 1<<9			/* perspective divide off: w is q */
		| 1<<8;			/* non-perspective barycentrics, for c */
	b[i++] = 0;
	b[i++] = 0x78170003;		/* 3DSTATE_CONSTANT_PS */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	/* a depth stall and flush around a depth buffer change */
	b[i++] = 0x7a000003;
	b[i++] = 1<<13;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;
	b[i++] = 1<<0;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;
	b[i++] = 1<<13;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x79050005;		/* 3DSTATE_DEPTH_BUFFER */
	if(c->z != nil){
		b[i++] = 1<<29			/* SURFTYPE_2D */
			| 1<<27 | 1<<26		/* tiled, Y major: Gen6 draws depth no other way */
			| (c->z->bpp == 2 ? D16 : D24S8)<<18
			| (c->z->pitch-1);
		b[i++] = c->zga;
		b[i++] = (c->rth-1)<<19 | (c->rtw-1)<<6;
		b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}else{
		b[i++] = 7<<29 | 1<<18 | (igfxtest & 0x400 ? 3<<26 : 0);		/* SURFTYPE_NULL */
		b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}
	b[i++] = 0x79100000;		/* 3DSTATE_CLEAR_PARAMS */
	b[i++] = 0;
	b[i++] = 0x79000002;		/* 3DSTATE_DRAWING_RECTANGLE, inclusive */
	b[i++] = c->dr.min.y<<16 | c->dr.min.x;
	b[i++] = (c->dr.max.y-1)<<16 | (c->dr.max.x-1);
	b[i++] = 0;
	b[i++] = 0x780e0002;		/* 3DSTATE_CC_STATE_POINTERS */
	b[i++] = Sblend | 1;
	b[i++] = Sdepth | 1;
	b[i++] = Scc | 1;
	b[i++] = 0x78021002;		/* 3DSTATE_SAMPLER_STATE_POINTERS: PS */
	b[i++] = 0; b[i++] = 0;
	b[i++] = c->m.tex ? Ssamp : 0;
	attrs = c->m.tex ? 2 : 1;
	b[i++] = 0x78130012;		/* 3DSTATE_SF */
	b[i++] = attrs<<22		/* output attributes: c, and u v */
		| 1<<11			/* URB read length 1: two attributes */
		| 1<<4;			/* read offset 1: past the header and position */
	b[i++] = 1<<10;			/* statistics; no viewport transform */
	b[i++] = 1<<29;			/* cull none: culled before (Noback, Nofront) */
	b[i++] = 1<<12;			/* 4 subpixel bits; provoking vertex 0 */
	b[i++] = 0; b[i++] = 0; b[i++] = 0;	/* depth offset */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;	/* attribute swizzles */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0;			/* point sprite */
	b[i++] = c->gouraud ? 0 : 1;	/* constant interpolation of c when flat */
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78140007;		/* 3DSTATE_WM */
	b[i++] = testnow & 0x1000 ? curkern : Skern;
	b[i++] = (c->m.tex ? 1<<27 : 0)	/* samplers 1-4 */
		| (2 + c->ns)<<18;	/* binding table entries */
	b[i++] = 0;			/* no scratch */
	b[i++] = 1<<31			/* statistics */
		| ((c->m.tex && c->gouraud ? 10 : 6)
		  + 2*c->zdiscard)<<16;	/* setup data from, past source depth */
	/*
	 * Threads: from about 24, overlapping triangles a few apart in
	 * a batch lose colour writes now and then (a later one's write
	 * lost or landing before an earlier one's) on this linear
	 * target; a Y-tiled target loses none at 40 or 80. Frames are
	 * as fast at 8. A call none of whose fragments share a pixel
	 * (igfxcopy's) has nothing to order and takes every thread.
	 */
	b[i++] = ((c->disjoint && (igfxtest & 0x10) == 0 ? (igfxtest & 0x2000 ? 40 : ig.maxthreads) : 8)-1)<<25	/* threads */
		| c->zdiscard<<21	/* the shader computes depth */
		| c->zdiscard<<20	/* from the source depth */
		| !c->zonly<<19		/* dispatch enable; depth alone needs no shader, as Mesa */
		| 1<<1;			/* SIMD16 */
	b[i++] = attrs<<20		/* SF output attributes */
		| (c->m.tex || !c->gouraud ? 1<<10 : 0)	/* perspective pixel barycentrics */
		| (c->gouraud ? 1<<13 : 0);		/* non-perspective, for c */
	b[i++] = 0;
	b[i++] = 0;
	b[i++] = 0x78090007;		/* 3DSTATE_VERTEX_ELEMENTS: 4 */
	b[i++] = 1<<25 | 0x000<<16 | 0;	/* VUE header: zeros */
	b[i++] = 2<<28 | 2<<24 | 2<<20 | 2<<16;
	b[i++] = 1<<25 | 0x000<<16 | 0;	/* x y z w: R32G32B32A32_FLOAT, from the buffer */
	b[i++] = 1<<28 | 1<<24 | 1<<20 | 1<<16;
	b[i++] = 1<<25 | 0x000<<16 | 16;	/* attribute 0: c */
	b[i++] = 1<<28 | 1<<24 | 1<<20 | 1<<16;
	b[i++] = 1<<25 | 0x000<<16 | 32;	/* attribute 1: u v u2 v2 */
	b[i++] = 1<<28 | 1<<24 | 1<<20 | 1<<16;
	b[i++] = 0x78011002;		/* 3DSTATE_BINDING_TABLE_POINTERS: PS */
	b[i++] = 0; b[i++] = 0;
	b[i++] = Sbind;
	b[i++] = 0x78080003;		/* 3DSTATE_VERTEX_BUFFERS */
	b[i++] = 0<<26 | Vsize;
	b[i++] = Vbuf;
	b[i++] = Vbuf + n*Vsize - 1;
	b[i++] = 0;
	b[i++] = 0x7b000000 | 4<<10 | 4;	/* 3DPRIMITIVE: TRILIST, sequential */
	b[i++] = n;
	b[i++] = 0;
	b[i++] = 1;
	b[i++] = 0;
	b[i++] = 0;
	b[i++] = 0x7a000003;		/* PIPE_CONTROL: stall */
	b[i++] = 1<<20 | 1<<1;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	if(testnow & 0x20000){
		b[i++] = 0x7a000003;
		b[i++] = 3<<14;
		b[i++] = (Hws + Scratch*4) | 1<<2;
		b[i++] = 0; b[i++] = 0;
		b[i++] = 0x7a000003;
		b[i++] = 1<<13;
		b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}
	b[i++] = 0x7a000003;		/* post-sync, before the flush: the end */
	b[i++] = 3<<14;
	b[i++] = (Hws + Tstamp + 16*ig.slot + 8) | 1<<2;
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x05000000;		/* MI_BATCH_BUFFER_END; run's flush follows */
	b[i++] = 0;
	return i;
}

/*
 * What the batch the engine stopped in (a, its acthd) draws, to tell
 * which draw did not finish: the call, the units still busy, and the
 * vertices' extent, x y in pixels, z q in millionths.
 */
static void
hangdump(u32int a)
{
	Call *c;
	float *v;
	u32int u, *b;
	int s, i, j, n, bad, lo[4], hi[4], x;

	print("igfx: instdone %#ux instdone1 %#ux instps %#ux, clock asked %ud MHz, at %ud\n",
		ig.mmio[Instdone], ig.mmio[Instdone1], ig.mmio[Instps],
		(ig.mmio[Rpnswreq]>>25)*50, (ig.mmio[Rpstat1]>>8 & 0x7F)*50);
	if(a < Gbase || a >= Fixedend || (a - Gbase)%Slotsz < 0x2000)
		return;
	s = (a - Gbase)/Slotsz;
	/* the batch as sent: where the engine stood, its depth buffer and vertex buffer */
	b = gpage(Gbase + s*Slotsz + 0x2000);
	print("igfx: at batch dword %d:", (a - (Gbase + s*Slotsz + 0x2000))/4);
	for(i = 0; i < (0x10000-0x2000)/4 - 4; i++){
		if(b[i] == 0x79050005)
			print(" depth %#ux %#ux %#ux", b[i+1], b[i+2], b[i+3]);
		else if(b[i] == 0x78080003)
			print(" vb %#ux..%#ux", b[i+2], b[i+3]);
		else if(b[i] == (0x7b000000 | 4<<10 | 4)){
			print(" prim %ud", b[i+1]);
			break;
		}
	}
	print("\n");
	c = &slotcall[s];
	n = slotn[s];
	print("igfx: slot %d, batch %ud, %d vertices: op %d mode %#lux target %dx%d pitch %d dr %d %d %d %d"
		" tex %d fmt %#x %dx%d repl %d how %#x prog %d depth %d"
		" gouraud %d zdiscard %d opaque %d zonly %d\n",
		s, ig.slotseq[s], n, c->op, c->mode, c->rtw, c->rth, c->rtpitch,
		c->dr.min.x, c->dr.min.y, c->dr.max.x, c->dr.max.y,
		c->m.tex, c->texfmt, c->m.t[0].tw, c->m.t[0].th, c->m.t[0].wrapu, c->how[0], c->prog,
		c->m.zbits,
		c->gouraud, c->zdiscard, c->opaque, c->zonly);
	v = gpage(Gbase + s*Slotsz + 0x20000);
	bad = 0;
	for(j = 0; j < 4; j++){
		lo[j] = 0x7FFFFFFF;
		hi[j] = -0x7FFFFFFF;
	}
	for(i = 0; i < n && i < Maxv; i++)
		for(j = 0; j < Vfloats; j++){
			u = fu(v[i*Vfloats+j]);
			if((u>>23 & 0xFF) == 0xFF){
				bad++;
				continue;
			}
			if(j >= 4)
				continue;
			x = j < 2 ? v[i*Vfloats+j] : v[i*Vfloats+j]*1e6;
			if(x < lo[j])
				lo[j] = x;
			if(x > hi[j])
				hi[j] = x;
		}
	print("igfx: x %d..%d y %d..%d z %d..%d q %d..%d, %d not finite\n",
		lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3], bad);
}

/* the queued draws by memdraw, when the GPU cannot */
static void
dqmemdraw(int n)
{
	int i;

	dq.replay = 1;
	for(i = 0; i < n; i++)
		memimagedraw(&dq.dst, dq.e[i].r, &dq.src, dq.src.r.min,
			&dq.mask, dq.e[i].mp, SoverD);
	dq.replay = 0;
}

/*
 * The queued draws, as one batch: two triangles each, textured with
 * the mask, whose value the shader multiplies the colour by (sw takes
 * all four channels from the mask's). The colour is opaque, so the
 * alpha is the mask's value, and the blender's one rounding of
 * colour·mask + dst·(1 - mask) is memdraw's CALC12.
 */
static void
dqflush(void)
{
	static Call c;
	Memimage *dst, *mask;
	Dqent *e;
	Hw *hd, *hm;
	float *g, col[4], x, y, u, v;
	int i, j, k, n, w, h;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	n = dq.n;
	if(n == 0)
		return;
	dq.n = 0;	/* a memsync from here on does not come back */
	dst = &dq.dst;
	mask = &dq.mask;
	memset(&c, 0, sizeof c);
	c.op = SoverD;
	c.m.tex = 1;
	c.m.o = dst->r.min;
	c.m.t[0].tw = Dx(mask->r);
	c.m.t[0].th = Dy(mask->r);
	c.texfmt = L8;		/* sw is 0: the value, for all four */
	c.texpitch = mask->width*sizeof(ulong);
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	c.rtpitch = dst->width*sizeof(ulong);
	c.dr = rectsubpt(dq.bbox, c.m.o);
	if(!rectclip(&c.dr, Rect(0, 0, c.rtw, c.rth)))
		return;
	c.disjoint = n == 1;
	if(ig.init <= 0 || (hd = gethw(dst->data)) == nil || (hm = gethw(mask->data)) == nil
	|| (c.rtga = gaddr(&hd->rt, byteaddr(dst, dst->r.min),
		(ulong)(c.rth-1)*c.rtpitch + c.rtw*4)) == ~0
	|| (c.texga = gaddr(&hm->tex, byteaddr(mask, mask->r.min),
		(ulong)(c.m.t[0].th-1)*c.texpitch + c.m.t[0].tw)) == ~0
	|| (c.texga & 3) != 0
	|| slotfree() < 0 || ig.init <= 0){
		dqmemdraw(n);
		return;
	}
	c.gm[0] = hd->rt;
	c.gm[1] = hm->tex;
	setstate(&c);
	for(i = 0; i < 4; i++)
		col[i] = (dq.srgba >> (24-8*i) & 0xFF)*(1.0/255);
	g = gpage(Vbuf);
	for(e = dq.e; e < dq.e + n; e++){
		w = Dx(e->r);
		h = Dy(e->r);
		x = e->r.min.x - c.m.o.x;
		y = e->r.min.y - c.m.o.y;
		u = e->mp.x - mask->r.min.x;
		v = e->mp.y - mask->r.min.y;
		for(j = 0; j < 6; j++){
			k = corner[j];
			g[0] = x + (k & 1)*w;
			g[1] = y + (k>>1)*h;
			g[2] = 0;
			g[3] = 1;
			g[4] = col[0];
			g[5] = col[1];
			g[6] = col[2];
			g[7] = col[3];
			g[8] = (u + (k & 1)*w)/c.m.t[0].tw;
			g[9] = (v + (k>>1)*h)/c.m.t[0].th;
			g[10] = 0;
			g[11] = 1;
			g += Vfloats;
		}
	}
	run(mkbatch(&c, 6*n));
	gstamp(c.gm[0]);
	gstamp(c.gm[1]);
	hd->seq = ig.seq;
	hd->disc = 0;
	hm->seq = ig.seq;
	gpu2dcalls++;
}

/*
 * The image of md (any, if nil) is about to be touched: the queue goes
 * out if it draws on it, or if it reads what is to be written. Reads
 * of the colour and the mask can go first: memimagedraw reads the
 * colour before every glyph.
 */
static void
dqtouch(Memdata *md, int mode)
{
	if(md == nil || md == dq.dst.data
	|| mode != Mread && (md == dq.mask.data || md == dq.src.data))
		dqflush();
}

/* gpuflush: the screen is about to be shown, with softscreen or without */
static void
dqscreen(void)
{
	if(dq.n != 0 && dq.dst.data == ig.scr->gscreendata)
		dqflush();
}

/*
 * p's triangles into p->dst, clipped to r; the depth of dst pixel q
 * is at q+zoff in p->zbuf. 0 leaves the call to memdraw.
 */
static int
igfxtri(Memtriparam *p, Rectangle r, Point zoff)
{
	Memimage *dst, *zb, *src, *im[3], *tex[3];	/* tex: im, or all its levels */
	Call c;
	Zcopy *z;
	Hw *hd, *hs[3];
	float *g;
	ulong ga;
	int i, n, k, plain, nim;

	dst = p->dst;
	zb = p->zbuf;
	src = p->src;
	if(dq.n != 0)
		dqflush();
	if(p->op != S && p->op != SoverD)
		return gpuleft("drawop");
	if((src->flags|dst->flags)&Fbuf || zb != nil && !(zb->flags&Fbuf))
		return gpuleft("dst");
	if(dst->chan != XRGB32 && dst->chan != ARGB32 || !memapart(dst->data))
		return gpuleft("dst");
	im[0] = src;
	im[1] = p->more[0].i;
	im[2] = p->more[1].i;
	nim = p->prog == Pyuv ? 3 : p->prog == Pmul ? 2 : 1;
	for(i = 0; i < nim; i++)
		if(im[i]->data == dst->data)
			return gpuleft("dst");
	if(!rectclip(&r, p->r))
		return 1;
	memset(&c, 0, sizeof c);
	c.disjoint = ig.disjoint;
	c.op = p->op;
	c.mode = p->mode;
	c.prog = p->prog;
	for(i = 0; i < nim; i++){
		tex[i] = im[i];
		if(i < nelem(p->mip) && p->mip[i] != nil){
			tex[i] = p->mip[i]->i;
			c.lod[i] = p->mip[i]->n;
		}
	}

	/* the source: a plain colour, or a texture the sampler can read (§5.3) */
	plain = p->prog == 0 && (src->flags & (Frepl|Fsimple)) == (Frepl|Fsimple);
	c.how[0] = p->mode & (Gsmooth|Gclampu|Gclampv);
	if(!settex(&c.m.t[0], src, p->sp, c.how[0], reach(p, 0, p->sp)))
		return gpuleft("src");
	if(plain){
		/* a 1×1 colour the GPU does not draw on: no need to wait (memsync) */
		if(zof(src->data) != nil)
			memsync(src, src->r, Mread);
		c.m.srgba = _imgtorgba(src, _pixelbits(src, src->r.min));
		if(c.m.srgba == 0 && p->op == SoverD)
			return 1;	/* every fragment 0, discarded */
	}else{
		if((c.texfmt = texfmt(tex[0]->chan, c.sw)) < 0)
			return gpuleft("src");
		if(Dx(src->r) > Maxside || Dy(src->r) > Maxside)
			return gpuleft("size");
		c.m.tex = 1;
		c.texpitch = tex[0]->width*sizeof(ulong);
	}
	switch(p->prog){
	case Pmul:
		c.m.tex = 2;
		if(!settex(&c.m.t[1], im[1], p->more[0].sp, p->more[0].how, reach(p, 1, p->more[0].sp)))
			return gpuleft("src");
		break;
	case Pyuv:
		/* one u, v for all three, 0 to 1 over the luma plane */
		n = ((p->mode&Gsmooth) != 0) + ((p->more[0].how&Gsmooth) != 0)
			+ ((p->more[1].how&Gsmooth) != 0);
		c.m.t[0].mixed = n == 1 || n == 2;
		if(c.m.t[0].wrapu || c.m.t[0].wrapv)
			return gpuleft("src");
		c.su = c.sv = 1;
		if(Dx(im[1]->r) != Dx(src->r))
			c.su = Dx(src->r)*0.5/Dx(im[1]->r);
		if(Dy(im[1]->r) != Dy(src->r))
			c.sv = Dy(src->r)*0.5/Dy(im[1]->r);
		for(i = 0; i < 12; i++){
			if((p->arg[i]>>23 & 0xFF) > 127+20)
				return gpuleft("program");	/* floats would not do */
			c.mat[i/4][i%4] = uf(p->arg[i]);
		}
		for(i = 0; i < 3; i++)
			c.mat[i][3] *= 1.0/255;
		break;
	}
	/* past an edge, a surface without alpha answers alpha 1, not 0 */
	if(!plain && p->prog != Pyuv && (p->op != S || dst->chan != XRGB32))
		for(i = 0; i < nim; i++)
			if(!(im[i]->flags&Falpha) && _memtripast(p, i))
				return gpuleft("src");
	c.ns = nim-1;
	for(i = 1; i < nim; i++){
		c.how[i] = p->more[i-1].how;
		if((im[i]->flags & Frepl) != 0 && p->prog == Pyuv
		|| !rectinrect(im[i]->r, im[i]->clipr) && p->prog == Pyuv
		|| (c.s[i-1].fmt = texfmt(tex[i]->chan, c.sw2)) < 0)
			return gpuleft("src");
		if(Dx(im[i]->r) > Maxside || Dy(im[i]->r) > Maxside)
			return gpuleft("size");
		c.s[i-1].w = Dx(im[i]->r);
		c.s[i-1].h = Dy(im[i]->r);
		c.s[i-1].pitch = tex[i]->width*sizeof(ulong);
	}

	/* the target's origin: where the depth buffer lines up with dst */
	z = nil;
	c.m.o = dst->r.min;
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	if(zb != nil){
		if((z = getz(zb)) == nil)
			return gpuleft("depth");
		c.m.o = subpt(zb->r.min, zoff);
		if(c.m.o.x < dst->r.min.x || c.m.o.y < dst->r.min.y)
			return gpuleft("depth");
		c.rtw = Dx(zb->r);
		c.rth = Dy(zb->r);
		if(c.rtw > dst->r.max.x - c.m.o.x)
			c.rtw = dst->r.max.x - c.m.o.x;
		if(c.rth > dst->r.max.y - c.m.o.y)
			c.rth = dst->r.max.y - c.m.o.y;
		c.m.zbits = z->bpp == 2 ? 16 : 24;
	}
	if(c.rtw > Maxrt || c.rth > Maxrt || c.rtw <= 0 || c.rth <= 0)
		return gpuleft("size");
	c.dr = rectsubpt(r, c.m.o);
	if(!rectclip(&c.dr, Rect(0, 0, c.rtw, c.rth)))
		return 1;
	c.m.clip = insetrect(c.dr, -Margin);
	c.z = z;

	/*
	 * The discard rule (§4) under SoverD: the shader sends a far
	 * depth for what it drops (mkkernel), which only Zless and
	 * Zless|Zequal reject, and which costs about four times the fill
	 * rate, so only where something is discarded.
	 */
	if(p->op == SoverD && z != nil && (p->mode & Zwrite)){
		if(p->prog == Pyuv)
			n = discards(src, p->v, p->n, 1, 0xFF);	/* opaque but for c */
		else
			n = discards(tex[0], p->v, p->n, plain, c.m.srgba);
		if(p->prog == Pmul && (k = discards(tex[1], p->v, 0, 0, 0)) > n)
			n = k;
		if(n == Kclear && !plain && p->prog != Pyuv
		&& (_memtripast(p, 0) || p->prog == Pmul && _memtripast(p, 1)))
			n = Kkill;
		switch(n){
		case Kadd:
			return gpuleft("depth");	/* for now */
		case Kkill:
			if((p->mode & Zalways) != Zless && (p->mode & Zalways) != (Zless|Zequal))
				return gpuleft("depth");
			c.zdiscard = 1;
			break;
		}
	}

	/* the pages: the target's rows, the texture's, the depth copy */
	if((hd = gethw(dst->data)) == nil)
		return 0;
	ga = gaddr(&hd->rt, byteaddr(dst, c.m.o), (ulong)(c.rth-1)*dst->width*sizeof(ulong) + c.rtw*4);
	if(ga == ~0)
		return 0;
	c.gm[0] = hd->rt;
	c.rtga = ga;
	c.rtpitch = dst->width*sizeof(ulong);
	for(i = 0; i < nim && c.m.tex; i++){
		if((hs[i] = gethw(tex[i]->data)) == nil)
			return 0;
		ga = gaddr(&hs[i]->tex, byteaddr(tex[i], tex[i]->r.min),
			(ulong)(Dy(tex[i]->r)-1)*tex[i]->width*sizeof(ulong) + (Dx(tex[i]->r)*tex[i]->depth+7)/8);
		if(ga == ~0)
			return 0;
		c.gm[2+i] = hs[i]->tex;
		if(ga & 3)
			return 0;	/* a surface starts on 4 bytes */
		if(i == 0)
			c.texga = ga;
		else
			c.s[i-1].ga = ga;
	}
	if(z != nil){
		c.zga = gaddr(&z->m, z->t, z->size);
		if(c.zga == ~0)
			return 0;
		c.gm[1] = z->m;
		if(z->state == Zcpu){
			if(hwwait(zb->data->hw) < 0)
				return 0;
			zupload(zb, z);
			z->state = Zsame;
		}
	}

	/* the vertices, clipped where they leave the guard band */
	if(ig.ngv < (p->n/3)*3*(Maxclip-2)){
		g = malloc((p->n/3)*3*(Maxclip-2)*Vsize + 3*Maxclip*Vsize);
		if(g == nil)
			return 0;
		free(ig.gv);
		ig.gv = g;
		ig.ngv = (p->n/3)*3*(Maxclip-2);
	}
	c.gouraud = 0;
	for(i = 0; i+3 <= p->n; i += 3)
		if(p->v[i].c != p->v[i+1].c || p->v[i].c != p->v[i+2].c){
			c.gouraud = 1;
			break;
		}
	c.m.flat = !c.gouraud;
	/* an opaque source and opaque c: no blending, no read of dst */
	c.opaque = plain && (c.m.srgba & 0xFF) == 0xFF || p->prog == Pyuv;
	for(i = 0; c.opaque && i < p->n; i++)
		if((p->v[i].c & 0xFF) != 0xFF)
			c.opaque = 0;
	/*
	 * Depth with the biased mapping (arith/t420 §3.2): for D16,
	 * (z·2⁻¹⁶ − ½)/(2¹⁶ − 1), so that the hardware's rounding of
	 * f·(2¹⁶ − 1) is z>>16, memdraw's truncation; D24 alike.
	 */
	c.m.zs = c.m.zb = 0;
	if(c.m.zbits == 16){
		c.m.zs = 1.0/65536/65535;
		c.m.zb = -0.5/65535;
	}else if(c.m.zbits == 24){
		c.m.zs = 1.0/256/16777215;
		c.m.zb = -0.5/16777215;
	}
	n = 0;
	for(i = 0; i+3 <= p->n; i += 3)
		n += tri(&c.m, &p->v[i], p->uv2 != nil ? &p->uv2[i] : nil, p->mode, ig.gv + n*Vfloats);

	for(i = 0; i < n; i += k){
		k = n - i;
		if(k > Maxv)
			k = Maxv;
		if(slotfree() < 0 || ig.init <= 0)	/* off, or reset by a wait above */
			break;
		setstate(&c);
		memmove(gpage(Vbuf), ig.gv + i*Vfloats, k*Vsize);
		run(mkbatch(&c, k));
	}
	for(k = 0; k < nelem(c.gm); k++)
		gstamp(c.gm[k]);
	if(i > 0){
		hd->seq = ig.seq;
		hd->disc = 0;
		for(k = 0; k < nim && c.m.tex; k++)
			hs[k]->seq = ig.seq;
		if(z != nil)
			((Hw*)zb->data->hw)->seq = ig.seq;
	}
	if(i < n)
		return i == 0 ? 0 : 1;
	if(z != nil && (p->mode & Zwrite) && n > 0)
		z->state = Zgpu;
	return 1;
}

/* a table row's n texels: where between texels 0 and 1 of the planes */
static void
yuvtable(float *f, Memyuvtap *luma, Memyuvtap *chroma, int n, int ln, int cn)
{
	Memyuvtap *t;

	for(; n > 0; n--){
		t = luma++;
		*f++ = (t->i + 0.5 + (t->j != t->i ? t->f*(1.0/(1<<Yuvwbits)) : 0))/ln;
		t = chroma++;
		*f++ = (t->i + 0.5 + (t->j != t->i ? t->f*(1.0/(1<<Yuvwbits)) : 0))/cn;
	}
}

/*
 * The part r of a video picture, as two triangles shaded by
 * mkyuvkernel. The table it reads follows the vertices.
 */
static int
igfxyuv(Memyuvparam *par, Rectangle r)
{
	static Call c;
	Memimage *dst, *im[3];
	Memyuvmatrix *m;
	Memyuvtap *t;
	Hw *hd, *h[3];
	float *g, *tab;
	ulong ga;
	int i, k, nx, ny, w;
	enum { Tab = 0x1000 };	/* from Vbuf */

	if(dq.n != 0)
		dqflush();
	dst = par->dst;
	nx = Dx(r);
	ny = Dy(r);
	if(dst->chan != XRGB32 && dst->chan != ARGB32 || nx*ny < Mindraw
	|| !memapart(dst->data))
		return gpuleft("dst");
	memset(&c, 0, sizeof c);
	c.yuv = 1;
	c.disjoint = 1;
	c.opaque = 1;
	c.op = S;
	c.how[0] = Gclampu|Gclampv | (par->flags & Ysmooth ? Gsmooth : 0);
	c.how[1] = Gclampu|Gclampv;	/* the table */
	c.m.o = dst->r.min;
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	if(c.rtw > Maxrt || c.rth > Maxrt)
		return gpuleft("size");
	c.dr = rectsubpt(r, c.m.o);
	if((hd = gethw(dst->data)) == nil)
		return 0;
	c.rtpitch = dst->width*sizeof(ulong);
	c.rtga = gaddr(&hd->rt, byteaddr(dst, dst->r.min), (ulong)(c.rth-1)*c.rtpitch + c.rtw*4);
	if(c.rtga == ~0)
		return 0;
	c.gm[0] = hd->rt;

	im[0] = par->y;
	im[1] = par->u;
	im[2] = par->v;
	for(i = 0; i < 3; i++){
		w = Dx(im[i]->r);
		k = Dy(im[i]->r);
		if(w > Maxside || k > Maxside || (h[i] = gethw(im[i]->data)) == nil)
			return 0;
		ga = gaddr(&h[i]->tex, byteaddr(im[i], im[i]->r.min),
			(ulong)(k-1)*im[i]->width*sizeof(ulong) + w);
		if(ga == ~0 || (ga & 3) != 0)
			return 0;
		c.gm[1+i] = h[i]->tex;
		if(i == 0){
			c.m.tex = 1;
			c.m.t[0].tw = w;
			c.m.t[0].th = k;
			c.texfmt = L8;
			c.texga = ga;
			c.texpitch = im[i]->width*sizeof(ulong);
		}else{
			c.s[i-1].ga = ga;
			c.s[i-1].fmt = L8;
			c.s[i-1].w = w;
			c.s[i-1].h = k;
			c.s[i-1].pitch = im[i]->width*sizeof(ulong);
		}
	}

	m = _memyuvmatrix(par->flags);
	for(i = 0; i < 3; i++)
		c.mat[i][0] = m->y*(1.0/(1<<Yuvcbits));
	c.mat[0][2] = m->rv*(1.0/(1<<Yuvcbits));
	c.mat[1][1] = m->gu*(1.0/(1<<Yuvcbits));
	c.mat[1][2] = m->gv*(1.0/(1<<Yuvcbits));
	c.mat[2][1] = m->bu*(1.0/(1<<Yuvcbits));
	for(i = 0; i < 3; i++)
		c.mat[i][3] = -(c.mat[i][0]*m->y0 + (c.mat[i][1] + c.mat[i][2])*128)/255;

	w = nx > ny ? nx : ny;		/* the table's */
	t = malloc(2*w*sizeof *t);
	if(t == nil)
		return 0;
	if(slotfree() < 0 || ig.init <= 0){
		free(t);
		return 0;
	}
	c.ns = 3;
	c.s[2].ga = Vbuf + Tab;
	c.s[2].fmt = R32G32F;
	c.s[2].w = w;
	c.s[2].h = 2;
	c.s[2].pitch = w*2*sizeof(float);
	setstate(&c);
	tab = gpage(Vbuf + Tab);
	_memyuvtaps(par, 0, r.min.x, nx, t, t+nx);
	yuvtable(tab, t, t+nx, nx, c.m.t[0].tw, c.s[0].w);
	_memyuvtaps(par, 1, r.min.y, ny, t, t+ny);
	yuvtable(tab + 2*w, t, t+ny, ny, c.m.t[0].th, c.s[0].h);
	free(t);

	g = gpage(Vbuf);
	for(i = 0; i < 6; i++){
		k = "\0\1\2\2\1\3"[i];
		*g++ = c.dr.min.x + (k & 1)*nx;
		*g++ = c.dr.min.y + (k>>1)*ny;
		*g++ = 0;
		*g++ = 1;
		*g++ = 1;		/* c: white, for its alpha */
		*g++ = 1;
		*g++ = 1;
		*g++ = 1;
		*g++ = (double)((k & 1)*nx)/w;
		*g++ = (double)((k>>1)*ny)/w;
		*g++ = 0.25;
		*g++ = 0.75;
	}
	run(mkbatch(&c, 6));
	for(i = 0; i < nelem(c.gm); i++)
		gstamp(c.gm[i]);
	hd->seq = ig.seq;
	hd->disc = 0;
	for(i = 0; i < 3; i++)
		h[i]->seq = ig.seq;
	return 1;
}

/*
 * igfxdraw: depth copy z filled with v, a Z16 or Z24 value, by a
 * rectangle that passes the depth test always and writes depth alone.
 * Its depth is exact: constant over the rectangle, at the middle of
 * v's unit of the biased mapping. For Z24 only 0 and 2²⁴ − 1, as a
 * float carries no more exactly. 0 leaves it to the CPU.
 */
static int
igfxzclear(Zcopy *z, u32int v)
{
	Call c;
	float *g;
	double col[4], x, y, zz, zero[2];
	int i, k;

	if(z->bpp == 4 && v != 0 && v != 0xFFFFFF)
		return 0;
	memset(&c, 0, sizeof c);
	c.zonly = 1;
	c.op = S;
	c.mode = Zalways|Zwrite;
	c.m.flat = 1;
	c.m.srgba = ~0;
	c.opaque = 1;
	c.z = z;
	c.rtw = Dx(z->r);
	c.rth = Dy(z->r);
	if(c.rtw > Maxrt || c.rth > Maxrt || c.rtw <= 0 || c.rth <= 0)
		return 0;
	c.dr = Rect(0, 0, c.rtw, c.rth);
	c.zga = gaddr(&z->m, z->t, z->size);
	if(c.zga == ~0)
		return 0;
	if(z->bpp == 2){
		c.m.zbits = 16;
		c.m.zs = 1.0/65536/65535;
		c.m.zb = -0.5/65535;
		zz = (double)v*65536 + 32768;
	}else{
		c.m.zbits = 24;
		c.m.zs = 1.0/256/16777215;
		c.m.zb = -0.5/16777215;
		zz = (double)v*256 + 128;
	}
	for(i = 0; i < 4; i++)
		col[i] = 255;
	zero[0] = zero[1] = 0;
	if(ig.ngv < 6){
		g = malloc(6*Vsize);
		if(g == nil)
			return 0;
		free(ig.gv);
		ig.gv = g;
		ig.ngv = 6;
	}
	for(i = 0; i < 6; i++){
		/* the corners 0 1 2, 2 1 3 */
		k = "\0\1\2\2\1\3"[i];
		x = (k & 1 ? c.rtw : 0) << 4;
		y = (k & 2 ? c.rth : 0) << 4;
		emit(&c.m, ig.gv + i*Vfloats, x, y, zz, col, 1, zero, zero);
	}
	if(slotfree() < 0 || ig.init <= 0)
		return 0;
	setstate(&c);
	memmove(gpage(Vbuf), ig.gv, 6*Vsize);
	run(mkbatch(&c, 6));
	gstamp(z->m);
	z->state = Zgpu;
	return 1;
}

static int (*othertri)(Memtriparam*, Rectangle, Point);
static int (*otheryuv)(Memyuvparam*, Rectangle);
static int	igfxfirst(Memdrawparam*);

/* the engine started, if it was not */
static int
igfxon(void)
{
	if(ig.init == 0){
		ig.init = -1;	/* its prints may draw */
		ig.init = igfxinit();
		if(ig.init > 0){
			memsynchook = igfxsync;
			memfreehook = igfxfreed;
			gpudraw = igfxdraw;
			gpubusy = igfxbusy;
			gpuflush = dqscreen;
		}else{			/* not this GPU */
			if(gpudraw == igfxfirst)
				gpudraw = nil;
		}
	}
	return ig.init > 0;
}

/*
 * For the video engine, a ring of its own on the same chip: the
 * registers, awake, and Vidsz bytes of graphics addresses. 0 if they
 * can't be had. drawlock is held, here and in igfxmap.
 */
ulong
igfxvideo(u32int **mmio, int *swizzle)
{
	if(!hwaccel || !igfxon())
		return 0;
	*mmio = ig.mmio;
	*swizzle = ig.swizzle;
	return ig.vid;
}

/* map kernel memory at ga, which no batch in flight uses */
void
igfxmap(ulong ga, void *p, ulong n)
{
	gttwrite(ga, (uintptr)p, (uintptr)p + n);
}

/* gpudraw until the first 'd' worth starting the engine for */
static int
igfxfirst(Memdrawparam *par)
{
	if(!may2d())
		return 0;
	if(par->op != SoverD || par->dst->depth != 32
	|| (par->state & Fullmask) == Fullmask
		&& ((par->state & Simplesrc) != 0 || (par->src->flags & Falpha) == 0)
	|| (par->state & Fullmask) != Fullmask
		&& (par->mask == nil || par->mask->chan != GREY8))
		return 0;
	return igfxon() && igfxdraw(par);
}

static int
igfxgo(Memtriparam *p, Rectangle r, Point zoff)
{
	if(!hwaccel)	/* echo hwaccel off >/dev/vgactl */
		return 0;
	igfxon();
	if(ig.init < 0)
		return othertri != nil ? othertri(p, r, zoff) : 0;
	gpuleft("memory");	/* unless it says otherwise */
	return igfxtri(p, r, zoff);
}

static int
igfxyuvgo(Memyuvparam *par, Rectangle r)
{
	if(!may2d())
		return 0;
	if(igfxon()){
		gpuleft("memory");
		return igfxyuv(par, r);
	}
	return otheryuv != nil ? otheryuv(par, r) : 0;
}

/* after virglcheck in the configuration: another GPU's, if not this one */
void
igfxtrilink(void)
{
	othertri = gputri;
	gputri = igfxgo;
	if(gpudraw == nil)
		gpudraw = igfxfirst;
	otheryuv = gpuyuv;
	gpuyuv = igfxyuvgo;
}
