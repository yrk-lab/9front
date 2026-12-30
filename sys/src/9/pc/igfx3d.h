/*
 * igfxtri.c, and what each generation has of its own: igfx6.c and
 * igfx9.c.
 */

enum {
	/* render command streamer */
	Rtail	= 0x2030/4,
	Rhead	= 0x2034/4,
	Rstart	= 0x2038/4,
	Rctl	= 0x203c/4,
	Acthd	= 0x2074/4,
	Ipehr	= 0x2068/4,
	Eir	= 0x20b0/4,
	Gttflush	= 0x101008/4,	/* GFX_FLSH_CNTL: GTT TLB flush */
	Gdrst	= 0x941C/4,	/* bit 1 resets the render engine */
	Instdone	= 0x206c/4,	/* the render engine's units that are idle */
	Instdone1	= 0x207c/4,
	Instps	= 0x2070/4,
	Maxreset	= 3,	/* resets close together, then off */
	Resetgap	= 60,	/* seconds after which a reset is forgotten */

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

	Spush	= 0x800,	/* what a program's shader takes from registers set before, from State */
	Skern	= 0xC00,	/* the pixel shader, 64-aligned, if it is no program's */
	Longprog	= 2048,	/* pixel instructions, from which on */
	Maxwork	= 1<<30,	/* a call draws so many instructions times pixels at once */
	Maxpush	= 256,		/* words */
	Maxsrc	= 16,		/* a call's textures, as many as there are samplers */
	Maxpass	= 15,		/* a program's passed-on values, in fours */

	/*
	 * A program whose vertex part the GPU runs reads the vertices
	 * where the client has them, and its shader and what that takes
	 * are where they would go: from Vbuf the shader, the uniforms,
	 * the args' surface and all the args.
	 */
	Vkernsz	= 0x8000,
	Vpush	= 0x8000,
	Vsurf	= 0x8800,	/* Gen9's */
	Vargs	= 0x9000,
	Svbind	= 0x180,	/* and from State its binding table, Gen9's too */
	Svp	= 0x1C0,	/* and the viewport: */
	Vmid	= 2048,		/* the pixels from -Vscale to Vscale around it; Maxrt is within */
	Vscale	= 4096,
	Maxvuni	= 64,		/* fours of numbers */
	Maxvfield	= 16,
	Maxvpass	= 12,	/* as many as one message takes */
	Maxvpitch	= 2048,

	Vfloats	= 12,		/* x y z w, r g b a, u v, the second u v; or Map.nf */
	Vmem	= Slotsz-0x20000,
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
	R32G32B32A32F	= 0x000,
	R16G16B16A16F	= 0x084,
	B8G8R8A8	= 0x0C0,
	R8G8B8A8	= 0x0C7,
	B8G8R8X8	= 0x0E9,
	R8G8B8X8	= 0x0EB,
	L8	= 0x146,
	R16	= 0x10A,	/* depths: 16 bits, or 24 below 8 more; the rest 0, 0, 1 */
	R24X8	= 0x0D9,
	R32G32F	= 0x085,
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

/* the GPU's copy of a depth buffer, or of a colour target */
typedef struct Zcopy Zcopy;
struct Zcopy
{
	uchar	*t;	/* Y-tiled */
	ulong	size;
	int	pitch;	/* bytes, a multiple of 128 */
	int	bpp;	/* bytes a pixel: 2 Z16, 4 the others */
	int	stencil;	/* a Z24S8: the stencil is each word's top byte, or */
	uchar	*s;	/* in a part of its own at the end of t, W-tiled (Gen9), */
	int	spitch;	/* bytes, two rows interleaved: 128 a tile */
	Gmap	*m;	/* t's pages in the GTT */
	Rectangle	r;	/* the Memimage's */
	int	zero, width;
	ulong	chan;
	int	state;
	int	ncpu;	/* a colour target's: times the CPU wanted it back */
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
	Zcopy	*c;	/* a colour target's */
	int	untiled;	/* the CPU wants it too often for a copy */
	u32int	seq;	/* the last batch that drew on or with the image */
	u32int	drawn;	/* the last that drew on it */
	uchar	disc;	/* discards' look at the texels, plus 1; 0 not looked */
	Rectangle	discr;	/* of this rectangle of them */
};

typedef struct Igen Igen;
typedef struct Op Op;
typedef struct Mtex Mtex;
typedef struct Map Map;
typedef struct Call Call;
typedef struct Csrc Csrc;
typedef struct Kern Kern;
typedef struct Vkern Vkern;

/* the pixel shader's instructions, as Gen6 and Gen9 number them (igfx6.c) */
enum {
	Ofmov	= 0x01,
	Ofmul	= 0x41,
	Ofadd	= 0x40,
	Ofsel	= 0x02,
	Sat	= 1<<31,	/* dw0: saturate the result to [0, 1] */
	Cge	= 4<<24,	/* dw0: conditional modifier ge; sel.ge is max */
	Cl	= 5<<24,	/* l; sel.l is min */
	Pflag	= 1<<16,	/* dw0: only where the flag is set, */
	Pinv	= 1<<20,	/* or is not */
	Align16	= 1<<8,	/* dw0: vectors of four, their parts in any order */
	Ofsend	= 0x31,
	Ofsendc	= 0x32,	/* waits for the threads before it on the same pixels */
	Ofpln	= 0x5a,
	Ofnot	= 0x04,
	Ofand	= 0x05,
	Ofor	= 0x06,
	Ofcmp	= 0x10,	/* the conditional modifier's outcome, to the flag */
	Ofmath	= 0x38,	/* which function, where that would be */
	Offrc	= 0x43,
	Ofrndd	= 0x45,
	Ofdp4	= 0x54,	/* of vectors of four, the sum to each part */
	Ofdp3	= 0x56,
	Ofnop	= 0x7e,

	Farf	= 0,
	Fgrf	= 1,
	Fmrf	= 2,
	Fimm	= 3,
	Fnone	= 4,	/* an unused src1: encoded as ARF, type 0 */

	Tud	= 0,
	Td	= 1,
	Tuw	= 2,
	Tf	= 7,

	Rscalar	= 0,		/* <0;1,0> */
	Rvec8	= 0x8D,		/* <8;8,1> */
	Rtwice	= 0x44,		/* <2;2,0>: every other one, twice */

	Sfsampler	= 2,
	Sfrender	= 5,
	Sfurb	= 6,
};

struct Op
{
	int	file, type, nr, sub, region, neg;
};

/* a source's place in the texture unit */
struct Mtex
{
	int	wrapu, wrapv;	/* replicated, and not clamped */
	int	nearest;
	int	mixed;		/* of the planes read by its u, v, some are nearest, some not */
	int	bx, by;		/* sp - src->r.min */
	int	tw, th;
	double	itw, ith;	/* 1/tw, 1/th */
};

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
	int	prog;		/* a program's pixel part draws it */
	int	npass;		/* its passed-on values, in fours */
	int	nf;		/* floats in a vertex */
};

/* a texture, as the sampler of the same number reads it */
struct Csrc
{
	ulong	ga;
	int	fmt, w, h, pitch;
	int	how;		/* Gsmooth, Gclampu, Gclampv */
	int	wrapu, wrapv;
	int	lod;		/* its levels past the first (Gmip) */
	int	tiled;		/* Y major: a depth buffer, or a colour target's copy */
};

/* the shader of a program's pixel part (igfxprog.c) */
struct Kern
{
	u32int	*w;	/* the words of the constants and instructions it is of */
	int	nw;
	int	npass, nsrc, narg, nkonst;
	ulong	swap;	/* the sources whose bytes come the other way round, by bits */
	Progscalar	*s;
	u32int	*k;	/* pages of its own, */
	Gmap	*m;	/* where the GPU reads it */
	int	n;	/* words of k */
	int	wide;	/* takes 16 pixels, not 8 */
	int	kil;
	int	setup;	/* the register the vertices' values start at */
	ulong	used;
};

/* and of its vertex part (igfxvert.c) */
struct Vkern
{
	u32int	*w;	/* the words of the fields and instructions it is of */
	int	nf, nw, npass;
	int	nfield;	/* fields fetched, at least 1 */
	u32int	elem[2*Maxvfield];	/* them as vertex elements */
	u32int	*k;
	int	n;	/* words of k */
	int	rel;	/* reads args by computed numbers */
	int	nuni;
	struct {
		int	file, reg;	/* an arg or a constant; the first two are vertpush's own */
	}	uni[Maxvuni];
	ulong	used;
};

struct Call
{
	Map	m;
	ulong	rtga, zga;
	int	rtpitch, rtw, rth, rtfmt, rttiled;
	int	sw[4];
	int	gouraud;
	int	op;
	ulong	mode;
	int	zdiscard;	/* the discard rule in the shader, as depth */
	int	opaque;		/* every fragment's alpha 1: SoverD is S */
	Zcopy	*z;
	Stencil	*stencil;	/* the test of z's, or nil */
	Gmap	*gm[5+Maxsrc];	/* the mappings it uses */
	Rectangle	dr;	/* the drawing rectangle, from the origin */
	int	zonly;	/* depth and stencil alone: no shader and no colour (Drawop D) */
	int	ns;
	Csrc	s[Maxsrc];
	int	yuv;	/* a 'V': s are y, u, v and the table */
	int	prog;	/* a built-in program's */
	ulong	kga;	/* the pixel shader */
	Kern	*kern;	/* a program's, and what it takes: */
	u32int	push[Maxpush];
	Vkern	*vert;	/* its vertex part's, if the GPU runs that, on: */
	u32int	vpush[4*Maxvuni];
	ulong	vga, nv;	/* the vertices, how many, */
	int	vsize;		/* bytes each */
	ulong	iga, ibytes;	/* the indices, or 0 */
	ulong	base, first;	/* as in Memprogtris */
	u32int	*args;		/* all of them, if vert->rel */
	int	narg;
	double	zs, zb;		/* m's, for depths of 0 to 1 */
	int	sw2[4];		/* sw of Pmul's second source */
	double	mat[3][4];	/* what each channel takes of y, u, v and 1, for 0..1 */
	double	su, sv;		/* Pyuv: u, v of the planes u and v by those of y */
};

/* a generation: its registers, commands and shader instructions */
struct Igen
{
	int	gen;	/* 6 or 9 */
	int	mhz10;	/* the timestamp's clock, in 0.1 MHz */
	int	nring;	/* dwords submit puts on the ring, even */
	int	(*wake)(void);	/* the engine and the GTT found, awake: 0, or -1 */
	void	(*setgtt)(ulong, uvlong);	/* an entry: cached, valid */
	void	(*sethws)(void);	/* the status page is at Hws */
	void	(*tlbinval)(void);
	int	(*reset)(void);
	void	(*submit)(u32int*);	/* the slot's batch, then a flush that stores ig.seq */
	u32int*	(*inst)(u32int*, int, int, int, Op, Op, Op);
	u32int*	(*sample)(u32int*, int, int, int, int, int);
	u32int*	(*rtwrite)(u32int*, int, int, int);
	u32int*	(*pull)(u32int*, int, int);	/* the args numbered in a register, to one */
	u32int*	(*vwrite)(u32int*, int);	/* a vertex thread's results, and its end */
	void	(*setstate)(Call*);
	int	(*mkbatch)(Call*, int);
};

struct Igfx {
	Igen	*gen;
	Pcidev	*pci;
	int	init;	/* 1 ready, -1 off, 0 to start */
	int	resets;	/* after a batch did not finish, each within Resetgap of the last */
	int	maxthreads;	/* the pixel shader's on this part */
	int	tilecolour;	/* colour targets are better tiled */
	int	maxverts;	/* the vertex shader's */
	int	whole;	/* the call being made draws on all of its rectangle (rectdraw) */
	uvlong	lastreset;	/* when the last was, in fastticks */
	VGAscr	*scr;
	u32int	*mmio;
	u32int	*gtt;
	ulong	ngtt;	/* entries */
	uvlong	apbase;	/* the aperture's physical address */
	int	swizzle;
	uchar	*fixed;	/* kernel memory at Gbase */
	u32int	seq;	/* the last batch's */
	int	tail;	/* the ring's, in dwords */
	int	slot;	/* the slot the next batch goes in */
	int	pend[Nslot];	/* the slot's batch not yet in busy */
	uvlong	busy;	/* timestamp ticks the batches took */
	u32int	slotseq[Nslot];	/* the batch last in each */
	Gmap	*ghead, *gtail;	/* the oldest mapping, the newest */
	ulong	glo, ghi, gnext;	/* their space, and where the next goes */
	ulong	vid;	/* the video engine's space; 0 none */
	float	*gv;	/* vertices of one call, before batching */
	int	ngv;
};
extern struct Igfx ig;

#define	gpage(ga)	((void*)(ig.fixed + ((ga) - Gbase)))
#define	Batch	(Gbase + ig.slot*Slotsz + 0x2000)
#define	State	(Gbase + ig.slot*Slotsz + 0x10000)
#define	Vbuf	(Gbase + ig.slot*Slotsz + 0x20000)

/* igfxtri.c */
u32int	fu(float);
Op	igop(int, int, int, int);
u32int*	iginst(u32int*, int, int, int, Op, Op, Op);
u32int*	pln(u32int*, int, Op, int, int, int);

#define	grf(nr, sub, region)	igop(Fgrf, nr, sub, region)
#define	mrf(nr)	igop(Fmrf, nr, 0, 0)
#define	none	igop(Fnone, 0, 0, 0)
#define	imm	igop(Fimm, 0, 0, 0)	/* a float; dw3 set after */

void	mkkernel(u32int*, Call*);
int	blendfactors(Call*, int*, int*);
void	mkyuvkernel(u32int*, double[3][4]);
int	gpuidle(void);

/* igfxvert.c */
Vkern*	vertkern(Memprog*);
void	vertpush(Vkern*, Memprog*, u32int*, double, double, u32int*);
void	vertstate(Call*);
u32int*	threadhead(u32int*, int);
u32int*	argno(u32int*, int, int);
int	cullmode(Call*);

/* igfxprog.c */
void	nomask(u32int*);
Kern*	progkern(Memprog*, ulong);
void	gunmap(Gmap**);

extern Igen igfx6, igfx9;
