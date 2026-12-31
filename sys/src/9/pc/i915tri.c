/*
 * Triangles ('T'), fills and scrolls on Intel's Gen3 graphics (915G
 * and 945G families: GMA 900 and 950), as draw3d's protocol maps
 * them. Gen3 has no vertex stage: it takes vertices already in window
 * space, the shape 'T' sends, and its pixel shader is a short program
 * of a few three-dword instructions, written here as data.
 *
 * One ring buffer (the render command streamer) runs both the 3D
 * engine and the blitter. The ring and the batches live in stolen
 * memory after the screen (or kernel memory where there is none
 * spare), and the CPU writes them through the aperture, so that they
 * need no cache flush. Images are drawn in place: their pages are
 * mapped in the GTT unsnooped where the CPU has CLFLUSH, the CPU's
 * cache written back or dropped where the CPU and the GPU hand an
 * image over (cflush), as snooped access runs the 3D engine at a
 * third of its speed.
 *
 * There is no public manual for Gen3. The register and state layouts
 * are Mesa's (src/gallium/drivers/i915/i915_reg.h) and the X driver's
 * (xf86-video-intel, sna/gen3_render.c); the ring set-up is Linux's
 * i915 for 915/945.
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
#include "../../libmemdraw/prog.h"

extern int (*gputri)(Memtriparam*, Rectangle, Point);
extern int gpuleft(char*);
extern int (*gpudraw)(Memdrawparam*);
extern int (*gpuyuv)(Memyuvparam*, Rectangle);
extern int hwaccel;
extern void (*gpuflush)(void);
extern int gpu2d;
extern ulong gpu2ddraws, gpu2dcalls;

enum {
	/* registers */
	Pgtblctl	= 0x2020/4,	/* the GTT's physical address, bit 0 on */
	Rtail	= 0x2030/4,	/* the ring: PRB0 */
	Rhead	= 0x2034/4,
	Rstart	= 0x2038/4,
	Rctl	= 0x203c/4,
	Hwspga	= 0x2080/4,	/* the status page's physical address */
	Ipeir	= 0x2088/4,
	Ipehr	= 0x208c/4,
	Eir	= 0x20b0/4,
	Esr	= 0x20b8/4,
	Acthd	= 0x20c8/4,
	Mimode	= 0x209c/4,	/* masked: bits 31:16 enable writes of 15:0 */
	Stopring	= 1<<8,
	Modeidle	= 1<<9,
	Miarb	= 0x20e4/4,	/* MI_ARB_STATE, masked */
	Arbc3lp	= 1<<11,	/* MI_ARB_C3_LP_WRITE_ENABLE */

	/*
	 * Graphics addresses this driver owns. The fixed part is the
	 * ring, then Nslot slots of Slotsz, each a batch with its vertices
	 * inline. It is the stolen memory after the screen, which the
	 * BIOS mapped and every kernel finds the same, or else kernel
	 * memory mapped at Gbase. The kernel maps the aperture's first
	 * 64 MB (vgactl's size), so the CPU writes the fixed part there.
	 * Above it, to the GTT's end, images' pages are mapped for as
	 * long as the images live (Gmap).
	 */
	Gbase	= 48<<20,
	Ringsz	= 4*BY2PG,
	Headmask	= 0x1FFFFC,	/* the head's offset; above it, a count of wraps */
	Nslot	= 16,
	Slotsz	= 128<<10,
	Fixedsz	= Ringsz + Nslot*Slotsz,
	Fixedend	= Gbase + Fixedsz,
	Gmaps	= 64<<20,
	Gmapmin	= 64<<20,	/* the least space for them */

	Seqno	= 0x20,		/* the status page's dword the ring stores to */

	/* the GTT's entries: bit 0 valid, bits 2:1 3 for snooped memory */
	Pvalid	= 1,
	Psnoop	= 3<<1,

	Vfloats	= 12,		/* tri's vertices: x y z w, r g b a, two textures' u v */
	Statesz	= 4096,		/* bytes of a batch before its vertices, at most */
	Maxglyph	= (Slotsz - 1024)/(6*6*4),	/* packq */
	Yuvtab	= Slotsz/2,	/* a 'V''s table, in its slot */
	Maxside	= 2048,		/* a surface's width or height */
	Maxsrc	= 16,		/* textures of a draw: samplers */
	Maxpass	= 8,		/* a program's passed-on values: texture coordinates */
	Far	= 1<<24,	/* where a program's u, v end */
	Maxpitch	= 8192,	/* bytes */
	/*
	 * Triangles reaching more than Margin past the drawing rectangle
	 * are clipped to it (§7.3), so that what is sent stays within
	 * Maxside+Margin+Maxsnap of the origin.
	 */
	Margin	= 512,
	Maxsnap	= 500,
	Maxclip	= 9,
	/*
	 * A target starts on Rtalign bytes, a texture on Texalign: the
	 * target's first pixel is moved along its row by the drawing
	 * rectangle's origin, to the aligned address before it.
	 */
	Rtalign	= 64,
	Texalign	= 4,
	/*
	 * A target's rows must be a multiple of 16 bytes apart: else
	 * the engine gets a scattering of pixels wrong (§7, rows of 4n+2
	 * pixels). Other targets are drawn on a copy (stagemap).
	 */
	Rtpitch	= 16,

	Hangms	= 4000,	/* the engine not moving on for this long has hung */
};

/* instructions */
enum {
	MIflush	= 0x04<<23,	/* MI_FLUSH: render cache written, the rest invalidated */
	MIreadflush	= 1<<0,	/* and the sampler's (map) cache */
	MIbbend	= 0x0a<<23,	/* MI_BATCH_BUFFER_END */
	MIbbstart	= 0x31<<23 | 2<<6,	/* MI_BATCH_BUFFER_START, in the GTT; secure */
	MIstoreidx	= 0x21<<23 | 1,	/* MI_STORE_DWORD_INDEX */
	MInoop	= 0,
};

/* 3D state (i915_reg.h) */
#define	CMD3D	(3<<29)
enum {
	S3daa	= CMD3D | 0x06<<24 | 1<<16 | 1<<14 | 1<<8 | 1<<6,	/* AA lines: widths 1 */
	S3dfltdiffuse	= CMD3D | 0x1d<<24 | 0x99<<16,
	S3dfltspec	= CMD3D | 0x1d<<24 | 0x9a<<16,
	S3dfltz	= CMD3D | 0x1d<<24 | 0x98<<16,
	S3dcsb	= CMD3D | 0x16<<24 | 0<<0 | 1<<3 | 2<<6 | 3<<9 | 4<<12 | 5<<15 | 6<<18 | 7<<21,	/* coordinate sets n to n */
	S3draster	= CMD3D | 0x07<<24 | 1<<15 | 1<<13 | 1<<8 | 1<<5 | 1<<6 | 2<<3 | 1<<10 | 1<<9,
	S3dsubrectoff	= CMD3D | 0x1c<<24 | 0x11<<19 | 2,
	S3dloadindirect	= CMD3D | 0x1d<<24 | 0x07<<16,
	S3diab	= CMD3D | 0x0b<<24 | 1<<23 | 1<<21 | 0<<16 | 1<<11 | 2<<6 | 1<<5 | 1<<0,	/* independent alpha blend off */
	S3dscissoroff	= CMD3D | 0x1c<<24 | 0x10<<19 | 1<<1,
	S3dstipple	= CMD3D | 0x1d<<24 | 0x83<<16,
	S3dmodes4	= CMD3D | 0x0d<<24 | 1<<23 | 0xc<<18 | 1<<17 | 0xff<<8 | 1<<16 | 0xff,	/* logic op copy, stencil masks */
	S3dbackstencil	= CMD3D | 0x08<<24 | 1<<1,	/* two-sided stencil off */
	S3dbufinfo	= CMD3D | 0x1d<<24 | 0x8e<<16 | 1,
	Bufcolor	= 3<<24,
	Bufdepth	= 7<<24,
	S3ddstvars	= CMD3D | 0x1d<<24 | 0x85<<16,
	Colorargb8888	= 3<<8,
	Depth16	= 0<<2,
	Depth24	= 2<<2,
	S3ddrawrect	= CMD3D | 0x1d<<24 | 0x80<<16 | 3,
	S3dlis	= CMD3D | 0x1d<<24 | 0x04<<16,	/* LOAD_STATE_IMMEDIATE_1 */
	S3dmap	= CMD3D | 0x1d<<24 | 0x00<<16,
	S3dsampler	= CMD3D | 0x1d<<24 | 0x01<<16,
	S3dprogram	= CMD3D | 0x1d<<24 | 0x05<<16,
	S3dconst	= CMD3D | 0x1d<<24 | 0x06<<16,
	S3dprim	= CMD3D | 0x1f<<24,	/* 3DPRIMITIVE, inline */
	Primtrilist	= 0<<18,

	/* S4 */
	S4vfmtxyz	= 1<<6,
	S4vfmtxyzw	= 2<<6,		/* w is 1/w, for the texture coordinates */
	S4vfmtcolor	= 1<<10,
	S4flatcolor	= 1<<15 | 1<<18,	/* colour and alpha from the provoking vertex */
	S4cullnone	= 1<<13,
	S4linewidth1	= 2<<19,
	S4pointwidth1	= 1<<23,
	/* S5 */
	S5write	= 1<<3,		/* the stencil's */
	S5test	= 1<<2,

	/* S6 */
	S6alphatest	= 1<<31,
	S6depthtest	= 1<<19,
	S6blend	= 1<<15,
	S6depthwrite	= 1<<3,
	S6colorwrite	= 1<<2,

	Cmpalways	= 0,
	Cmpgreater	= 5,
	Factzero	= 1,
	Factone	= 2,
	Factsrcalpha	= 5,
	Factinvsrcalpha	= 6,
	Factdstcolor	= 9,

	/* the map state */
	Mapsurf8	= 1<<7,
	Mapsurf16	= 2<<7,
	Mapsurf32	= 3<<7,
	Mtl8	= 1<<3,
	Mtargb8888	= 0<<3,
	Mtabgr8888	= 1<<3,
	Mtxrgb8888	= 2<<3,
	Mtxbgr8888	= 3<<3,
	Mtgr1616	= 0xB<<3,
	Mti16	= 7<<3,
	Mtxi824	= 0xD<<3,
	/* the sampler state */
	Filternearest	= 0,
	Filterlinear	= 1,
	Texwrap	= 0,
	Texclampedge	= 2,
	Texclampborder	= 4,
	Ss3normalized	= 1<<5,
};

/* the pixel shader's registers (REG_TYPE_*) and instructions */
enum {
	Rr	= 0,		/* temporary */
	Rt	= 1,		/* interpolated: 0-7 texture coordinates, 8 diffuse */
	Rc	= 2,		/* constant */
	Rs	= 3,		/* sampler */
	Roc	= 4,		/* the output colour */
	Ru	= 6,		/* temporary, until the next phase (Pc) */

	Tdiffuse	= 8,

	Aadd	= 0x01<<24,
	Amov	= 0x02<<24,
	Amul	= 0x03<<24,
	Amad	= 0x04<<24,
	Adp3	= 0x06<<24,
	Adp4	= 0x07<<24,
	Afrc	= 0x08<<24,
	Arcp	= 0x09<<24,
	Arsq	= 0x0a<<24,
	Aexp	= 0x0b<<24,
	Alog	= 0x0c<<24,
	Acmp	= 0x0d<<24,	/* s0 >= 0 ? s1 : s2 */
	Amin	= 0x0e<<24,
	Amax	= 0x0f<<24,
	Aflr	= 0x10<<24,
	Asat	= 1<<22,	/* the result clamped to [0, 1] */
	Ttexld	= 0x15<<24,
	Ttexldp	= 0x16<<24,
	Ttexkill	= 0x18<<24,	/* drops the pixel if any part of the address is below 0 */
	Ddcl	= 0x19<<24,

	Chall	= 0xF<<10,	/* the channels x y z w, as a write or declaration mask */
	Chx	= 0x1<<10,
	Chy	= 0x2<<10,
	Chxy	= 0x3<<10,
	Chxyzw	= 0xF<<10,
};

/*
 * An image's pages mapped in the GTT, as in igfxtri.c: the mapping
 * stays while the image lives; its space is taken back, oldest first,
 * after the last batch that used it.
 */
typedef struct Gmap Gmap;
struct Gmap
{
	ulong	ga, n;	/* the graphics address, bytes */
	uintptr	p0, p1;	/* the kernel pages mapped */
	u32int	seq;	/* the last batch using them; ig.seq+1 during a call, and after one left to memdraw */
	ulong	call;	/* the call (ig.call) that used them last */
	Gmap	**owner;
	Gmap	*next;
};

/*
 * The GPU's copy of a depth buffer, linear, its pixel (x, y) at
 * column x+xo: the target's first pixel is xo pixels past an aligned
 * address (Rtalign), and depth follows the target's coordinates.
 */
typedef struct Zcopy Zcopy;
struct Zcopy
{
	uchar	*t;
	ulong	size;
	int	pitch;	/* bytes */
	int	bpp;	/* bytes a pixel: 2 Z16, 4 the others */
	int	stencil;	/* a Z24S8: each word's top byte */
	int	xo;
	Gmap	*m;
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
enum {
	Nspan	= 8,
};

typedef struct Hw Hw;
struct Hw
{
	Gmap	*rt, *tex;
	Zcopy	*z;
	u32int	seq;	/* the last batch or blit that drew on or with the image */
	Memdata	*md;
	uchar	*a;	/* its pixels when last used: the pool may move them */
	/*
	 * What the CPU's cache may hold newer than memory, and what the
	 * GPU drew since the CPU last looked: rectangles of the bytes of
	 * the image's memory (bytesof), and that memory's row length.
	 */
	Rectangle	cpu[Nspan];
	ulong	part[Nspan];	/* bytes flushed of cpu[i], which stays */
	int	ncpu;
	int	cpup;
	Rectangle	gpu[Nspan];
	int	ngpu;
	int	gpup;
	Hw	*gnext;	/* in ig.glist, while ngpu != 0 */
	uchar	tri;	/* drawn on by 'T' */
	uchar	disc;	/* discards' look at the texels, plus 1; 0 not looked */
	Rectangle	discr;	/* of this rectangle of them */
};

static struct {
	int	init;	/* 1 ready, -1 off, 0 to start */
	int	flush;	/* images mapped unsnooped, the CPU's cache flushed */
	VGAscr	*scr;
	u32int	*mmio;
	u32int	*gtt;
	ulong	ngtt;	/* entries */
	ulong	fb;	/* the fixed part's graphics address */
	u32int	offseq;	/* the last number sent when the engine seemed hung */
	uchar	*fixed;	/* its kernel memory, at Gbase */
	uchar	*hwsmem;	/* the status page's */
	u32int	*hws;	/* the status page */
	u32int	seq;	/* the last batch's or blit's */
	ulong	call;	/* counts the calls that map pages (gaddr) */
	u32int	scrseq;	/* the last that drew on the screen in the aperture */
	int	slot;
	u32int	slotseq[Nslot];
	Gmap	*ghead, *gtail;
	ulong	glo, ghi, gnext;
	float	*gv;	/* vertices of one call, before batching */
	int	ngv;	/* floats of them there is room for */
	uchar	*stage;	/* a target whose rows the engine can draw on (stagein) */
	ulong	nstage;
	Gmap	*stagem;
	/* gpubusy: from a submission to an idle engine, until it is seen idle */
	ulong	busy;	/* ticks (now) */
	ulong	t0;
	int	running;
	Hw	*glist;	/* the images with pixels the CPU has yet to look for */
	Lock;
} ig;

/* the fixed part's bytes at graphics address ga, through the aperture */
#define	gpage(ga)	((u32int*)((uchar*)ig.scr->vaddr + (ga)))
#define	Ring	ig.fb
#define	Batch	(ig.fb + Ringsz + ig.slot*Slotsz)
#define	Batch0	(ig.fb + Ringsz)

static int	waitseq(u32int);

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
	Slack	= 64*1024,	/* pixels between draws that may be flushed for nothing */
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
	ulong	area;	/* of the r's, summed */
	int	replay;	/* memdraw draws them: i915draw stays out */
	Dqent	e[Maxq];
} dq;

static void	dqflush(void);
static void	dqtouch(Memdata*, int);
static void	dqscreen(void);

static u32int
fu(float f)
{
	u32int u;

	memmove(&u, &f, 4);
	return u;
}

/*
 * GTT entries for the kernel pages of [p, e) from graphics address
 * ga. Gen3 takes the change on the GTT's own write (no TLB flush
 * register); a read back makes sure the writes landed.
 */
static void
gttwrite(ulong ga, uintptr p, uintptr e, u32int type)
{
	u32int *g;

	g = ig.gtt + ga/BY2PG;
	for(p &= ~(uintptr)(BY2PG-1); p < e; p += BY2PG)
		*g++ = (u32int)PADDR(p) | type;
	USED(*(g-1));
}

/*
 * Images in memory are mapped unsnooped where the CPU has CLFLUSH:
 * the 945's snooped reads and writes of system memory run the 3D
 * engine at a third of its speed (teapot3d at 640x480: 21.6 ms of
 * GPU time a frame snooped, 8.5 unsnooped). The CPU's cache is then
 * written back before the GPU reads what the CPU may have written,
 * and dropped before the CPU looks at what the GPU drew.
 */
enum {
	Linesz	= 64,
};

static void
cflush(void *a, ulong n)
{
	uintptr p, e;

	if(!ig.flush || n == 0)
		return;
	e = (uintptr)a + n;
	for(p = (uintptr)a & ~(uintptr)(Linesz-1); p < e; p += Linesz)
		clflush((void*)p);
	mfence();
}

/* the bytes r (bytesof) of the memory at a, in rows of pitch */
static void
cflushrect(uchar *a, int pitch, Rectangle r)
{
	uintptr p, e;
	int y;

	if(!ig.flush || Dx(r) <= 0 || Dy(r) <= 0)
		return;
	for(y = r.min.y; y < r.max.y; y++){
		p = (uintptr)a + (ulong)y*pitch + r.min.x;
		e = p + Dx(r);
		for(p &= ~(uintptr)(Linesz-1); p < e; p += Linesz)
			clflush((void*)p);
	}
	mfence();
}

/*
 * The pixels r of i as a rectangle of its memory: x in bytes, y in
 * rows of *pitch, from Memdata's bdata, so that images sharing the
 * memory agree.
 */
static Rectangle
bytesof(Memimage *i, Rectangle r, int *pitch)
{
	ulong o;
	int x, y, w;

	*pitch = i->width*sizeof(ulong);
	if(i->flags & Frepl)
		r = i->r;
	else if(!rectclip(&r, i->r))
		return ZR;
	o = byteaddr(i, r.min) - i->data->bdata;
	x = o % *pitch;
	y = o / *pitch;
	w = (Dx(r)*i->depth + 7)/8 + (i->depth < 8);
	if(x + w > *pitch)
		return Rect(0, y, *pitch, y+Dy(r)+1);
	return Rect(x, y, x+w, y+Dy(r));
}

#define	NONE(r)	((r).max.y <= (r).min.y)

static int
area(Rectangle r)
{
	return Dx(r)*Dy(r);
}

/*
 * Add b to the *n rectangles at l: to one of them, unless a rectangle
 * round both would be mostly bytes in neither. Its index.
 */
static int
addspan(Rectangle *l, int *n, Rectangle b)
{
	Rectangle c;
	int k, best, grow, g;

	best = 0;
	grow = 0;
	for(k = 0; k < *n; k++){
		if(rectinrect(b, l[k]))
			return k;
		c = l[k];
		combinerect(&c, b);
		g = area(c) - area(l[k]) - area(b);
		if(k == 0 || g < grow){
			best = k;
			grow = g;
		}
	}
	if(*n != 0 && (grow <= area(b)/2 || *n == Nspan)){
		combinerect(&l[best], b);
		return best;
	}
	l[*n] = b;
	return (*n)++;
}

/* the CPU is about to write r of i */
static void
cpuwrites(Hw *h, Memimage *i, Rectangle r)
{
	Rectangle b;
	int k, n, pitch;

	b = bytesof(i, r, &pitch);
	if(NONE(b))
		return;
	if(h->ncpu != 0 && h->cpup != pitch){
		for(k = 0; k < h->ncpu; k++)
			cflushrect(h->md->bdata, h->cpup, h->cpu[k]);
		h->ncpu = 0;
	}
	h->cpup = pitch;
	n = h->ncpu;
	k = addspan(h->cpu, &h->ncpu, b);
	if(k == n)
		h->part[k] = 0;
}

static void
needsync(void)
{
	memsyncall = dq.n != 0 || ig.glist != nil;
}

/* the GPU is done with h's image, and the CPU is about to look */
static void
gpudrop(Hw *h)
{
	Hw **l;
	int i;

	if(h->ngpu == 0)
		return;
	for(i = 0; i < h->ngpu; i++)
		cflushrect(h->md->bdata, h->gpup, h->gpu[i]);
	h->ngpu = 0;
	for(l = &ig.glist; *l != nil; l = &(*l)->gnext)
		if(*l == h){
			*l = h->gnext;
			break;
		}
	h->gnext = nil;
}

/*
 * The GPU is about to use r of i: what the CPU wrote there goes to
 * memory. A line of the cache left dirty would later be written over
 * the GPU's pixels in it, so the lines r only touches go too, and
 * at the end of a row those reach into the next. A rectangle flushed
 * in parts stays, as the rest of it is still to go; when the parts
 * come to its size, all of it goes, so that many draws on it (the
 * calls of a frame) do not flush the same lines each time.
 */
static void
gpuuses(Hw *h, Memimage *i, Rectangle r)
{
	Rectangle b, c;
	int k, pitch;

	if(h->ncpu == 0)
		return;
	b = bytesof(i, r, &pitch);
	if(NONE(b))
		return;
	b.min.x -= Linesz-1;
	b.max.x += Linesz-1;
	if(b.min.x < 0 || b.max.x > pitch)
		b = Rect(0, b.min.y-1, pitch, b.max.y+1);
	for(k = 0; k < h->ncpu; ){
		c = b;
		if(h->cpup != pitch)
			c = h->cpu[k];
		else if(!rectclip(&c, h->cpu[k])){
			k++;
			continue;
		}
		h->part[k] += area(c);
		if(h->part[k] < area(h->cpu[k])){
			cflushrect(h->md->bdata, h->cpup, c);
			k++;
			continue;
		}
		cflushrect(h->md->bdata, h->cpup, h->cpu[k]);
		h->ncpu--;
		h->cpu[k] = h->cpu[h->ncpu];
		h->part[k] = h->part[h->ncpu];
	}
}

/*
 * The GPU was sent a drawing on r of i. The rectangles are kept
 * apart where one round both would be mostly pixels it did not draw.
 */
static void
gpudrew(Hw *h, Memimage *i, Rectangle r)
{
	Rectangle b;
	int pitch;

	b = bytesof(i, r, &pitch);
	if(NONE(b))
		return;
	if(h->ngpu != 0 && h->gpup != pitch){
		waitseq(ig.seq);
		gpudrop(h);
	}
	if(h->ngpu == 0){
		h->gpup = pitch;
		h->gnext = ig.glist;
		ig.glist = h;
		memsyncall = 1;
	}
	addspan(h->gpu, &h->ngpu, b);
}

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
 * and it is the last to come round again.
 */
static int
gevict(void)
{
	Gmap *m;

	m = ig.ghead;
	if((int)(m->seq - ig.seq) > 0){
		if(m->call == ig.call){
			ig.gnext = m->ga + m->n;
			if(m->next != nil){
				ig.ghead = m->next;
				m->next = nil;
				ig.gtail->next = m;
				ig.gtail = m;
			}
			return 0;
		}
		/* a call that mapped it and then left the drawing to memdraw */
		m->seq = ig.seq;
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

/* map the pages [p0, p1) for *o, in the next space in turn (igfxtri.c) */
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
	gttwrite(m->ga, p0, p1, ig.flush ? Pvalid : Psnoop|Pvalid);
	cflush((void*)p0, n);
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
 * them; ~0 if they can't be mapped.
 */
static ulong
gaddr(Gmap **o, uchar *a, ulong n)
{
	uintptr p0, p1, v;
	Gmap *m;

	v = (uintptr)ig.scr->vaddr;
	if(v != 0 && (uintptr)a >= v && (uintptr)a + n <= v + Gbase)
		return (uintptr)a - v;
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
	m->call = ig.call;
	return m->ga + ((uintptr)a - m->p0);
}

static Hw*
gethw(Memdata *md)
{
	Hw *h;

	h = md->hw;
	if(h == nil){
		/* what the CPU wrote before is flushed as it is mapped (gmapnew) */
		if((h = mallocz(sizeof(Hw), 1)) == nil)
			return nil;
		h->md = md;
		h->a = md->bdata;
		md->hw = h;
	}
	if(h->a != md->bdata){
		h->a = md->bdata;
		h->ncpu = 0;
		gdrop(&h->rt);
		gdrop(&h->tex);
	}
	return h;
}

static Zcopy*
zof(Memdata *md)
{
	Hw *h;

	h = md->hw;
	return h != nil ? h->z : nil;
}

/*
 * Time here is the clock's ticks on processor 0: fastticks are each
 * processor's own cycle counter, which need not agree with another's
 * (on a Core Duo they do not), and a process may wait on one and
 * look again on the other.
 */
static ulong
now(void)
{
	return MACHP(0)->ticks;
}

/*
 * gpubusy's accounting: the engine seen idle, or sent work. The
 * clock (i915tick) and processes do it, on any processor, so under
 * busylock. A busy time counted in ticks is a tick out at either
 * end, the same on average either way.
 */
static Lock busylock;

static ulong
since(ulong t0)
{
	return now() - t0;
}

static void
idleseen(void)
{
	ilock(&busylock);
	if(ig.running && (int)(ig.hws[Seqno] - ig.seq) >= 0){
		ig.busy += since(ig.t0);
		ig.running = 0;
	}
	iunlock(&busylock);
}

static void
started(void)
{
	ilock(&busylock);
	if(!ig.running){
		ig.t0 = now();
		ig.running = 1;
	}
	iunlock(&busylock);
}

static uvlong
i915busy(void)
{
	static uvlong last;
	uvlong b;

	idleseen();
	ilock(&busylock);
	b = ig.busy;
	if(ig.running)
		b += since(ig.t0);
	b = (uvlong)TK2MS(b)*1000000;
	if(b < last)
		b = last;
	last = b;
	iunlock(&busylock);
	return b;
}

static int	i915fill(VGAscr*, Rectangle, ulong);
static int	i915scroll(VGAscr*, Rectangle, Rectangle);

static void
i915tick(void)
{
	if(ig.init > 0)
		idleseen();
	else if(ig.init < 0 && ig.offseq != 0 && (int)(ig.hws[Seqno] - ig.offseq) >= 0
	&& (ig.mmio[Rhead] & Headmask) == (ig.mmio[Rtail] & 0x1FFFF8)){
		/* it was slow, not hung: everything sent is done */
		print("i915: the engine finished after all; on again\n");
		ig.offseq = 0;
		ig.running = 0;
		ig.init = 1;
		ig.scr->fill = i915fill;
		ig.scr->scroll = i915scroll;
	}
}

static void
off(char *why)
{
	u32int a, *p;
	int i;

	a = ig.mmio[Acthd];
	print("i915: %s: head %#ux tail %#ux acthd %#ux ipeir %#ux ipehr %#ux eir %#ux esr %#ux\n",
		why, ig.mmio[Rhead], ig.mmio[Rtail], a, ig.mmio[Ipeir],
		ig.mmio[Ipehr], ig.mmio[Eir], ig.mmio[Esr]);
	print("i915: last done %ud, last sent %ud; the GPU is off\n", ig.hws[Seqno], ig.seq);
	/* the commands round the one the engine is at, if it is in our batches */
	if(ig.fb != 0 && a >= Batch0 && a < Batch0 + Nslot*Slotsz){
		a &= ~3;
		p = gpage(a < Batch0 + 32 ? Batch0 : a - 32);
		print("i915: from %#ux:", (u32int)(a < Batch0 + 32 ? Batch0 : a - 32));
		for(i = 0; i < 24; i++)
			print(" %.8ux", p[i]);
		print("\n");
		p = gpage(a - (a - Batch0) % Slotsz);
		print("i915: its batch:");
		for(i = 0; i < 48; i++)
			print(" %.8ux", p[i]);
		print("\n");
	}
	ig.offseq = ig.seq;
	ig.init = -1;
	ig.scr->fill = nil;
	ig.scr->scroll = nil;
	needsync();
}

/*
 * A time to wait from, for stalled: with interrupts off the clock
 * may not tick (on processor 0), but the process stays on this
 * processor, whose fastticks then do.
 */
typedef struct Since Since;
struct Since
{
	ulong	t;
	uvlong	f;
};

static void
mark(Since *s)
{
	s->t = now();
	s->f = fastticks(nil);
}

/* has the engine stood still for Hangms since s? */
static int
stalled(Since *s)
{
	if(!islo())
		return fastticks2us(fastticks(nil) - s->f) > Hangms*1000;
	return TK2MS(now() - s->t) > Hangms;
}

/*
 * Wait for the batch or blit numbered s: 0, or -1 if the engine did
 * not move on (its head, the command it is at, the last number done)
 * for Hangms. Time alone is no sign of a hang: the waiting process
 * may not run for a while when the CPU is busy. There is no engine
 * reset here: after a hang memdraw draws; if the engine finishes
 * after all, the clock turns it on again (i915tick).
 */
static int
waitseq(u32int s)
{
	Since t0;
	u32int h, a, d, h0, a0, d0;
	int i;

	if(ig.init < 0)
		return -1;
	/* memdraw asks before every draw: no slow register reads then */
	if((int)(ig.hws[Seqno] - s) >= 0){
		if(ig.running)
			idleseen();
		return 0;
	}
	mark(&t0);
	h0 = ig.mmio[Rhead];
	a0 = ig.mmio[Acthd];
	d0 = ig.hws[Seqno];
	for(i = 0;; i++){
		if((int)(ig.hws[Seqno] - s) >= 0){
			idleseen();
			return 0;
		}
		if((i & 1023) == 1023){
			h = ig.mmio[Rhead];
			a = ig.mmio[Acthd];
			d = ig.hws[Seqno];
			if(h != h0 || a != a0 || d != d0){
				h0 = h;
				a0 = a;
				d0 = d;
				mark(&t0);
			}else if(stalled(&t0))
				break;
			if(islo())
				sched();
		}
	}
	if((int)(ig.hws[Seqno] - s) >= 0)
		return 0;
	off("the engine stopped");
	return -1;
}

/* wait for everything sent */
static int
gpuidle(void)
{
	if(ig.init <= 0)
		return 0;
	if(waitseq(ig.seq) < 0)
		return -1;
	needsync();
	return 0;
}

static int
hwwait(Hw *h)
{
	if(h != nil && waitseq(h->seq) < 0)
		return -1;
	if(ig.init > 0 && (int)(ig.hws[Seqno] - ig.seq) >= 0)
		needsync();
	return 0;
}

/*
 * Wait for n free dwords from t on: the head is what the engine has
 * yet to read, and the tail stays 16 dwords short of it. -1 if the
 * engine does not move on for Hangms, as in waitseq.
 */
static int
ringwait(int t, int n)
{
	Since t0;
	u32int h0, a0;
	int h, s, i;

	mark(&t0);
	h0 = ig.mmio[Rhead];
	a0 = ig.mmio[Acthd];
	for(i = 0;; i++){
		h = (ig.mmio[Rhead] & Headmask)/4 % (Ringsz/4);
		s = h - (t + 16);
		if(s < 0)
			s += Ringsz/4;
		if(s >= n)
			return 0;
		if((i & 1023) == 1023){
			if(ig.mmio[Rhead] != h0 || ig.mmio[Acthd] != a0){
				h0 = ig.mmio[Rhead];
				a0 = ig.mmio[Acthd];
				mark(&t0);
			}else if(stalled(&t0))
				return -1;
			if(islo())
				sched();
		}
	}
}

/*
 * Room for n dwords in the ring at its tail, which is returned; the
 * ring wraps with MI_NOOPs, which the next tail written sends.
 */
static int
ringspace(int n)
{
	u32int *r;
	int t;

	t = ig.mmio[Rtail]/4 % (Ringsz/4);
	if(t + n > Ringsz/4){
		if(ringwait(t, Ringsz/4 - t) < 0)
			return -1;
		r = gpage(Ring);
		while(t < Ringsz/4)
			r[t++] = MInoop;
		t = 0;
	}
	if(ringwait(t, n) < 0)
		return -1;
	return t;
}

/*
 * Put n dwords of cmd in the ring, then a flush and the next sequence
 * number to the status page; the number is returned, 0 on failure.
 */
static u32int
ringput(u32int *cmd, int n)
{
	u32int *r;
	int t;

	t = ringspace(n + 8);
	if(t < 0){
		off("no room in the ring");
		return 0;
	}
	r = gpage(Ring);
	while(n-- > 0)
		r[t++] = *cmd++;
	r[t++] = MIflush;
	r[t++] = MIstoreidx;
	r[t++] = Seqno*4;
	r[t++] = ++ig.seq;
	r[t++] = MInoop;
	if(t & 1)
		r[t++] = MInoop;
	coherence();
	ig.mmio[Rtail] = (t*4) % Ringsz;
	started();
	memsyncall = 1;
	return ig.seq;
}

/* start the batch in the slot, and move to the next */
static int
run(void)
{
	u32int cmd[2];

	cmd[0] = MIbbstart;
	cmd[1] = Batch;
	if(ringput(cmd, 2) == 0)
		return -1;
	ig.slotseq[ig.slot] = ig.seq;
	ig.slot = (ig.slot + 1) % Nslot;
	return 0;
}

static void	i915sync(Memimage*, Rectangle, int);
static int	i915freed(Memdata*);
static int	seqdone(ulong);
static void	drophw(Memdata*);
static int	i915draw(Memdrawparam*);
static int	i915first(Memdrawparam*);
static int	i915tri(Memtriparam*, Rectangle, Point);
static int	(*otherdraw)(Memdrawparam*);

/*
 * The engine may read past the end of an image, through entries no
 * image was mapped at yet, which hold what was there at power on or
 * what a kernel before left: have all of them lead to one page of
 * zeros (igfxtri.c).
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
	cflush(p, BY2PG);
	e = (u32int)PADDR(p) | (ig.flush ? Pvalid : Psnoop|Pvalid);
	for(i = Gmaps/BY2PG; i < ig.ngtt; i++)
		ig.gtt[i] = e;
	USED(ig.gtt[i-1]);
	return 0;
}

/*
 * The graphics address of Fixedsz bytes of stolen memory after the
 * screen (at graphics address 0), 0 if there are not that many. A
 * ring there is in the same pages after a reboot (fshalt -r), where
 * a GTT entry changed under the engine might not be seen.
 */
static ulong
stolenfixed(VGAscr *scr)
{
	ulong ga, n0, i;
	u32int e0, gtt;

	ga = ((ulong)scr->pitch*scr->height + 0xFFFF) & ~0xFFFF;
	n0 = ga/BY2PG;
	if(ga + Fixedsz > Gbase || n0 + Fixedsz/BY2PG > ig.ngtt)
		return 0;
	e0 = ig.gtt[n0];
	gtt = ig.mmio[Pgtblctl] & ~0xFFF;
	if((e0 & Pvalid) == 0 || (e0 & ~0xFFF) >= gtt
	|| gtt - (e0 & ~0xFFF) < Fixedsz || gtt - (e0 & ~0xFFF) > 64<<20)
		return 0;
	for(i = 1; i < Fixedsz/BY2PG; i++)
		if(ig.gtt[n0+i] != e0 + i*BY2PG)
			return 0;
	return ga;
}

static int
i915init(void)
{
	VGAscr *scr;
	Pcidev *p;
	char *s;
	int i;

	if((s = getconf("*i9153d")) != nil && atoi(s) == 0)
		return -1;
	scr = &vgascreen[0];
	if(scr->dev == nil || strcmp(scr->dev->name, "igfx") != 0 || scr->mmio == nil)
		return -1;
	p = scr->pci;
	switch(p->did){
	default:
		return -1;
	case 0x2582: case 0x2592:	/* 915G, 915GM */
	case 0x2772: case 0x27a2: case 0x27ae:	/* 945G, 945GM, 945GME */
		break;
	}
	if(scr->vaddr == nil || scr->apsize < Fixedend || (p->mem[3].bar & 1) != 0 || p->mem[3].size == 0)
		return -1;
	ig.scr = scr;
	ig.mmio = (u32int*)scr->mmio;
	if(ig.gtt == nil){
		ig.gtt = vmap(p->mem[3].bar & ~0xF, p->mem[3].size);
		if(ig.gtt == nil)
			return -1;
	}
	ig.ngtt = p->mem[3].size/4;
	/*
	 * The engine's writes to memory (the status page, images) are
	 * bus master cycles: without them it waits on its first store.
	 */
	pcisetbme(p);
	ig.flush = (m->cpuiddx & Clflush) != 0;
	if((uvlong)ig.ngtt*BY2PG < (uvlong)Gmaps + Gmapmin){
		print("i915: a GTT of %lud pages is too small\n", ig.ngtt);
		return -1;
	}
	if((ig.fb = stolenfixed(scr)) == 0){
		if(ig.fixed == nil){
			if((ig.fixed = mallocalign(Fixedsz, BY2PG, 0, 0)) == nil)
				return -1;
			/*
			 * The fixed part is written through the aperture from
			 * now on: no dirty line of the cached alias may be left
			 * to be written back over it.
			 */
			wbinvd();
		}
		gttwrite(Gbase, (uintptr)ig.fixed, (uintptr)ig.fixed + Fixedsz, Pvalid);
		ig.fb = Gbase;
	}

	if(ig.glo == 0){
		if(gttfill() < 0)
			return -1;
		ig.glo = ig.gnext = Gmaps;
		ig.ghi = ig.ngtt*BY2PG;
	}

	/*
	 * The status page, which the engine writes by its physical
	 * address: kernel memory, its writes snooping the CPU's caches,
	 * as Linux has it on 915 and 945.
	 */
	if(ig.hwsmem == nil && (ig.hwsmem = mallocalign(BY2PG, BY2PG, 0, 0)) == nil)
		return -1;
	ig.hws = (u32int*)ig.hwsmem;
	memset(ig.hws, 0, BY2PG);
	ig.hws[Seqno] = ig.seq;
	coherence();
	ig.mmio[Hwspga] = PADDR(ig.hwsmem);
	USED(ig.mmio[Hwspga]);

	/* the engine's writes while the CPU is in C3, as Linux sets it on Gen3 */
	ig.mmio[Miarb] = Arbc3lp<<16 | Arbc3lp;

	/*
	 * A kernel before a reboot (fshalt -r) may have left the ring on.
	 * Idle and at this address, it is kept as it is. A busy one is
	 * left alone: there is no reset on 915 and 945.
	 */
	if(ig.mmio[Rctl] & 1){
		if((ig.mmio[Rhead] & 0x1FFFFC) != (ig.mmio[Rtail] & 0x1FFFF8)){
			print("i915: the ring is busy: head %#ux tail %#ux\n", ig.mmio[Rhead], ig.mmio[Rtail]);
			return -1;
		}
		if((ig.mmio[Rstart] & ~0xFFF) == Ring && (ig.mmio[Mimode] & Modeidle) != 0){
			print("i915: engine on, ring kept at %#lux, tail %#ux\n", ig.fb, ig.mmio[Rtail]);
			return 1;
		}
	}

	/* stop the ring (Linux's stop_ring): MI_MODE's STOP_RING, then wait for MODE_IDLE */
	ig.mmio[Mimode] = (Stopring<<16) | Stopring;
	for(i = 0; i < 1000 && (ig.mmio[Mimode] & Modeidle) == 0; i++)
		microdelay(10);
	if((ig.mmio[Mimode] & Modeidle) == 0){
		print("i915: the engine does not stop: mimode %#ux head %#ux tail %#ux\n",
			ig.mmio[Mimode], ig.mmio[Rhead], ig.mmio[Rtail]);
		ig.mmio[Mimode] = Stopring<<16;
		return -1;
	}
	ig.mmio[Rctl] = 0;
	ig.mmio[Rhead] = 0;
	ig.mmio[Rtail] = 0;
	USED(ig.mmio[Rhead]);
	ig.mmio[Mimode] = Stopring<<16;
	ig.mmio[Rstart] = Ring;
	ig.mmio[Rctl] = (Ringsz/BY2PG - 1)<<12 | 1;
	for(i = 0; i < 1000 && (ig.mmio[Rctl] & 1) == 0; i++)
		microdelay(10);
	if((ig.mmio[Rctl] & 1) == 0 || ig.mmio[Rstart] != Ring){
		print("i915: the ring did not start\n");
		return -1;
	}
	print("i915: engine on, GTT %llud MB, ring at %#lux%s\n", (uvlong)ig.ngtt*BY2PG >> 20,
		ig.fb, ig.fb != Gbase ? " (stolen)" : "");
	return 1;
}

static int
on(void)
{
	static int clock;

	if(ig.init == 0){
		ig.init = -1;	/* its prints may draw */
		ig.init = i915init();
		if(ig.init > 0){
			memsynchook = i915sync;
			memfreehook = i915freed;
			gpudraw = i915draw;
			gpubusy = i915busy;
			gpuflush = dqscreen;
			if(!clock){
				clock = 1;
				addclock0link(i915tick, 10);
			}
			/* a first wait shows the ring works before anything draws */
			if(ringput(nil, 0) == 0 || waitseq(ig.seq) < 0)
				ig.init = -1;
		}else if(gpudraw == i915first)
			gpudraw = otherdraw;	/* not this GPU */
	}
	return ig.init > 0;
}

/*
 * Blits on the ring: fills and scrolls of the screen in the aperture
 * (softscreen off), at graphics address 0. They are queued; memdraw
 * waits (i915sync) before it touches the screen.
 */
enum {
	Minblt	= 64*64,	/* pixels: smaller ones the CPU does as fast */
};

static int
blit(u32int *cmd, int n)
{
	u32int s;

	if(!hwaccel || !on())
		return 0;
	if((s = ringput(cmd, n)) == 0)
		return 0;
	ig.scrseq = s;
	return 1;
}

static int
i915fill(VGAscr *scr, Rectangle r, ulong color)
{
	u32int cmd[6];

	if(Dx(r)*Dy(r) < Minblt || scr->gscreen->depth != 32)
		return 0;
	cmd[0] = 2<<29 | 0x50<<22 | 3<<20 | 4;	/* XY_COLOR_BLT, all 4 channels */
	cmd[1] = 3<<24 | 0xF0<<16 | scr->pitch;	/* 32 bit, PATCOPY, pitch in bytes */
	cmd[2] = r.min.y<<16 | r.min.x;
	cmd[3] = r.max.y<<16 | r.max.x;
	cmd[4] = 0;
	cmd[5] = color;
	return blit(cmd, nelem(cmd));
}

static int
i915scroll(VGAscr *scr, Rectangle r, Rectangle sr)
{
	u32int cmd[8];

	if(Dx(r)*Dy(r) < Minblt || scr->gscreen->depth != 32)
		return 0;
	cmd[0] = 2<<29 | 0x53<<22 | 3<<20 | 6;	/* XY_SRC_COPY_BLT, all 4 channels */
	cmd[1] = 3<<24 | 0xCC<<16 | scr->pitch;	/* 32 bit, SRCCOPY */
	cmd[2] = r.min.y<<16 | r.min.x;
	cmd[3] = r.max.y<<16 | r.max.x;
	cmd[4] = 0;
	cmd[5] = sr.min.y<<16 | sr.min.x;
	cmd[6] = scr->pitch;
	cmd[7] = 0;
	return blit(cmd, nelem(cmd));
}

/* vgaigfx.c's i915drawinit: Gen3's fills and scrolls, if this is Gen3 */
static int
i915draw2d(VGAscr *scr)
{
	switch(scr->pci->did){
	default:
		return 0;
	case 0x2582: case 0x2592:
	case 0x2772: case 0x27a2: case 0x27ae:
		break;
	}
	if(scr->gscreen->depth != 32 || scr->apsize < Fixedend
	|| scr->pitch*scr->height > Gbase)
		return 0;
	scr->fill = i915fill;
	scr->scroll = i915scroll;
	return 1;
}

/* memdraw's depth to the GPU's, and back: the top 24 bits go to the bottom, a stencil the other way */
static void
zupload(Memimage *i, Zcopy *z)
{
	int x, y;
	uchar *p;
	u16int *t16;
	u32int *t32;

	for(y = 0; y < Dy(z->r); y++){
		p = byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		if(z->bpp == 2){
			t16 = (u16int*)(z->t + y*z->pitch) + z->xo;
			for(x = 0; x < Dx(z->r); x++, p += 2)
				t16[x] = p[0] | p[1]<<8;
		}else{
			t32 = (u32int*)(z->t + y*z->pitch) + z->xo;
			for(x = 0; x < Dx(z->r); x++, p += 4)
				t32[x] = p[1] | p[2]<<8 | p[3]<<16 | (z->stencil ? p[0]<<24 : 0);
		}
	}
	cflush(z->t, z->size);
}

static void
zdownload(Memimage *i, Zcopy *z)
{
	int x, y;
	uchar *p;
	u16int *t16;
	u32int *t32, v;

	cflush(z->t, z->size);
	for(y = 0; y < Dy(z->r); y++){
		p = byteaddr(i, Pt(z->r.min.x, z->r.min.y+y));
		if(z->bpp == 2){
			t16 = (u16int*)(z->t + y*z->pitch) + z->xo;
			for(x = 0; x < Dx(z->r); x++, p += 2){
				p[0] = t16[x];
				p[1] = t16[x]>>8;
			}
		}else{
			t32 = (u32int*)(z->t + y*z->pitch) + z->xo;
			for(x = 0; x < Dx(z->r); x++, p += 4){
				v = t32[x];
				p[0] = z->stencil ? v>>24 : 0;
				p[1] = v;
				p[2] = v>>8;
				p[3] = v>>16;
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
	int bpp;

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
	case Z24S8:
	case ZAUTO:	/* the best the GPU has: 24 bits, as Z24X8 */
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
	z->stencil = zb->chan == Z24S8;
	z->r = zb->r;
	z->zero = zb->zero;
	z->width = zb->width;
	z->pitch = ((Dx(zb->r) + Rtalign/4)*bpp + 63) & ~63;
	z->size = (z->pitch*Dy(zb->r) + 127) & ~127;	/* as memapart */
	if(z->size > ig.ghi - ig.glo || (z->t = mallocalign(z->size, BY2PG, 0, 0)) == nil){
		free(z);
		return nil;
	}
	z->state = Zcpu;
	h->z = z;
	return z;
}

/*
 * memsynchook: memdraw is about to touch r of i; nil i: the image
 * pool may move blocks (allocmemimage), so everything must be done.
 */
static void
i915sync(Memimage *i, Rectangle r, int mode)
{
	Zcopy *z;
	Hw *h;

	if(dq.n != 0)
		dqtouch(i != nil ? i->data : nil, mode);
	if(i == nil){
		gpuidle();
		while(ig.glist != nil)
			gpudrop(ig.glist);
		needsync();
		memreap(seqdone, drophw);
		return;
	}
	if(ishwimage(i) && waitseq(ig.scrseq) < 0)
		return;
	h = i->data->hw;
	hwwait(h);
	if(mode == Mwait)
		return;
	if(h != nil){
		gpudrop(h);
		if(mode != Mread){
			cpuwrites(h, i, r);
			h->disc = 0;
		}
	}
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
			zdownload(i, z);
		z->state = Zcpu;
		break;
	}
}

/* s's batch is done, or the engine is off */
static int
seqdone(ulong s)
{
	return ig.init <= 0 || (int)(ig.hws[Seqno] - (u32int)s) >= 0;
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
	gpudrop(h);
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
i915freed(Memdata *md)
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
 * A solid fill by the blitter of what ga maps: Dx(r)×Dy(r) pixels
 * of bpp bytes from byte offset off, rows pitch bytes apart. It goes
 * on the ring after the batches before it; its number, 0 on failure.
 */
static u32int
gfill(ulong ga, ulong off, int pitch, Rectangle r, int bpp, u32int v)
{
	u32int cmd[6];

	cmd[0] = 2<<29 | 0x50<<22 | 4;		/* XY_COLOR_BLT */
	cmd[1] = 0xF0<<16 | pitch;		/* PATCOPY */
	if(bpp == 4){
		cmd[0] |= 3<<20;		/* all 4 channels */
		cmd[1] |= 3<<24;
	}else
		cmd[1] |= 1<<24;		/* 16 bits */
	cmd[2] = r.min.y<<16 | r.min.x;
	cmd[3] = r.max.y<<16 | r.max.x;
	cmd[4] = ga + off;
	cmd[5] = v;
	return ringput(cmd, nelem(cmd));
}

/*
 * gpudraw: a big SoverD through a full mask, of an image with alpha
 * or a translucent colour, as two triangles. The shader's
 * colour is the source's, and the blender rounds the rest once; near
 * a half it may go the other way than memdraw, one off. Or a copy of what
 * the GPU drew to an image with alpha from one without, or back, which
 * memdraw converts pixel by pixel.
 */
static int
i915blend(Memdrawparam *par)
{
	Memimage *src;
	Memtriparam t;
	Vertex v[6];
	Point d;
	Hw *h;
	int i, r;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	src = par->src;
	if((par->state & Fullmask) != Fullmask)
		return 0;
	if(par->op == S){
		h = src->data->hw;
		if(h == nil || h->rt == nil || (src->flags & Frepl) != 0
		|| !(src->chan == ARGB32 && par->dst->chan == XRGB32)
		&& !(src->chan == XRGB32 && par->dst->chan == ARGB32))
			return 0;
	}else if(par->op != SoverD)
		return 0;
	else if(par->state & Simplesrc){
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
	t.op = par->op;
	t.r = par->r;
	r = i915tri(&t, par->r, ZP);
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
	Rectangle b;
	ulong a;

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
	|| mask->width*sizeof(ulong) > Maxpitch
	|| Dx(dst->r) > Maxside-Rtalign/4 || Dy(dst->r) > Maxside
	|| dst->width*sizeof(ulong) > Maxpitch || (dst->width*sizeof(ulong) & (Rtpitch-1)) != 0)
		return 0;
	a = area(par->r);
	if(dq.n != 0){
		b = dq.bbox;
		combinerect(&b, par->r);
		if(area(b) > 4*(dq.area + a) + Slack)
			dqflush();	/* too far apart: see gpudrew */
	}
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
		dq.area = 0;
	}else
		combinerect(&dq.bbox, par->r);
	dq.e[dq.n].r = par->r;
	dq.e[dq.n].mp = par->mr.min;
	dq.n++;
	dq.area += a;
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
i915d2(Memdrawparam *par)
{
	if(!may2d())
		return 0;
	if(ig.init <= 0 && !on())
		return 0;
	return dqadd(par) || i915blend(par);
}

/*
 * gpudraw: a depth buffer the GPU keeps, cleared whole from a 1×1
 * replicated buffer of its format (the raw copy of §2.2), is cleared
 * in the GPU's copy alone, by the blitter after the batches using
 * it; and a solid fill of an image the GPU draws on goes to the
 * blitter too, so neither waits for the GPU nor writes through the
 * CPU's cache.
 */
static int
i915draw(Memdrawparam *par)
{
	Memimage *dst;
	Zcopy *z;
	Hw *h;
	u32int v, s;
	ulong i, ga;
	uchar *a;
	int y, m;

	if(dq.replay)
		return 0;
	ig.call++;
	dst = par->dst;
	z = zof(dst->data);
	h = dst->data->hw;
	if(hwaccel && ig.init > 0 && z != nil && eqrect(par->r, dst->r) && eqrect(z->r, dst->r)
	&& par->op == S && (par->state & (Simplesrc|Fullmask)) == (Simplesrc|Fullmask)
	&& par->src->chan == dst->chan){
		v = par->sval;
		ga = gaddr(&z->m, z->t, z->size);
		if(ga != ~0){
			v = z->bpp == 2 ? v & 0xFFFF : v>>8 | (z->stencil ? v<<24 : 0);
			s = gfill(ga, 0, z->pitch, Rect(z->xo, 0, z->xo+Dx(z->r), Dy(z->r)), z->bpp, v);
			if(s == 0)
				return 0;
			h->seq = s;
			z->state = Zgpu;
			return 1;
		}
		v = par->sval;
		if(hwwait(dst->data->hw) < 0)
			return 0;
		if(z->bpp == 2){
			v &= 0xFFFF;
			v |= v<<16;
			for(i = 0; i < z->size; i += 4)
				*(u32int*)(z->t + i) = v;
		}else{
			v = v>>8 | (z->stencil ? v<<24 : 0);
			for(y = 0; y < Dy(z->r); y++)
				for(i = 0; i < Dx(z->r); i++)
					((u32int*)(z->t + y*z->pitch))[z->xo + i] = v;
		}
		cflush(z->t, z->size);
		z->state = Zgpu;
		return 1;
	}
	m = Simplesrc|Simplemask|Fullmask;
	if(hwaccel && ig.init > 0 && h != nil && z == nil && !ishwimage(dst)
	&& dst->depth == 32 && dst->width*sizeof(ulong) < 0x8000 && memapart(dst->data)
	&& par->op == S && (par->state & m) == m
	&& Dx(par->r)*Dy(par->r) >= Minblt && (h->tri || h->ngpu != 0)){
		if(dq.n != 0)
			dqtouch(dst->data, Mwrite);
		h = gethw(dst->data);
		a = byteaddr(dst, dst->r.min);
		ga = gaddr(&h->rt, a, (ulong)(Dy(dst->r)-1)*dst->width*sizeof(ulong) + Dx(dst->r)*4);
		if(ga != ~0){
			gpuuses(h, dst, par->r);
			s = gfill(ga, byteaddr(dst, par->r.min) - a, dst->width*sizeof(ulong),
				Rect(0, 0, Dx(par->r), Dy(par->r)), 4, par->sdval);
			if(s == 0)
				return 0;
			h->seq = s;
			gpudrew(h, dst, par->r);
			h->disc = 0;
			return 1;
		}
	}
	if(i915d2(par))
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

/*
 * The discard rule (§4), as igfxtri.c: Kclear if no fragment has alpha
 * 0, Kkill if some may be transparent black, which the alpha test
 * drops, Kadd if some may be additive (alpha 0, colour not), which
 * goes to memdraw.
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

/* the rule for the texels of src alone */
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
	 * often: the answer is kept with the image until it is drawn on
	 * (i915sync, or by the GPU).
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

/* a texture, as the sampler reads it */
typedef struct Tex Tex;
struct Tex
{
	int	au, av;		/* past its edges: Texwrap, Texclampedge or Texclampborder */
	int	bx, by;		/* sp - src->r.min; a program's is at 0,0 */
	int	tw, th;
	double	itw, ith;	/* 1/tw, 1/th */
	ulong	ga;
	int	fmt, pitch;
	int	rgba;		/* as texfmt says */
	int	grey;		/* the texel's value for all four channels */
	int	depth;		/* a depth buffer: its value, 0, 0, 1 */
	int	smooth;
	int	lod;		/* levels past the first (Gmip) */
};

typedef struct Map Map;
struct Map
{
	Point	o;		/* the target's origin, in dst */
	int	ntex;		/* the textures, multiplied */
	Tex	t[Maxsrc];
	int	prog;		/* a program's: its vertices are x y z w and what it passes on */
	int	npass;
	int	nf;		/* floats a vertex */
	int	zbits;		/* 16, 24, or 0 */
	int	flat;		/* c the same at a triangle's vertices: kept exact */
	double	zs, zb;		/* depth as z·zs + zb (emit) */
	ulong	srgba;		/* a plain colour, when ntex is 0 */
	Rectangle	clip;	/* r and Margin round it, from o */
};

typedef struct Pt2 Pt2;
struct Pt2
{
	double	x, y;
	int	on;
};

static int
calc11(int a, int b)
{
	int t;

	t = a*b + 128;
	return (t + (t>>8)) >> 8;
}

/* where a vertex is; x, y in 28.4 from the origin, q in (0, 1] */
static void
place(Map *m, float *g, double x, double y, double z, double q)
{
	g[0] = x*(1.0/16);
	g[1] = y*(1.0/16);
	g[2] = z*m->zs + m->zb;
	g[3] = q;
}

/* a vertex, u and v of each texture */
static void
emit(Map *m, float *g, double x, double y, double z, double c[4], double q, double *u, double *v)
{
	double k;
	int i;

	place(m, g, x, y, z, q);
	for(i = 0; i < 4; i++){
		k = c[i];
		if(m->ntex == 0)
			k = calc11(k, m->srgba >> (24-8*i) & 0xFF);
		g[4+i] = k;
	}
	for(i = 0; i < m->ntex; i++){
		g[8+2*i] = u[i]*m->t[i].itw;
		g[9+2*i] = v[i]*m->t[i].ith;
	}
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

/* a clipped vertex to the 28.4 grid, on its edge if it is on one (igfxtri.c) */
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
 * One triangle into g; returns its vertices, 0, 3, or a fan's
 * (igfxtri.c). uv2 are the second texture's u, v, if any.
 */
static int
tri(Map *m, Vertex *v, Point *uv2, u32int *pass, ulong mode, float *g)
{
	vlong x[3], y[3], o;
	double c[3][4], q[3], u[3][2], vv[3][2], lam[3], A, lc[4], lq, lu[2], lv[2], lz;
	Point uv[3];
	Tex *t;
	Pt2 a[Maxclip+2], b[Maxclip+2];
	u32int qmax;
	int i, j, k, n, nt, p, r, front, cull, inside, bu, bv;
	vlong eu, ev;

	o = ((vlong)v[1].xy.x - v[0].xy.x)*((vlong)v[2].xy.y - v[0].xy.y)
		- ((vlong)v[1].xy.y - v[0].xy.y)*((vlong)v[2].xy.x - v[0].xy.x);
	if(o == 0)
		return 0;
	front = (mode&Gcw) ? o > 0 : o < 0;
	cull = mode&Cullmask;
	if((cull == Noback && !front) || (cull == Nofront && front))
		return 0;

	nt = m->prog ? 0 : m->ntex;
	qmax = v[0].q;
	if(v[1].q > qmax)
		qmax = v[1].q;
	if(v[2].q > qmax)
		qmax = v[2].q;
	for(k = 0; k < nt; k++){
		t = &m->t[k];
		for(i = 0; i < 3; i++)
			uv[i] = k == 0 ? v[i].uv : uv2[i];
		bu = uv[0].x >> 16;
		bv = uv[0].y >> 16;
		eu = bu + t->bx;
		ev = bv + t->by;
		if(t->au == Texwrap)
			eu = (eu % t->tw + t->tw) % t->tw;
		if(t->av == Texwrap)
			ev = (ev % t->th + t->th) % t->th;
		for(i = 0; i < 3; i++){
			u[i][k] = eu + ((vlong)uv[i].x - ((vlong)bu<<16)) / 65536.0;
			vv[i][k] = ev + ((vlong)uv[i].y - ((vlong)bv<<16)) / 65536.0;
		}
	}
	inside = 1;
	for(i = 0; i < 3; i++){
		x[i] = v[i].xy.x - 16*(vlong)m->o.x;
		y[i] = v[i].xy.y - 16*(vlong)m->o.y;
		if(x[i] < 16*m->clip.min.x || x[i] > 16*m->clip.max.x
		|| y[i] < 16*m->clip.min.y || y[i] > 16*m->clip.max.y)
			inside = 0;
		for(j = 0; j < 4; j++)
			c[i][j] = v[i].c >> (24-8*j) & 0xFF;
		q[i] = (nt != 0 || m->npass > 0) && qmax != 0 ? (double)v[i].q / qmax : 1;
	}
	if(inside){
		for(i = 0; i < 3; i++)
			if(m->prog){
				place(m, g+i*m->nf, x[i], y[i], v[i].z, q[i]);
				memmove(g+i*m->nf+4, pass+i*4*m->npass, 16*m->npass);
			}else
				emit(m, g+i*m->nf, x[i], y[i], v[i].z, c[i], q[i], u[i], vv[i]);
		return 3;
	}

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
		if(a[j].on != 3 && a[j].on != 6 && a[j].on != 5)
			snap(&a[j], x, y);
	A = o;
	for(j = 0; j < n; j++){
		for(i = 0; i < 3; i++){
			p = (i+1)%3;
			r = (i+2)%3;
			lam[i] = ((double)(x[r] - x[p])*(a[j].y - y[p])
				- (double)(y[r] - y[p])*(a[j].x - x[p])) / A;
		}
		if(m->prog){
			lz = lq = 0;
			for(i = 0; i < 3; i++){
				lz += lam[i]*v[i].z;
				lq += lam[i]*q[i];
			}
			for(i = 0; i < 3; i++)
				lam[i] *= q[i]/lq;
			place(m, g+(3*n+j)*m->nf, a[j].x, a[j].y, lz, lq);
			if(_progbetween((u32int*)g+(3*n+j)*m->nf+4, pass, 4*m->npass, lam) < 0)
				return 0;	/* what it draws is not said (§10.4) */
			continue;
		}
		lz = lq = lu[0] = lu[1] = lv[0] = lv[1] = 0;
		lc[0] = lc[1] = lc[2] = lc[3] = 0;
		for(i = 0; i < 3; i++){
			lz += lam[i]*v[i].z;
			lq += lam[i]*q[i];
			for(k = 0; k < nt; k++){
				lu[k] += lam[i]*q[i]*u[i][k];
				lv[k] += lam[i]*q[i]*vv[i][k];
			}
			for(k = 0; k < 4; k++)
				lc[k] += lam[i]*c[i][k];
		}
		if(m->flat)
			for(k = 0; k < 4; k++)
				lc[k] = c[0][k];
		for(k = 0; k < nt; k++){
			lu[k] /= lq;
			lv[k] /= lq;
		}
		emit(m, g+(3*n+j)*m->nf, a[j].x, a[j].y, lz, lc, lq, lu, lv);
	}
	k = 0;
	for(j = 1; j+1 < n; j++){
		memmove(g+(k++)*m->nf, g+(3*n)*m->nf, m->nf*sizeof(float));
		memmove(g+(k++)*m->nf, g+(3*n+j)*m->nf, m->nf*sizeof(float));
		memmove(g+(k++)*m->nf, g+(3*n+j+1)*m->nf, m->nf*sizeof(float));
	}
	return k;
}

/* what p's triangles read of a texture at sp, by their second u, v if second */
static Rectangle
reach(Memtriparam *p, Point sp, int second)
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
 * The map format for chan; rgba says that the sampler's x y z w hold
 * the texel's G B A R (RGBA32 read as ARGB8888), to be swizzled.
 */
static int
texfmt(ulong chan, int *rgba)
{
	*rgba = 0;
	switch(chan){
	case ARGB32:	/* bytes B G R A */
		return Mapsurf32 | Mtargb8888;
	case XRGB32:
		return Mapsurf32 | Mtxrgb8888;
	case ABGR32:	/* bytes R G B A */
		return Mapsurf32 | Mtabgr8888;
	case XBGR32:
		return Mapsurf32 | Mtxbgr8888;
	case RGBA32:	/* bytes A B G R */
		*rgba = 1;
		return Mapsurf32 | Mtargb8888;
	case GREY8:
		return Mapsurf8 | Mtl8;
	case Z16:
		return Mapsurf16 | Mti16;
	case Z24X8:
	case ZAUTO:
		return Mapsurf32 | Mtxi824;
	}
	return -1;
}

/*
 * s, read at sp as how says over k (reach), as t, from s itself or
 * from mip, which has it in several sizes (mip.c); 0, or why the
 * sampler can't read it so. It has no clipr: the whole of s must be
 * inside it, or, on an axis where s repeats, all of k.
 */
static char*
texture(Tex *t, Memimage *s, Memmips *mip, Point sp, ulong how, Rectangle k)
{
	Memimage *i;
	int repl;

	i = s;
	t->lod = 0;
	if(mip != nil){
		i = mip->i;
		t->lod = mip->n;
	}

	repl = (s->flags&Frepl) != 0;
	t->au = how&Gclampu ? Texclampedge : repl ? Texwrap : Texclampborder;
	t->av = how&Gclampv ? Texclampedge : repl ? Texwrap : Texclampborder;
	if(t->au != Texwrap){
		k.min.x = s->r.min.x;
		k.max.x = s->r.max.x;
	}
	if(t->av != Texwrap){
		k.min.y = s->r.min.y;
		k.max.y = s->r.max.y;
	}
	if(!rectinrect(k, s->clipr))
		return "src";
	if((t->fmt = texfmt(i->chan, &t->rgba)) < 0)
		return "src";
	t->tw = Dx(s->r);
	t->th = Dy(s->r);
	t->pitch = i->width*sizeof(ulong);
	if(t->tw > Maxside || t->th > Maxside || t->pitch > Maxpitch)
		return "size";
	t->itw = 1.0/t->tw;
	t->ith = 1.0/t->th;
	t->bx = sp.x - s->r.min.x;
	t->by = sp.y - s->r.min.y;
	t->smooth = (how&Gsmooth) != 0;
	t->depth = (s->flags&Fbuf) != 0;
	return nil;
}

typedef struct Call Call;
struct Call
{
	Map	m;
	ulong	rtga, zga;
	int	xo;		/* the target's first pixel, past rtga */
	int	rtpitch, rtw, rth;
	Dqent	*e;		/* the vertices are the queue's from here */
	int	proj;		/* q varies: u·q, v·q, q to texldp */
	int	gouraud;
	int	op;
	ulong	mode;
	int	alphatest;	/* the discard rule, as the alpha test */
	Stencil	*stencil;	/* the test of z's, or nil */
	int	opaque;
	Zcopy	*z;
	Gmap	*gm[3+Maxsrc];	/* the target's, the depth's, the stage's, the textures' */
	u32int	*code;		/* a program's constants and shader (progcode) */
	int	ncode;
	int	direct[Maxpass];	/* 1+the source a passed-on value is only read by tex of, scaled in pack; else 0 */
	Rectangle	dr;	/* the drawing rectangle, from the origin */
	int	yuv;	/* a 'V', of these maps: y, u, v and the table */
	int	smooth;	/* a 'V''s samples */
	struct {
		ulong	ga;
		int	w, h, pitch;
	} s[4];
	float	k[4][4];	/* its constants: what R G B take of y, u, v and 1 */
};

/* an instruction of the pixel shader: three dwords */
static u32int*
pins(u32int *k, u32int a0, u32int a1, u32int a2)
{
	k[0] = a0;
	k[1] = a1;
	k[2] = a2;
	return k+3;
}

/* a source operand's swizzle, x y z w each a channel 0-3 */
#define	SW(x, y, z, w)	((x)<<12 | (y)<<8 | (z)<<4 | (w))
enum {
	Swid	= SW(0, 1, 2, 3),
	Swrgba	= SW(3, 0, 1, 2),	/* RGBA32 read as ARGB8888 */
	Swgrey	= SW(0, 0, 0, 0),
	Swy	= SW(1, 1, 1, 1),
};

/* the colour so far, r4, plus sample s's value times constant k */
static u32int*
pmad(u32int *b, int op, int s, int k)
{
	return pins(b, op | Rr<<19 | 4<<14 | Chall | Rr<<7 | s<<2,
		Swgrey<<16 | Rc<<13 | k<<8 | 0<<4 | 1<<0,
		2<<28 | 3<<24 | (op == Amad ? Rr<<21 | 4<<16 | Swid : 0));
}

/*
 * The program for a 'V'. Smooth, t0 is the place in the luma plane
 * and t1 in the chroma planes. Nearest, a place between two texels
 * must take the one memdraw does, which is finer than t0 is, so t0
 * and t1 are the pixel's column and row in a table of the texels
 * memdraw's code picks: x the luma's, y the chroma's.
 *
 *	texld r0, t0, s3	nearest only: the column's texel
 *	texld r1, t1, s3	the row's
 *	mov r2.x, r0.y
 *	mov r2.y, r1.y
 *	mov r0.y, r1.x
 *	texld r4, r0, s0	y (or at t0)
 *	texld r5, r2, s1	u (or at t1)
 *	texld r6, r2, s2	v
 *	mul r4, r4.x, c0
 *	mad r4, r5.x, c1, r4
 *	mad r4, r6.x, c2, r4
 *	add_sat oC, r4, c3
 */
static int
mkyuvprogram(u32int *b, Call *c)
{
	u32int *k, y, uv;
	int i, n;

	k = b+1;
	for(i = 0; i < 2; i++)
		k = pins(k, Ddcl | Rt<<19 | i<<14 | Chxy, 0, 0);
	n = c->smooth ? 3 : 4;
	for(i = 0; i < n; i++)
		k = pins(k, Ddcl | 0<<22 | Rs<<19 | i<<14, 0, 0);
	y = Rt<<24 | 0<<17;
	uv = Rt<<24 | 1<<17;
	if(!c->smooth){
		k = pins(k, Ttexld | Rr<<19 | 0<<14 | 3, y, 0);
		k = pins(k, Ttexld | Rr<<19 | 1<<14 | 3, uv, 0);
		k = pins(k, Amov | Rr<<19 | 2<<14 | Chx | Rr<<7 | 0<<2, Swy<<16, 0);
		k = pins(k, Amov | Rr<<19 | 2<<14 | Chy | Rr<<7 | 1<<2, Swy<<16, 0);
		k = pins(k, Amov | Rr<<19 | 0<<14 | Chy | Rr<<7 | 1<<2, Swgrey<<16, 0);
		y = Rr<<24 | 0<<17;
		uv = Rr<<24 | 2<<17;
	}
	k = pins(k, Ttexld | Rr<<19 | 4<<14 | 0, y, 0);
	k = pins(k, Ttexld | Rr<<19 | 5<<14 | 1, uv, 0);
	k = pins(k, Ttexld | Rr<<19 | 6<<14 | 2, uv, 0);
	k = pmad(k, Amul, 4, 0);
	k = pmad(k, Amad, 5, 1);
	k = pmad(k, Amad, 6, 2);
	k = pins(k, Aadd | Asat | Roc<<19 | 0<<14 | Chall | Rr<<7 | 4<<2,
		Swid<<16 | Rc<<13 | 3<<8 | 0<<4 | 1<<0,
		2<<28 | 3<<24);
	n = k - (b+1);
	b[0] = S3dprogram | (n - 1);
	return 1 + n;
}

/* a 'V''s maps, samplers, constants and program */
static int
mkyuvstate(u32int *b, Call *c)
{
	int i, j, k, n;

	n = c->smooth ? 3 : 4;
	i = 0;
	b[i++] = S3dmap | 3*n;
	b[i++] = (1<<n) - 1;
	for(j = 0; j < n; j++){
		b[i++] = c->s[j].ga;
		b[i++] = (c->s[j].h-1)<<21 | (c->s[j].w-1)<<10
			| (j < 3 ? Mapsurf8 | Mtl8 : Mapsurf32 | Mtgr1616);
		b[i++] = (c->s[j].pitch/4 - 1)<<21;
	}
	b[i++] = S3dsampler | 3*n;
	b[i++] = (1<<n) - 1;
	for(j = 0; j < n; j++){
		b[i++] = 0<<20 | c->smooth<<17 | c->smooth<<14;
		b[i++] = Texclampedge<<12 | Texclampedge<<9 | Ss3normalized | j<<1;
		b[i++] = 0;
	}
	b[i++] = S3dconst | 4*4;
	b[i++] = 0xF;
	for(j = 0; j < 4; j++)
		for(k = 0; k < 4; k++)
			b[i++] = fu(c->k[j][k]);
	return i + mkyuvprogram(b+i, c);
}

/*
 * The program (Mesa's i915_reg.h): A0 opcode, destination type and
 * number, write mask, source 0 type and number; A1 source 0's swizzle
 * (bits 31:16, a nibble a channel), source 1's type, number and x y;
 * A2 source 1's z w, source 2. T0 texld: destination, sampler; T1 the
 * address register. D0 a declaration: type, number, channels.
 *
 *	dcl t0.xy (or .xyzw)	the texture coordinate
 *	dcl t1.xy		the second's, if there are two
 *	dcl t8			the colour
 *	dcl s0 2d
 *	dcl s1 2d
 *	texld(p) r0, t0, s0
 *	texld(p) r1, t1, s1
 *	mul r0, r0, r1
 *	mul oC, r0, t8		(or mov oC, t8)
 */
static int
mkprogram(u32int *b, Call *c)
{
	u32int *k, sw[2];
	Tex *t;
	int i, n, nt;

	k = b+1;
	nt = c->m.ntex;
	for(i = 0; i < nt; i++)
		k = pins(k, Ddcl | Rt<<19 | i<<14 | (c->proj ? Chxyzw : Chxy), 0, 0);
	k = pins(k, Ddcl | Rt<<19 | Tdiffuse<<14 | Chxyzw, 0, 0);
	for(i = 0; i < nt; i++)
		k = pins(k, Ddcl | 0<<22 | Rs<<19 | i<<14, 0, 0);
	for(i = 0; i < nt; i++){
		t = &c->m.t[i];
		sw[i] = t->grey ? Swgrey : t->rgba ? Swrgba : Swid;
		k = pins(k, (c->proj ? Ttexldp : Ttexld) | Rr<<19 | i<<14 | i, Rt<<24 | i<<17, 0);
	}
	if(nt == 2){
		k = pins(k, Amul | Rr<<19 | 0<<14 | Chall | Rr<<7 | 0<<2,
			sw[0]<<16 | Rr<<13 | 1<<8 | sw[1]>>8,
			(sw[1]&0xFF)<<24);
		sw[0] = Swid;
	}
	if(nt != 0)
		k = pins(k, Amul | Roc<<19 | 0<<14 | Chall | Rr<<7 | 0<<2,
			sw[0]<<16 | Rt<<13 | Tdiffuse<<8 | 0<<4 | 1<<0,
			2<<28 | 3<<24);
	else
		k = pins(k, Amov | Roc<<19 | 0<<14 | Chall | Rt<<7 | Tdiffuse<<2,
			Swid<<16, 0);
	n = k - (b+1);
	b[0] = S3dprogram | (n - 1);
	return 1 + n;
}

/*
 * The shader of a program's pixel part (drawprog(6)): the engine takes
 * instructions on four numbers as the format has them, so each is one
 * here, or few. Its own temporaries are r0 on, and the one after them
 * is Pc.tmp; t0 on are the passed-on values; u0 and u1 are used at once.
 *
 * The engine runs a shader in phases: all of a phase's samples, then
 * its arithmetic. A sample at a place that its phase worked out starts
 * the next, and so does kil. There are few phases, instructions and
 * registers: memdraw draws what needs more.
 */
enum {
	Maxalu	= 64,
	Maxsample	= 32,
	Maxphase	= 4,
	Maxtemp	= 16,
	Maxkonst	= 32,
	Maxcode	= 2 + 4*Maxkonst + 1 + 3*(Maxpass + Maxsrc + Maxalu + Maxsample),
};

/* an operand: its swizzle is SW's, with 8 in a nibble to negate */
typedef struct Pa Pa;
struct Pa
{
	int	type;
	int	nr;
	u32int	sw;
};

typedef struct Pc Pc;
struct Pc
{
	Memprog	*p;
	u32int	k[3*(Maxalu + Maxsample)];
	int	n;
	int	nalu, nsample, phase;
	int	tmp;
	int	when[Maxtemp];	/* the phase each temporary was last written in */
	int	konst[Maxkonst];	/* what is in each constant: the args, the constants, the sources */
	int	nkonst;
	int	*direct;	/* Call's */
	int	fail;
};

static u32int*
pcroom(Pc *c, int *n, int max)
{
	if(++*n > max){
		c->fail = 1;
		c->n = 0;
	}
	c->n += 3;
	return c->k + c->n - 3;
}

static Pa
pa(int type, int nr, u32int sw)
{
	Pa a;

	a.type = type;
	a.nr = nr;
	a.sw = sw;
	return a;
}

static Pa
konst(Pc *c, int what, u32int sw)
{
	int i;

	for(i = 0; i < c->nkonst; i++)
		if(c->konst[i] == what)
			break;
	if(i == Maxkonst){
		c->fail = 1;
		i = 0;
	}else if(i == c->nkonst)
		c->konst[c->nkonst++] = what;
	return pa(Rc, i, sw);
}

/* an instruction reads one constant: others go through u0 and u1 */
static void
arith(Pc *c, u32int op, int type, int nr, int mask, Pa *a, int n)
{
	Pa s[3], *k;
	int i, u;

	memset(s, 0, sizeof s);
	k = nil;
	u = 0;
	for(i = 0; i < n; i++){
		s[i] = a[i];
		if(a[i].type != Rc)
			continue;
		if(k == nil || k->nr == a[i].nr){
			k = &a[i];
			continue;
		}
		arith(c, Amov, Ru, u, 0xF, &a[i], 1);
		s[i] = pa(Ru, u++, Swid);
	}
	if(type == Roc)
		op |= Asat;
	if(type == Rr)
		c->when[nr] = c->phase;
	pins(pcroom(c, &c->nalu, Maxalu), op | type<<19 | nr<<14 | mask<<10 | s[0].type<<7 | s[0].nr<<2,
		s[0].sw<<16 | s[1].type<<13 | s[1].nr<<8 | s[1].sw>>8,
		(s[1].sw&0xFF)<<24 | s[2].type<<21 | s[2].nr<<16 | s[2].sw);
}

static void
sample(Pc *c, u32int op, int type, int nr, int s, Pa a)
{
	if(a.type == Rr && c->when[a.nr] == c->phase && ++c->phase == Maxphase)
		c->fail = 1;
	if(type == Rr)
		c->when[nr] = c->phase;
	pins(pcroom(c, &c->nsample, Maxsample), op | type<<19 | nr<<14 | s, a.type<<24 | a.nr<<17, 0);
}

static Pa
progarg(Pc *c, u32int w, int reads)
{
	Memprog *p;
	Pa a;
	u32int sw;
	int k, na;

	sw = 0;
	for(k = 0; k < 4; k++)
		sw = sw<<4 | SORDER(w, reads == 1 ? 0 : k) | (w & Oneg);
	p = c->p;
	na = p->narg/4;
	switch(SFILE(w)){
	case Rtemp:
		a = pa(Rr, REG(w), sw);
		break;
	case Rin:
		a = pa(Rt, REG(w), sw);
		break;
	case Rarg:
		a = konst(c, REG(w), sw);
		break;
	default:
		a = konst(c, na + REG(w), sw);
		break;
	}
	return a;
}

static void
progins(Pc *c, Tex *t, u32int *w)
{
	static u32int ops[Nopcode] = {
	[Omov]	Amov,
	[Oadd]	Aadd,
	[Omul]	Amul,
	[Omad]	Amad,
	[Odp3]	Adp3,
	[Odp4]	Adp4,
	[Omin]	Amin,
	[Omax]	Amax,
	[Ocmp]	Acmp,
	[Oflr]	Aflr,
	[Ofrc]	Afrc,
	[Orcp]	Arcp,
	[Orsq]	Arsq,
	[Olg2]	Alog,
	[Oex2]	Aexp,
	[Otex]	Ttexld,
	[Otxl]	Ttexld,
	[Okil]	Ttexkill,
	};
	Pa a[3], b;
	u32int sw;
	int i, op, type, nr, mask;

	op = OP(w[0]);
	if(ops[op] == 0){	/* ddx, ddy */
		c->fail = 1;
		return;
	}
	type = DFILE(w[0]) == Rout ? Roc : Rr;
	nr = REG(w[0]);
	mask = DMASK(w[0]);
	for(i = 0; i < _opinfo[op].nsrc; i++)
		a[i] = progarg(c, w[1+i], _opinfo[op].reads);
	switch(op){
	case Okil:
		if(a[0].type == Rc || a[0].sw != Swid){
			arith(c, Amov, Rr, c->tmp, 0xF, a, 1);
			a[0] = pa(Rr, c->tmp, Swid);
		}
		sample(c, Ttexkill, Ru, 0, 0, a[0]);
		break;
	case Otex:
	case Otxl:
		t += w[2];
		sw = t->depth ? SW(0, 4, 4, 5) : t->rgba ? Swrgba : Swid;	/* 4 is 0, 5 is 1 */
		if(op == Otex && SFILE(w[1]) == Rin && c->direct[REG(w[1])]){
			/* scaled in pack: a read that starts no phase */
			b = pa(Rt, REG(w[1]), Swid);
			goto Sample;
		}
		/* from the source's corner, in its sizes: progkonst's */
		if(op == Otxl && t->lod > 0)	/* the chip only has a bias */
			c->fail = 1;
		a[1] = konst(c, c->p->narg/4 + c->p->n[Hconst] + w[2], SW(2, 3, 3, 3));
		if(t->bx != 0 || t->by != 0){
			arith(c, Aadd, Rr, c->tmp, 3, a, 2);
			a[0] = pa(Rr, c->tmp, Swid);
		}
		a[1].sw = SW(0, 1, 1, 1);
		arith(c, Amul, Rr, c->tmp, 3, a, 2);
		b = pa(Rr, c->tmp, Swid);
	Sample:
		if(sw == Swid && mask == 0xF && type == Rr)
			sample(c, Ttexld, type, nr, w[2], b);
		else{
			sample(c, Ttexld, Ru, 0, w[2], b);
			b = pa(Ru, 0, sw);
			arith(c, Amov, type, nr, mask, &b, 1);
		}
		break;
	case Ocmp:
		b = a[1];
		a[1] = a[2];
		a[2] = b;
		/* fall through */
	default:
		arith(c, ops[op], type, nr, mask, a, _opinfo[op].nsrc);
	}
}

/* constant what of p's as the shader takes them */
static void
progkonst(u32int *k, Memtriparam *p, Tex *t, int what)
{
	Memprog *m;
	int na;

	m = p->code;
	na = m->narg/4;
	if(what < na)
		memmove(k, p->arg + 4*what, 16);
	else if(what < na + m->n[Hconst])
		memmove(k, m->konst + 4*(what-na), 16);
	else{
		t += what - (na + m->n[Hconst]);
		k[0] = fu(t->itw);
		k[1] = fu(t->ith);
		k[2] = fu(t->bx);
		k[3] = fu(t->by);
	}
}

/*
 * Which passed-on values the pixel part m reads only as tex's
 * coordinate, x and y as they are, of one source: direct[i] is 1 plus
 * that source, else 0. pack scales those to the source's size, so
 * the shader samples them without arithmetic first, and on this chip
 * such a read starts no phase.
 */
static void
directpass(Memprog *m, int *direct)
{
	u32int *w, a;
	int i, j, op, r, bad[Maxpass];

	memset(bad, 0, sizeof bad);
	memset(direct, 0, Maxpass*sizeof direct[0]);
	for(i = 0; i < m->npix; i++){
		w = m->ins[1] + i*Pins;
		op = OP(w[0]);
		for(j = 0; j < _opinfo[op].nsrc; j++){
			a = w[1+j];
			if(SFILE(a) != Rin || (r = REG(a)) >= Maxpass)
				continue;
			if(op != Otex || j != 0 || a & (Oneg|Orel)
			|| SORDER(a, 0) != 0 || SORDER(a, 1) != 1
			|| direct[r] != 0 && direct[r] != 1+w[2])
				bad[r] = 1;
			else
				direct[r] = 1+w[2];
		}
	}
	for(i = 0; i < Maxpass; i++)
		if(bad[i])
			direct[i] = 0;
}

/* the constants and the shader of p->code, its sources t, at b; their length, or 0 */
static int
progcode(u32int *b, Memtriparam *p, Tex *t, int *direct)
{
	static Pc c;
	Memprog *m;
	u32int *k;
	int i;

	m = p->code;
	memset(&c, 0, sizeof c);
	c.p = m;
	c.direct = direct;
	directpass(m, direct);
	c.tmp = m->ntemp[1];
	if(c.tmp >= Maxtemp)
		return 0;
	for(i = 0; i < nelem(c.when); i++)
		c.when[i] = -1;
	for(i = 0; i < m->npix && !c.fail; i++)
		progins(&c, t, m->ins[1] + i*Pins);
	if(c.fail)
		return 0;
	k = b;
	if(c.nkonst > 0){
		*k++ = S3dconst | 4*c.nkonst;
		*k++ = ~0U >> Maxkonst-c.nkonst;
		for(i = 0; i < c.nkonst; i++, k += 4)
			progkonst(k, p, t, c.konst[i]);
	}
	*k++ = S3dprogram | 3*(m->npass + m->nsrc) + c.n - 1;
	for(i = 0; i < m->npass; i++)
		k = pins(k, Ddcl | Rt<<19 | i<<14 | Chxyzw, 0, 0);
	for(i = 0; i < m->nsrc; i++)
		k = pins(k, Ddcl | 0<<22 | Rs<<19 | i<<14, 0, 0);
	memmove(k, c.k, c.n*sizeof(u32int));
	return k + c.n - b;
}

/* dwords a vertex in the batch: x y z, colour, and u v, or u·q v·q 0 q, of each texture; or x y z w, colour, a program's */
static int
vwidth(Call *c)
{
	if(c->m.prog)
		return 5 + 4*c->m.npass;
	return 4 + c->m.ntex*(c->proj ? 4 : 2);
}

static u32int
cbyte(float f)
{
	if(f <= 0)
		return 0;
	if(f >= 255)
		return 255;
	return f + 0.5;
}

static u32int
packc(float *g)
{
	return cbyte(g[7])<<24 | cbyte(g[4])<<16 | cbyte(g[5])<<8 | cbyte(g[6]);
}

/* passed-on u, v at g in t's sizes, from its corner, as progins' tex has them */
static void
scalepass(u32int *p, float *g, Tex *t)
{
	p[0] = fu((g[0] + t->bx)*t->itw);
	p[1] = fu((g[1] + t->by)*t->ith);
}

/* the vertices in the batch at b */
static int
pack(u32int *b, Call *c, float *g, int n)
{
	int i, j;
	u32int *p;

	p = b;
	for(i = 0; i < n && c->m.prog; i++, g += c->m.nf){
		memmove(p, g, 16);
		p[4] = 0;
		memmove(p+5, g+4, 16*c->m.npass);
		for(j = 0; j < c->m.npass; j++)
			if(c->direct[j])
				scalepass(p+5+4*j, g+4+4*j, &c->m.t[c->direct[j]-1]);
		p += 5 + 4*c->m.npass;
	}
	for(; i < n; i++, g += Vfloats){
		*p++ = fu(g[0]);
		*p++ = fu(g[1]);
		*p++ = fu(g[2]);
		*p++ = packc(g);
		for(j = 0; j < c->m.ntex; j++){
			if(!c->proj){
				*p++ = fu(g[8+2*j]);
				*p++ = fu(g[9+2*j]);
				continue;
			}
			*p++ = fu(g[8+2*j]*g[3]);
			*p++ = fu(g[9+2*j]*g[3]);
			*p++ = 0;
			*p++ = fu(g[3]);
		}
	}
	return p - b;
}

/* the same for n of the queue's draws, two triangles each */
static int
packq(u32int *b, Call *c, Dqent *e, int n)
{
	u32int *p, col;
	float x, y, u, v;
	int j, k, w, h;
	static int corner[6] = { 0, 1, 2, 2, 1, 3 };

	p = b;
	col = 0xFFU<<24 | dq.srgba>>8 & 0xFFFFFF;
	for(; n > 0; n--, e++){
		w = Dx(e->r);
		h = Dy(e->r);
		x = e->r.min.x - c->m.o.x;
		y = e->r.min.y - c->m.o.y;
		u = e->mp.x - dq.mask.r.min.x;
		v = e->mp.y - dq.mask.r.min.y;
		for(j = 0; j < 6; j++){
			k = corner[j];
			*p++ = fu(x + (k & 1)*w);
			*p++ = fu(y + (k>>1)*h);
			*p++ = 0;
			*p++ = col;
			*p++ = fu((u + (k & 1)*w)*c->m.t[0].itw);
			*p++ = fu((v + (k>>1)*h)*c->m.t[0].ith);
		}
	}
	return p - b;
}

/* one side's test and what comes of it, as S5 has them from bit 4 */
static u32int
side(Stencilside *t)
{
	return "\1\2\3\4\5\6\7\0"[t->func]<<9 | t->fail<<6 | t->zfail<<3 | t->pass;
}

/* S5's part of the stencil st; the chip takes what is clockwise as the front */
static u32int
frontstencil(Stencil *st, ulong mode)
{
	return st->ref<<16 | side(mode & Gcw ? &st->front : &st->back)<<4 | S5write | S5test;
}

/* and the state for the other side, and both sides' masks */
static int
backstencil(u32int *b, Stencil *st, ulong mode)
{
	u32int masks;

	masks = 1<<17 | 1<<16 | st->rmask<<8 | st->wmask;
	b[0] = CMD3D | 0x0d<<24 | 1<<23 | 0xc<<18 | masks;	/* as S3dmodes4 */
	b[1] = CMD3D | 0x08<<24 | 1<<23 | st->ref<<15
		| 1<<14 | side(mode & Gcw ? &st->back : &st->front)<<2 | 1<<1 | 1<<0;	/* on */
	b[2] = CMD3D | 0x09<<24 | masks;
	return 3;
}

/* the batch drawing the n vertices g, or n of the queue's draws; its length */
static int
mkbatch(Call *c, float *g, int n)
{
	u32int *b, s6;
	int i, nt, vw, zf;
	Tex *t;

	b = gpage(Batch);
	i = 0;
	/* the CPU wrote the images: drop what the sampler holds of them */
	b[i++] = MIflush | MIreadflush;
	b[i++] = S3daa;
	b[i++] = S3dfltdiffuse;
	b[i++] = 0;
	b[i++] = S3dfltspec;
	b[i++] = 0;
	b[i++] = S3dfltz;
	b[i++] = 0;
	b[i++] = S3dcsb;
	b[i++] = S3draster;
	b[i++] = S3dsubrectoff;
	b[i++] = S3dloadindirect;
	b[i++] = 0;
	b[i++] = S3diab;
	b[i++] = S3dscissoroff;
	b[i++] = S3dstipple;
	b[i++] = 0;
	if(c->stencil != nil)
		i += backstencil(b+i, c->stencil, c->mode);
	else{
		b[i++] = S3dmodes4;
		b[i++] = S3dbackstencil;
	}

	b[i++] = S3dbufinfo;
	b[i++] = Bufcolor | c->rtpitch;
	b[i++] = c->rtga;
	if(c->z != nil){
		b[i++] = S3dbufinfo;
		b[i++] = Bufdepth | c->z->pitch;
		b[i++] = c->zga;
	}
	b[i++] = S3ddstvars;
	/*
	 * Mesa's: the destination origin biased by half a pixel (in
	 * sixteenths), for pixel centres at .5; OpenGL's texture defaults.
	 */
	b[i++] = 8<<20 | 8<<16 | 1<<28 | Colorargb8888
		| (c->z != nil && c->z->bpp == 2 ? Depth16 : Depth24);
	b[i++] = S3ddrawrect;
	b[i++] = 0;
	b[i++] = c->dr.min.y<<16 | (c->dr.min.x + c->xo);
	b[i++] = (c->dr.max.y-1)<<16 | (c->dr.max.x-1 + c->xo);
	b[i++] = 0<<16 | c->xo;		/* the origin */

	vw = vwidth(c);
	b[i++] = S3dlis | 1<<5 | 1<<6 | 1<<7 | 1<<8 | 1<<9 | 1<<10 | (6-1);	/* S1-S6 */
	b[i++] = vw<<24 | vw<<16;		/* S1: vertex width and pitch, dwords */
	/* S2: a nibble for each texture's coordinates, 2D or 4D; F for none */
	if(c->m.prog)
		b[i++] = c->m.npass == Maxpass ? 0x22222222 : ~0U<<4*c->m.npass | 0x22222222 & (1<<4*c->m.npass)-1;
	else
		b[i++] = ~0U<<4*c->m.ntex | (c->proj ? 0x22 & (1<<4*c->m.ntex)-1 : 0);
	b[i++] = 0;				/* S3: no wrap-shortest, perspective on */
	b[i++] = S4pointwidth1 | S4linewidth1 | S4cullnone | (c->m.prog ? S4vfmtxyzw : S4vfmtxyz) | S4vfmtcolor
		| (c->gouraud ? 0 : S4flatcolor);
	b[i++] = c->stencil != nil ? frontstencil(c->stencil, c->mode) : 0;	/* S5: all channels written; no fog, dither */
	s6 = 2<<0;		/* tristrip provoking vertex as Mesa */
	if(c->op != D)
		s6 |= S6colorwrite;
	switch(c->op){
	case SoverD:
		if(!c->opaque)
			s6 |= S6blend | 0<<12 | Factone<<8 | Factinvsrcalpha<<4;	/* add: one, 1 - source alpha */
		break;
	case DinS:
		s6 |= S6blend | 0<<12 | Factzero<<8 | Factsrcalpha<<4;	/* D·αs */
		break;
	case DoutS:
		s6 |= S6blend | 0<<12 | Factzero<<8 | Factinvsrcalpha<<4;	/* D·(1 − αs) */
		break;
	case SmulD:
		s6 |= S6blend | 0<<12 | Factdstcolor<<8 | Factinvsrcalpha<<4;	/* S·D + D·(1 − αs) */
		break;
	}
	if(c->z != nil){
		/* Zless 1, Zequal 2, Zgreater 4 to the compare functions */
		zf = "\1\2\3\4\5\6\7\0"[c->mode & Zfuncmask];
		s6 |= S6depthtest | zf<<16;
		if(c->mode & Zwrite)
			s6 |= S6depthwrite;
	}
	if(c->alphatest)
		s6 |= S6alphatest | Cmpgreater<<28 | 0<<20;
	b[i++] = s6;

	if(c->yuv)
		i += mkyuvstate(b+i, c);
	else if((nt = c->m.ntex) != 0){
		b[i++] = S3dmap | 3*nt;
		b[i++] = (1<<nt) - 1;
		for(t = c->m.t; t < c->m.t+nt; t++){
			b[i++] = t->ga;
			b[i++] = (t->th-1)<<21 | (t->tw-1)<<10 | t->fmt;
			b[i++] = (t->pitch/4 - 1)<<21 | t->lod*4<<9;	/* max LOD, U4.2 */
		}
		b[i++] = S3dsampler | 3*nt;
		b[i++] = (1<<nt) - 1;
		for(t = c->m.t; t < c->m.t+nt; t++){
			b[i++] = (t->lod != 0)<<20	/* mip filter: 1 the nearest level, 0 none */
				| t->smooth<<17		/* mag filter: 1 linear, 0 nearest */
				| t->smooth<<14;	/* min filter */
			b[i++] = t->au<<12 | t->av<<9 | Ss3normalized | (t - c->m.t)<<1;
			b[i++] = 0;		/* border colour: transparent black (§5.3) */
		}
	}
	if(c->m.prog){
		memmove(b+i, c->code, c->ncode*sizeof(u32int));
		i += c->ncode;
	}else if(!c->yuv)
		i += mkprogram(b+i, c);

	b[i] = S3dprim | Primtrilist;
	if(c->e != nil)
		vw = packq(b+i+1, c, c->e, n);
	else
		vw = pack(b+i+1, c, g, n);
	b[i] |= vw - 1;
	i += 1 + vw;
	b[i++] = MIflush;
	b[i++] = MIbbend;
	if(i & 1)
		b[i++] = MInoop;
	if(i*4 > Slotsz)
		panic("i915: batch too long");
	return i;
}

/* the blitter copies r of 32-bit pixels from sga to dga, as numbered by the ring */
static u32int
bltcopy(ulong dga, int dpitch, ulong sga, int spitch, Rectangle r)
{
	u32int cmd[8];

	cmd[0] = 2<<29 | 0x53<<22 | 3<<20 | 6;	/* XY_SRC_COPY_BLT, all 4 channels */
	cmd[1] = 3<<24 | 0xCC<<16 | dpitch;	/* 32 bit, SRCCOPY */
	cmd[2] = r.min.y<<16 | r.min.x;
	cmd[3] = r.max.y<<16 | r.max.x;
	cmd[4] = dga;
	cmd[5] = r.min.y<<16 | r.min.x;
	cmd[6] = spitch;
	cmd[7] = sga;
	return ringput(cmd, nelem(cmd));
}

/*
 * The graphics address of n bytes the engine draws on in place of a
 * target it can't (Rtpitch), kept for the next; ~0 if none. The ring
 * runs in turn, so a call may use it while the last one's copy back
 * is yet to be done.
 */
static ulong
stagemap(ulong n)
{
	if(n > ig.ghi - ig.glo)
		return ~0;
	if(n > ig.nstage){
		if(ig.stage != nil){
			if(gpuidle() < 0)
				return ~0;
			gdrop(&ig.stagem);
			free(ig.stage);
			ig.nstage = 0;
		}
		n = ROUND(n, BY2PG);
		if((ig.stage = mallocalign(n, BY2PG, 0, 0)) == nil)
			return ~0;
		ig.nstage = n;
	}
	return gaddr(&ig.stagem, ig.stage, ig.nstage);
}

/* the queue's draws i to n by memdraw, when the GPU does not */
static void
dqmemdraw(int i, int n)
{
	dq.replay = 1;
	for(; i < n; i++)
		memimagedraw(&dq.dst, dq.e[i].r, &dq.src, dq.src.r.min,
			&dq.mask, dq.e[i].mp, SoverD);
	dq.replay = 0;
}

/*
 * The queued draws, as one batch or as many as they fill: two
 * triangles each, textured with the mask, whose value the shader
 * multiplies the colour by. The colour is opaque, so the alpha is the
 * mask's value, and the blender rounds colour·mask + dst·(1 - mask).
 */
static void
dqflush(void)
{
	static Call c;
	Tex *t;
	Memimage *dst, *mask;
	Hw *hd, *hm;
	uintptr a;
	int i, k, n;

	n = dq.n;
	if(n == 0)
		return;
	dq.n = 0;	/* a memsync from here on does not come back */
	if(ig.init <= 0){
		dqmemdraw(0, n);
		return;
	}
	ig.call++;
	dst = &dq.dst;
	mask = &dq.mask;
	memset(&c, 0, sizeof c);
	c.op = SoverD;
	c.m.ntex = 1;
	t = &c.m.t[0];
	t->au = t->av = Texclampborder;
	t->grey = 1;
	c.m.flat = 1;
	c.m.o = dst->r.min;
	t->tw = Dx(mask->r);
	t->th = Dy(mask->r);
	t->itw = 1.0/t->tw;
	t->ith = 1.0/t->th;
	t->fmt = Mapsurf8 | Mtl8;
	t->pitch = mask->width*sizeof(ulong);
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	c.rtpitch = dst->width*sizeof(ulong);
	a = (uintptr)byteaddr(dst, dst->r.min);
	c.xo = (a & (Rtalign-1))/4;
	c.dr = rectsubpt(dq.bbox, c.m.o);
	if(!rectclip(&c.dr, Rect(0, 0, c.rtw, c.rth)))
		return;
	if((hd = gethw(dst->data)) == nil || (hm = gethw(mask->data)) == nil
	|| (c.rtga = gaddr(&hd->rt, (uchar*)(a - c.xo*4),
		(ulong)(c.rth-1)*c.rtpitch + (c.xo + c.rtw)*4)) == ~0
	|| (t->ga = gaddr(&hm->tex, byteaddr(mask, mask->r.min),
		(ulong)(t->th-1)*t->pitch + t->tw)) == ~0
	|| (t->ga & (Texalign-1)) != 0){
		dqmemdraw(0, n);
		return;
	}
	if(hd->rt != nil)
		gpuuses(hd, dst, dq.bbox);
	if(hm->tex != nil)
		gpuuses(hm, mask, mask->r);
	for(i = 0; i < n; i += k){
		k = n - i;
		if(k > Maxglyph)
			k = Maxglyph;
		if(waitseq(ig.slotseq[ig.slot]) < 0)
			break;
		c.e = dq.e + i;
		mkbatch(&c, nil, k);
		if(run() < 0)
			break;
		gpu2dcalls++;
	}
	if(hd->rt != nil)
		hd->rt->seq = ig.seq;
	if(hm->tex != nil)
		hm->tex->seq = ig.seq;
	if(i > 0){
		hd->seq = ig.seq;
		hd->disc = 0;
		hm->seq = ig.seq;
		if(hd->rt != nil)
			gpudrew(hd, dst, dq.bbox);
		if(ishwimage(dst))
			ig.scrseq = ig.seq;
	}
	if(i < n)
		dqmemdraw(i, n);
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

/* where the GPU has zb's copy z, with what memdraw drew in it; ~0 if it can't */
static ulong
zuse(Memimage *zb, Zcopy *z)
{
	ulong ga;

	ga = gaddr(&z->m, z->t, z->size);
	if(ga != ~0 && z->state == Zcpu){
		if(hwwait(zb->data->hw) < 0)
			return ~0;
		zupload(zb, z);
		z->state = Zsame;
	}
	return ga;
}

/*
 * p's triangles into p->dst, clipped to r; the depth of dst pixel q
 * is at q+zoff in p->zbuf. 0 leaves the call to memdraw.
 */
static int
i915tri(Memtriparam *p, Rectangle r, Point zoff)
{
	static u32int code[Maxcode];
	static Call c;
	Memimage *dst, *zb, *src, *im[Maxsrc];	/* im: the sources, or all their levels */
	Memmips *mm;
	Tex *t;
	Zcopy *z, *sz;
	Hw *hd, *hs[Maxsrc];
	char *why;
	float *g;
	ulong ga, sga, dga;
	uintptr a;
	int i, j, n, k, plain, stage, spitch, dpitch, done;
	Rectangle sr, rd[Maxsrc];
	Memtrisrc *more;

	dst = p->dst;
	zb = p->zbuf;
	if(dq.n != 0)
		dqflush();
	sga = dga = 0;
	spitch = dpitch = 0;
	sr = ZR;
	src = p->src;
	if(p->code != nil && (p->code->nsrc > Maxsrc || p->code->npass > Maxpass)
	|| p->code == nil && p->prog != 0 && p->prog != Pmul)
		return gpuleft("program");
	switch(p->op){
	case S:
	case SoverD:
		break;
	case D:			/* for its depth and stencil alone */
		if(zb == nil)
			return 1;
		break;
	case DinS:
	case DoutS:
	case SmulD:
		/* blends of the target only; memdraw's depth writes under them are left to it */
		if(p->mode & Zwrite)
			return gpuleft("depth");
		break;
	default:
		return gpuleft("drawop");
	}
	if(dst->flags&Fbuf || p->code == nil && src->flags&Fbuf || zb != nil && !(zb->flags&Fbuf))
		return gpuleft("dst");
	if(dst->chan != XRGB32 && dst->chan != ARGB32
	|| !memapart(dst->data))
		return gpuleft("dst");
	if(!rectclip(&r, p->r))
		return 1;
	memset(&c, 0, sizeof c);
	c.op = p->op;
	c.mode = p->mode;

	/* the source: a plain colour, or textures the sampler can read (§5.3) */
	plain = p->code == nil && p->prog == 0 && (src->flags & (Frepl|Fsimple)) == (Frepl|Fsimple);
	c.m.ntex = p->code != nil ? p->code->nsrc : 1+p->nmore;
	for(i = 0; i < c.m.ntex; i++){
		more = i > 0 ? &p->more[i-1] : nil;
		im[i] = i == 0 ? src : more->i;
		if(im[i]->data == dst->data || isfloatchan(im[i]->chan) || p->code == nil && im[i]->flags&Fbuf)
			return gpuleft("dst");
		if(p->code != nil)
			rd[i] = Rect(-Far, -Far, Far, Far);
		else
			rd[i] = reach(p, i == 0 ? p->sp : more->sp, i);
		why = texture(&c.m.t[i], im[i], i == 0 ? p->mip : more->mip,
			p->code != nil ? ZP : i == 0 ? p->sp : more->sp, i == 0 ? p->mode : more->how, rd[i]);
		if(why != nil && !plain)
			return gpuleft(why);
	}
	if(p->code != nil){
		c.code = code;
		if((c.ncode = progcode(code, p, c.m.t, c.direct)) == 0)
			return gpuleft("program");
		c.m.prog = 1;
		c.m.npass = p->code->npass;
	}
	if(plain){
		if(!rectinrect(rd[0], src->clipr))
			return gpuleft("src");
		if(zof(src->data) != nil)
			memsync(src, src->r, Mread);
		c.m.srgba = _imgtorgba(src, _pixelbits(src, src->r.min));
		if(c.m.srgba == 0 && p->op == SoverD)
			return 1;
		c.m.ntex = 0;
	}

	for(i = 0; i < c.m.ntex; i++)
		if((mm = i == 0 ? p->mip : p->more[i-1].mip) != nil){
			im[i] = mm->i;
			rd[i] = im[i]->r;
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
	c.rtpitch = dst->width*sizeof(ulong);
	a = (uintptr)byteaddr(dst, c.m.o);
	c.xo = (a & (Rtalign-1))/4;
	if(c.rtw <= 0 || c.rth <= 0 || c.rtw + c.xo > Maxside || c.rth > Maxside
	|| c.rtpitch > Maxpitch || c.rtpitch & 3)
		return gpuleft("size");
	c.dr = rectsubpt(r, c.m.o);
	if(!rectclip(&c.dr, Rect(0, 0, c.rtw, c.rth)))
		return 1;
	c.m.clip = insetrect(c.dr, -Margin);
	c.z = z;
	if(z != nil && z->stencil)
		c.stencil = p->stencil;

	/* the discard rule (§4) under SoverD, where depth is written */
	if(p->code == nil && p->op == SoverD && z != nil && (p->mode & Zwrite || c.stencil != nil)){
		k = discards(im[0], p->v, p->n, plain, c.m.srgba);
		if(c.m.ntex == 2 && (i = discards(im[1], nil, 0, 0, 0)) > k)
			k = i;
		if(k == Kadd)
			return gpuleft("depth");
		for(i = 0; i < c.m.ntex; i++)
			if(_memtripast(p, i))
				k = Kkill;
		c.alphatest = k == Kkill;
	}

	/* the pages: the target's rows, the texture's, the depth copy */
	if((hd = gethw(dst->data)) == nil)
		return 0;
	ga = gaddr(&hd->rt, (uchar*)(a - c.xo*4), (ulong)(c.rth-1)*c.rtpitch + (c.xo + c.rtw)*4);
	if(ga == ~0)
		return 0;
	c.gm[0] = hd->rt;
	c.rtga = ga;
	if(hd->rt != nil)
		gpuuses(hd, dst, rectaddpt(c.dr, c.m.o));
	for(i = 0; i < c.m.ntex; i++){
		t = &c.m.t[i];
		if((hs[i] = gethw(im[i]->data)) == nil)
			return 0;
		if(t->depth){
			if((sz = getz(im[i])) == nil || (ga = zuse(im[i], sz)) == ~0)
				return 0;
			t->pitch = sz->pitch;
			t->ga = ga + sz->xo*sz->bpp;
			if(t->ga & (Texalign-1))
				return 0;
			c.gm[3+i] = sz->m;
			continue;
		}
		ga = gaddr(&hs[i]->tex, byteaddr(im[i], im[i]->r.min),
			(ulong)(Dy(im[i]->r)-1)*t->pitch + (Dx(im[i]->r)*im[i]->depth+7)/8);
		if(ga == ~0)
			return 0;
		c.gm[3+i] = hs[i]->tex;
		if(ga & (Texalign-1))
			return 0;
		if(hs[i]->tex != nil)
			gpuuses(hs[i], im[i], t->au == Texclampborder && t->av == Texclampborder ? rd[i] : im[i]->r);
		t->ga = ga;
	}
	if(z != nil){
		if(z->xo != c.xo){
			/* the target moved along its row: lay the copy out again */
			if(z->state == Zgpu){
				if(hwwait(zb->data->hw) < 0)
					return 0;
				zdownload(zb, z);
			}
			z->state = Zcpu;
			z->xo = c.xo;
		}
		if((c.zga = zuse(zb, z)) == ~0)
			return 0;
		c.gm[1] = z->m;
	}

	/*
	 * A target whose rows are not on Rtpitch: the engine draws on a
	 * copy of its rows made by the blitter, copied back after.
	 */
	stage = 0;
	if(c.rtpitch & (Rtpitch-1)){
		spitch = ((c.xo + c.rtw)*4 + Rtalign-1) & ~(Rtalign-1);
		if(spitch > Maxpitch || (sga = stagemap((ulong)spitch*c.rth)) == ~0)
			return 0;
		c.gm[2] = ig.stagem;
		sr = rectaddpt(c.dr, Pt(c.xo, 0));
		if(bltcopy(sga, spitch, c.rtga, c.rtpitch, sr) == 0)
			return 0;
		dga = c.rtga;
		dpitch = c.rtpitch;
		c.rtga = sga;
		c.rtpitch = spitch;
		stage = 1;
	}

	/* the vertices, clipped where they leave the guard band */
	c.m.nf = c.m.prog ? 4 + 4*c.m.npass : Vfloats;
	i = (p->n/3)*3*(Maxclip-2)*c.m.nf;
	if(ig.ngv < i){
		g = malloc((i + 3*Maxclip*c.m.nf)*sizeof(float));
		if(g == nil)
			return 0;
		free(ig.gv);
		ig.gv = g;
		ig.ngv = i;
	}
	c.gouraud = 0;
	for(i = 0; i+3 <= p->n; i += 3)
		if(p->v[i].c != p->v[i+1].c || p->v[i].c != p->v[i+2].c){
			c.gouraud = 1;
			break;
		}
	c.m.flat = !c.gouraud;
	c.proj = 0;
	if(c.m.ntex != 0 && !c.m.prog)
		for(i = 1; i < p->n; i++)
			if(p->v[i].q != p->v[0].q){
				c.proj = 1;
				break;
			}
	c.opaque = plain && (c.m.srgba & 0xFF) == 0xFF;
	for(i = 0; c.opaque && i < p->n; i++)
		if((p->v[i].c & 0xFF) != 0xFF)
			c.opaque = 0;
	/*
	 * Depth with the biased mapping (arith/t420 §3.2): for Z16,
	 * (z·2⁻¹⁶ − ½)/(2¹⁶ − 1), so that the hardware's rounding of
	 * f·(2¹⁶ − 1) is z>>16, memdraw's truncation; Z24 alike.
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
		n += tri(&c.m, &p->v[i], p->uv2 != nil ? &p->uv2[i] : nil,
			c.m.prog ? p->pass + i*4*c.m.npass : nil, p->mode, ig.gv + n*c.m.nf);

	for(i = 0; i < n; i += k){
		k = n - i;
		if(k > (Slotsz-Statesz)/4/vwidth(&c))
			k = (Slotsz-Statesz)/4/vwidth(&c)/3*3;
		if(waitseq(ig.slotseq[ig.slot]) < 0)
			break;
		mkbatch(&c, ig.gv + i*c.m.nf, k);
		if(run() < 0)
			break;
	}
	/*
	 * A staged target is copied back only when all was drawn: dst
	 * is as it was if not, and memdraw draws it all.
	 */
	done = i;
	if(stage && (i < n || n > 0 && bltcopy(dga, dpitch, sga, spitch, sr) == 0))
		done = 0;
	/* the mappings are in use until the call's last batch is done */
	for(k = 0; k < nelem(c.gm); k++)
		if(c.gm[k] != nil)
			c.gm[k]->seq = ig.seq;
	hd->seq = ig.seq;	/* drawn on, or read by the blitter */
	if(done > 0){
		if(hd->rt != nil)
			gpudrew(hd, dst, rectaddpt(c.dr, c.m.o));
		hd->disc = 0;
		if(ishwimage(dst))
			ig.scrseq = ig.seq;
	}
	if(i > 0){
		for(j = 0; j < c.m.ntex; j++)
			hs[j]->seq = ig.seq;
		if(z != nil)
			((Hw*)zb->data->hw)->seq = ig.seq;
	}
	if(stage && done == 0 && n > 0)
		return 0;
	if(i < n)
		return i == 0 ? 0 : 1;
	if(z != nil && (p->mode & Zwrite || c.stencil != nil) && n > 0)
		z->state = Zgpu;
	return 1;
}

/* where on one axis of a plane of n texels a corner lies: dst's d, in 0 to 1 */
static double
yuvplace(int d, int rmin, int rmax, int smin, int smax, int org, int ln, int n)
{
	double p;

	p = (smin + ((double)smax - smin)*(d - rmin)/((double)rmax - rmin))*(1.0/65536) - org;
	if(n != ln)
		p *= 0.5;
	return p/n;
}

/* the table's texel for one column or row: the middles of the planes' */
static u32int
yuvtexel(Memyuvtap *luma, Memyuvtap *chroma, int ln, int cn)
{
	return (u32int)((luma->i + 0.5)*65535/ln + 0.5)
		| (u32int)((chroma->i + 0.5)*65535/cn + 0.5)<<16;
}

/*
 * gpuyuv: the part r of a video picture, as two triangles shaded by
 * mkyuvprogram.
 */
static int
i915yuv(Memyuvparam *par, Rectangle r)
{
	static Call c;
	Memimage *dst, *im[3];
	Memyuvmatrix *m;
	Memyuvtap *t;
	Hw *hd, *h[3];
	Rectangle sr, *y;
	Point p;
	float g[6*Vfloats], *v;
	u32int *tab;
	ulong ga, dga;
	uintptr a;
	int i, k, nx, ny, w, dpitch;

	ig.call++;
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
	c.m.ntex = 2;		/* its vertices have two u, v */
	c.op = S;
	c.smooth = (par->flags & Ysmooth) != 0;
	c.m.o = dst->r.min;
	c.rtw = Dx(dst->r);
	c.rth = Dy(dst->r);
	c.rtpitch = dst->width*sizeof(ulong);
	a = (uintptr)byteaddr(dst, dst->r.min);
	c.xo = (a & (Rtalign-1))/4;
	if(c.rtw + c.xo > Maxside || c.rth > Maxside || c.rtpitch > Maxpitch)
		return gpuleft("size");
	c.dr = rectsubpt(r, c.m.o);

	im[0] = par->y;
	im[1] = par->u;
	im[2] = par->v;
	for(i = 0; i < 3; i++){
		w = Dx(im[i]->r);
		k = Dy(im[i]->r);
		c.s[i].pitch = im[i]->width*sizeof(ulong);
		if(w > Maxside || k > Maxside || c.s[i].pitch > Maxpitch
		|| (h[i] = gethw(im[i]->data)) == nil)
			return 0;
		ga = gaddr(&h[i]->tex, byteaddr(im[i], im[i]->r.min), (ulong)(k-1)*c.s[i].pitch + w);
		if(ga == ~0 || (ga & (Texalign-1)) != 0)
			return 0;
		c.s[i].ga = ga;
		c.s[i].w = w;
		c.s[i].h = k;
	}
	if((hd = gethw(dst->data)) == nil)
		return 0;
	c.rtga = gaddr(&hd->rt, (uchar*)(a - c.xo*4), (ulong)(c.rth-1)*c.rtpitch + (c.xo + c.rtw)*4);
	if(c.rtga == ~0)
		return 0;

	/* rows the engine can't draw on (Rtpitch): on others, copied after */
	dga = 0;
	dpitch = c.rtpitch;
	sr = rectaddpt(c.dr, Pt(c.xo, 0));
	if(dpitch & (Rtpitch-1)){
		dga = c.rtga;
		c.rtpitch = ((c.xo + c.rtw)*4 + Rtalign-1) & ~(Rtalign-1);
		if(c.rtpitch > Maxpitch || (c.rtga = stagemap((ulong)c.rtpitch*c.rth)) == ~0)
			return 0;
	}

	/* the matrix, for samples of 0 to 1 */
	m = _memyuvmatrix(par->flags);
	for(i = 0; i < 3; i++)
		c.k[0][i] = m->y*(1.0/(1<<Yuvcbits));
	c.k[1][1] = m->gu*(1.0/(1<<Yuvcbits));
	c.k[1][2] = m->bu*(1.0/(1<<Yuvcbits));
	c.k[2][0] = m->rv*(1.0/(1<<Yuvcbits));
	c.k[2][1] = m->gv*(1.0/(1<<Yuvcbits));
	for(i = 0; i < 3; i++)
		c.k[3][i] = -(c.k[0][i]*m->y0 + (c.k[1][i] + c.k[2][i])*128)/255;
	c.k[3][3] = 1;

	if(waitseq(ig.slotseq[ig.slot]) < 0)
		return 0;
	w = nx > ny ? nx : ny;		/* the table's */
	if(!c.smooth){
		if((t = malloc(2*w*sizeof *t)) == nil)
			return 0;
		c.s[3].ga = Batch + Yuvtab;
		c.s[3].w = w;
		c.s[3].h = 2;
		c.s[3].pitch = w*4;
		tab = gpage(c.s[3].ga);
		_memyuvtaps(par, 0, r.min.x, nx, t, t+nx);
		for(i = 0; i < nx; i++)
			tab[i] = yuvtexel(&t[i], &t[nx+i], c.s[0].w, c.s[1].w);
		_memyuvtaps(par, 1, r.min.y, ny, t, t+ny);
		for(i = 0; i < ny; i++)
			tab[w+i] = yuvtexel(&t[i], &t[ny+i], c.s[0].h, c.s[1].h);
		free(t);
	}

	y = &par->y->r;
	memset(g, 0, sizeof g);
	for(i = 0; i < 6; i++){
		k = "\0\1\2\2\1\3"[i];
		p.x = k & 1 ? r.max.x : r.min.x;
		p.y = k & 2 ? r.max.y : r.min.y;
		v = g + i*Vfloats;
		v[0] = p.x - c.m.o.x;
		v[1] = p.y - c.m.o.y;
		v[3] = 1;
		if(c.smooth)
			for(k = 0; k < 2; k++){
				v[8+2*k] = yuvplace(p.x, par->r.min.x, par->r.max.x,
					par->sr.min.x, par->sr.max.x, y->min.x, c.s[0].w, c.s[k].w);
				v[9+2*k] = yuvplace(p.y, par->r.min.y, par->r.max.y,
					par->sr.min.y, par->sr.max.y, y->min.y, c.s[0].h, c.s[k].h);
			}
		else{
			v[8] = (double)(p.x - r.min.x)/w;
			v[9] = 0.25;
			v[10] = (double)(p.y - r.min.y)/w;
			v[11] = 0.75;
		}
	}

	if(hd->rt != nil)
		gpuuses(hd, dst, r);
	for(i = 0; i < 3; i++)
		if(h[i]->tex != nil)
			gpuuses(h[i], im[i], im[i]->r);
	mkbatch(&c, g, 6);
	k = run();
	if(k >= 0 && dga != 0 && bltcopy(dga, dpitch, c.rtga, c.rtpitch, sr) == 0)
		k = -1;
	if(dga != 0 && ig.stagem != nil)
		ig.stagem->seq = ig.seq;
	if(hd->rt != nil)
		hd->rt->seq = ig.seq;
	hd->seq = ig.seq;
	for(i = 0; i < 3; i++){
		if(h[i]->tex != nil)
			h[i]->tex->seq = ig.seq;
		h[i]->seq = ig.seq;
	}
	if(k < 0)
		return 0;
	if(hd->rt != nil)
		gpudrew(hd, dst, r);
	hd->disc = 0;
	if(ishwimage(dst))
		ig.scrseq = ig.seq;
	return 1;
}

static int (*othertri)(Memtriparam*, Rectangle, Point);
static int (*otheryuv)(Memyuvparam*, Rectangle);

/* gpuyuv: another GPU's, if this one is not here */
static int
i915yuvgo(Memyuvparam *par, Rectangle r)
{
	if(!may2d())
		return 0;
	if(on()){
		gpuleft("memory");
		return i915yuv(par, r);
	}
	return otheryuv != nil ? otheryuv(par, r) : 0;
}

/* gpudraw until the first 'd' worth starting the engine for */
static int
i915first(Memdrawparam *par)
{
	if(!may2d())
		return 0;
	if(par->op != SoverD || par->dst->depth != 32
	|| (par->state & Fullmask) == Fullmask
		&& ((par->state & Simplesrc) != 0 || (par->src->flags & Falpha) == 0)
	|| (par->state & Fullmask) != Fullmask
		&& (par->mask == nil || par->mask->chan != GREY8))
		return 0;
	if(on())
		return i915draw(par);
	return otherdraw != nil ? otherdraw(par) : 0;
}

static int
i915go(Memtriparam *p, Rectangle r, Point zoff)
{
	Hw *h;

	if(!hwaccel)	/* echo hwaccel off >/dev/vgactl */
		return 0;
	if(ig.init == 0)
		on();
	if(ig.init < 0)
		return othertri != nil ? othertri(p, r, zoff) : 0;
	ig.call++;
	if((h = gethw(p->dst->data)) != nil)
		h->tri = 1;
	gpuleft("memory");	/* unless it says otherwise */
	return i915tri(p, r, zoff);
}

extern int	(*i915drawinit)(VGAscr*);

/* after igfxtri in the configuration: another GPU's 'T', if not this one */
void
i915trilink(void)
{
	i915drawinit = i915draw2d;
	othertri = gputri;
	gputri = i915go;
	otherdraw = gpudraw;
	gpudraw = i915first;
	otheryuv = gpuyuv;
	gpuyuv = i915yuvgo;
}
