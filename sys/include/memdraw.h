#pragma	src	"/sys/src/libmemdraw"
#pragma	lib	"libmemdraw.a"

typedef struct	Memimage Memimage;
typedef struct	Memdata Memdata;
typedef struct	Memsubfont Memsubfont;
typedef struct	Memlayer Memlayer;
typedef struct	Memcmap Memcmap;
typedef struct	Memdrawparam	Memdrawparam;
typedef struct	Memtriparam	Memtriparam;
typedef struct	Memtrisrc	Memtrisrc;
typedef struct	Memmips	Memmips;
typedef struct	Memprog	Memprog;
typedef struct	Memprogtris	Memprogtris;
typedef struct	Memyuvparam	Memyuvparam;
typedef struct	Memyuvtap	Memyuvtap;
typedef struct	Memyuvmatrix	Memyuvmatrix;

#pragma incomplete Memlayer

/*
 * Memdata is allocated from main pool, but .data from the image pool.
 * Memdata is allocated separately to permit patching its pointer after
 * compaction when windows share the image data.
 * The first word of data is a back pointer to the Memdata, to find
 * The word to patch.
 */

struct Memdata
{
	ulong	*base;	/* allocated data pointer */
	uchar	*bdata;	/* pointer to first byte of actual data; word-aligned */
	int		ref;		/* number of Memimages using this data */
	void*	imref;
	int		allocd;	/* is this malloc'd? */
	void*	hw;	/* a back end's copy of the pixels (memsync) */
	Memdata	*next;	/* while a back end keeps it (memkeep) */
	ulong	seq;	/* the back end's number for its last use */
	int	apart;	/* allocated with nothing else near the pixels (memapart) */
	Memmips	*mips;	/* smaller copies of the pixels, if ever wanted */
	int	newest;	/* who changed the pixels last (memgpudrew) */
};

enum {
	Frepl		= 1<<0,	/* is replicated */
	Fsimple	= 1<<1,	/* is 1x1 */
	Fgrey	= 1<<2,	/* is grey */
	Falpha	= 1<<3,	/* has explicit alpha */
	Fcmap	= 1<<4,	/* has cmap channel */
	Fbytes	= 1<<5,	/* has only 8-bit channels */
	Fbuf	= 1<<6,	/* is a buffer (depth), refused by draw */
	Fcomp	= 1<<7,	/* as a mask, red, green and blue are each one's own alpha */
};

struct Memimage
{
	Rectangle	r;		/* rectangle in data area, local coords */
	Rectangle	clipr;		/* clipping region */
	int		depth;	/* number of bits of storage per pixel */
	int		nchan;	/* number of channels */
	ulong	chan;	/* channel descriptions */
	Memcmap	*cmap;

	Memdata	*data;	/* pointer to data; shared by windows in this image */
	int		zero;		/* data->bdata+zero==&byte containing (0,0) */
	ulong	width;	/* width in words of a single scan line */
	Memlayer	*layer;	/* nil if not a layer*/
	ulong	flags;

	int		shift[NChan];
	int		mask[NChan];
	int		nbits[NChan];
};

struct Memcmap
{
	uchar	cmap2rgb[3*256];
	uchar	rgb2cmap[16*16*16];
};

/*
 * Subfonts
 *
 * given char c, Subfont *f, Fontchar *i, and Point p, one says
 *	i = f->info+c;
 *	draw(b, Rect(p.x+i->left, p.y+i->top,
 *		p.x+i->left+((i+1)->x-i->x), p.y+i->bottom),
 *		color, f->bits, Pt(i->x, i->top));
 *	p.x += i->width;
 * to draw characters in the specified color (itself a Memimage) in Memimage b.
 */

struct	Memsubfont
{
	char		*name;
	short	n;		/* number of chars in font */
	uchar	height;		/* height of bitmap */
	char	ascent;		/* top of bitmap to baseline */
	Rune	min;		/* rune offset for first glyph in subfont */
	Fontchar *info;		/* n+1 character descriptors */
	Memimage	*bits;		/* of font */
};

/*
 * Encapsulated parameters and information for sub-draw routines.
 */
enum {
	Simplesrc=1<<0,
	Simplemask=1<<1,
	Replsrc=1<<2,
	Replmask=1<<3,
	Fullmask=1<<4,
};
struct	Memdrawparam
{
	Memimage *dst;
	Rectangle	r;
	Memimage *src;
	Rectangle sr;
	Memimage *mask;
	Rectangle mr;
	int op;

	ulong state;
	ulong mval;	/* if Simplemask, the mask pixel in mask format */
	ulong mrgba;	/* mval in rgba */
	ulong sval;	/* if Simplesrc, the source pixel in src format */
	ulong srgba;	/* sval in rgba */
	ulong sdval;	/* sval in dst format */
};

/*
 * Memimage management
 */

extern Memimage*	allocmemimage(Rectangle, ulong);
extern Memimage*	allocmemimaged(Rectangle, ulong, Memdata*);
extern Memimage*	readmemimage(int);
extern Memimage*	creadmemimage(int);
extern int	writememimage(int, Memimage*);
extern void	freememimage(Memimage*);
extern int		loadmemimage(Memimage*, Rectangle, uchar*, int);
extern int		cloadmemimage(Memimage*, Rectangle, uchar*, int);
extern int		unloadmemimage(Memimage*, Rectangle, uchar*, int);
extern ulong*	wordaddr(Memimage*, Point);
extern uchar*	byteaddr(Memimage*, Point);
extern int		_drawclipnorepl(Rectangle*, Rectangle*, Rectangle*, Memimage*, Point*, Memimage*, Point*, Rectangle*, Rectangle*);
extern int		drawclipnorepl(Memimage*, Rectangle*, Memimage*, Point*, Memimage*, Point*, Rectangle*, Rectangle*);
extern int		drawclip(Memimage*, Rectangle*, Memimage*, Point*, Memimage*, Point*, Rectangle*, Rectangle*);
extern void	memfillcolor(Memimage*, ulong);
extern int		memsetchan(Memimage*, ulong);
extern int		membufcopy(Memimage*, Rectangle, Memimage*, Point);
extern ulong	_imgtorgba(Memimage*, ulong);
extern ulong	_rgbatoimg(Memimage*, ulong);
extern ulong	_pixelbits(Memimage*, Point);

/*
 * Graphics
 */
extern void	memdraw(Memimage*, Rectangle, Memimage*, Point, Memimage*, Point, int);
extern void	memline(Memimage*, Point, Point, int, int, int, Memimage*, Point, int);
extern void	mempoly(Memimage*, Point*, int, int, int, int, Memimage*, Point, int);
extern void	memfillpoly(Memimage*, Point*, int, int, Memimage*, Point, int);
extern int	_memfillfast(Memimage*, Memimage*, int);
extern void	_memfillspan(Memimage*, int, int, int);
extern Memimage*	memlogo(char*, int, int, int);
extern void	_memfillpolysc(Memimage*, Point*, int, int, Memimage*, Point, int, int, int);
extern void	memimagedraw(Memimage*, Rectangle, Memimage*, Point, Memimage*, Point, int);
extern int	hwdraw(Memdrawparam*);

/*
 * Triangles ('T' and 'G')
 */
enum
{
	/* the built-in programs, Memtriparam.prog */
	Pmul	= 1,	/* src times more[0], which is read at uv2 */
	Pyuv,	/* video: src is Y, more is Cb and Cr; arg turns them into colour */
};

struct Memtrisrc
{
	Memimage	*i;
	Point	sp;
	ulong	how;	/* Gsmooth, Gclampu, Gclampv, Gmip */
	Memmips	*mip;	/* set by memtrimips: its levels, or nil */
};

/* an image at its size and at 1/2, 1/4 and so on, for Gmip */
struct Memmips
{
	Memimage	*i;	/* all of them, 32 bits a pixel */
	Rectangle	r;	/* the image's */
	int	old;	/* the image has changed since */
	int	n;	/* levels after 0, the full size */
	Rectangle	level[32];	/* where each is in i */
	int	rows;	/* the memmiprows they lie by */
};

struct Memtriparam
{
	Memimage	*dst;
	Memimage	*zbuf;
	Memimage	*src;
	Point	sp;
	Vertex	*v;
	int	n;
	ulong	mode;	/* and how src is read */
	Stencil	*stencil;	/* with Gstencil, which zbuf then has */
	int	op;
	Rectangle	r;	/* the area being drawn */
	Memmips	*mip;	/* src's, as Memtrisrc.mip */
	int	prog;	/* 0 for none; a program also uses: */
	Memtrisrc	*more;	/* the sources after src */
	int	nmore;
	Point	*uv2;	/* a second u, v for each of v */
	u32int	*arg;	/* Pyuv: 12 float32s; or code's */
	Memprog	*code;	/* whose pixel part gives the colours, or nil; v's uv and c are nothing then, */
	u32int	*pass;	/* and this is what each vertex passes on: 4*code->npass float32s */
	Memprogtris	*verts;	/* if not nil, what gives v, pass and n, which are not there yet */
	Point	o;	/* and how far to move what it gives, pixels */
};

extern void	memtriangles(Memimage*, Memimage*, Memimage*, Point, Vertex*, int, ulong, int);
extern void	memtris(Memtriparam*);
extern int	memtriarea(Memimage*, Vertex*, int, Rectangle*);
extern int	memtrisarea(Memtriparam*);
extern void	memtridraw(Memtriparam*, Rectangle, Point);
extern void	_memtridraw(Memtriparam*, Rectangle, Point);
extern void	memtrimips(Memtriparam*);
extern int	memmiprows;	/* mipmap levels start on multiples of it */
extern void	memtrisync(Memtriparam*, Rectangle, Point);
extern int	hwtriangles(Memtriparam*);
extern int	_memtripast(Memtriparam*, int);

/*
 * A program that a client brought for 'G' (drawprog(6)). Its vertex
 * part gives vertices as they are without a program, so all that
 * draws triangles draws its: memprogdraw runs it, unless who draws
 * them does (Memtriparam.verts). If it has a pixel part as well, that
 * is for who draws them: Memtriparam.code.
 */
struct Memprog
{
	int	vsize;	/* bytes in a vertex */
	int	narg;	/* float32s */
	int	nsrc;
	int	npass;	/* passed on by a vertex, in fours; 0 without a pixel part */
	int	nvert;	/* instructions in the vertex part */
	int	npix;	/* and in the pixel part */
	int	block;	/* which looks at the neighbours in a block of 2×2 pixels */
	int	vtex;	/* the vertex part reads sources */
	int	n[9];	/* the header; the rest is prog.c's */
	int	ntemp[2];
	u32int	*w;	/* all of it; the parts below are in it */
	u32int	*field;
	u32int	*konst;
	u32int	*ins[2];
	void	*cpu[2];	/* the parts as progrun.c runs them */
	uchar	*in;	/* which parts of each passed-on value the pixel part reads */
};

/* triangles of a program; first those the caller sets, all others 0 */
struct Memprogtris
{
	Memprog	*p;
	u32int	*arg;
	uchar	*v;	/* the vertices, p->vsize bytes each */
	ulong	nv;	/* in v */
	uchar	*i;	/* 2-byte little-endian indices of vertices, or nil */
	ulong	base;	/* added to each */
	ulong	first;	/* the first to use, of the indices or vertices */
	ulong	n;	/* how many */
	Memimage	*vb, *ib;	/* the images v and i are of, or nil */

	ulong	next;	/* after the batch */
	int	nin;	/* indices in the batch */
	int	in;	/* of them, those that v has had */
	void	*done;	/* the batch's vertices, after the program */
	ulong	size;	/* of each */
	ushort	*at;	/* where in done each index's is */
	ushort	*where;	/* and that of each vertex an index can name */
	u32int	*cut;	/* a triangle being clipped */
	void	*regs;
	void	*src;	/* the sources, for a vertex part that reads them */
};

enum
{
	Memprogmin	= 9,	/* a triangle can become three */
};

extern Memprog*	allocmemprog(uchar*, ulong, char*, int*);
extern void	freememprog(Memprog*);
extern int	memprogbatch(Memprog*);
extern int	memprogtris(Memprogtris*, Vertex*, u32int*, int);
extern void	memprogfields(Memprog*, uchar*, u32int*);
extern void	memprogdone(Memprogtris*);
extern void	memprogdraw(Memtriparam*, Rectangle, Point);

/*
 * Video ('V')
 */
struct Memyuvparam
{
	Memimage	*dst;
	Memimage	*y;
	Memimage	*u;
	Memimage	*v;
	Rectangle	r;	/* where all of sr goes in dst */
	Rectangle	sr;	/* 16.16, in y's coordinates */
	int	flags;
	int	op;
};

/* for back ends: where a sample comes from on one axis, i and j, f of j */
struct Memyuvtap
{
	int	i;
	int	j;
	int	f;	/* Yuvwbits of fraction */
};

/* y - y0 to RGB, u and v less 128, Yuvcbits of fraction */
struct Memyuvmatrix
{
	int	y0;
	int	y;
	int	rv;
	int	gu;
	int	gv;
	int	bu;
};

enum
{
	Yuvwbits	= 12,
	Yuvcbits	= 13,
};

extern void	_memyuvtaps(Memyuvparam*, int, int, int, Memyuvtap*, Memyuvtap*);
extern Memyuvmatrix*	_memyuvmatrix(int);
extern int	_memyuvflags(u32int*);
extern void	memyuv(Memimage*, Rectangle, Memimage*, Memimage*, Memimage*, Rectangle, int, int);
extern int	memyuvok(Memimage*, Memimage*, Memimage*);
extern void	memyuvdraw(Memyuvparam*, Rectangle);
extern void	_memyuvdraw(Memyuvparam*, Rectangle);
extern int	_memyuvdirect(Memyuvparam*);
extern void	memyuvsync(Memyuvparam*, Rectangle);

/*
 * Pixels a back end keeps elsewhere (a GPU): memdraw calls memsync
 * before it reads (Mread), reads and writes (Mwrite) or overwrites
 * (Mover) r of an image whose Memdata has hw set; memsynchook then
 * brings the CPU's copy up to date. Mwait only waits until all drawn
 * on the image so far is finished, and copies nothing. memfreehook drops the back end's
 * copy when the Memdata is freed; while the GPU still uses the pixels
 * it can instead keep an allocd one (memkeep) and return 1. While
 * memsyncall is set (the GPU may still be drawing on any image) both
 * hooks are called for every image, and memsynchook with a nil image
 * before the image pool may move blocks: it must then wait for
 * everything sent, and free all it kept. A back end draws only on
 * images memapart allows, as a GPU may write next to the pixels.
 */
enum
{
	Mread,
	Mwrite,
	Mover,
	Mwait,
};
extern void	memsync(Memimage*, Rectangle, int);
extern void	memchanged(Memimage*);
extern void	_memfreemips(Memdata*);
extern void	(*memsynchook)(Memimage*, Rectangle, int);
extern int	(*memfreehook)(Memdata*);
extern void	memkeep(Memdata*, ulong);
extern void	memreap(int (*)(ulong), void (*)(Memdata*));
extern void	freememdata(Memdata*);
extern int	memapart(Memdata*);
extern int	memsyncall;
extern void	memgpudrew(Memimage*);
extern ulong	memtocpu, memtogpu;
/*
 * A back end may draw a convex fillpoly or a line's disc end itself
 * (into an image whose Memdata has hw set): 1 if it did.
 */
extern int	(*memfillpolyhook)(Memimage*, Point*, int, int, Memimage*, int, int);
extern int	(*memdischook)(Memimage*, Rectangle, Memimage*, Memimage*, int);
extern void	memimageline(Memimage*, Point, Point, int, int, int, Memimage*, Point, int);
extern void	_memimageline(Memimage*, Point, Point, int, int, int, Memimage*, Point, Rectangle, int);
extern Point	memimagestring(Memimage*, Point, Memimage*, Point, Memsubfont*, char*);
extern void	memellipse(Memimage*, Point, int, int, int, Memimage*, Point, int);
extern void	memarc(Memimage*, Point, int, int, int, Memimage*, Point, int, int, int);
extern Rectangle	memlinebbox(Point, Point, int, int, int);
extern int	memlineendsize(int);
extern void	memaffinewarp(Memimage*, Point, Rectangle, Memimage*, Point, Memimage*, Point, Warp*, int, int);
extern void	memlaffinewarp(Memimage*, Point, Rectangle, Memimage*, Point, Memimage*, Point, Warp*, int, int);
extern Memimage*	allocmemimagekernel(double*, int, int, double);
extern int	memimagecorrelate(Memimage*, Rectangle, Memimage*, Point, Memimage*);
extern void	_memmkcmap(void);
extern int	memimageinit(void);

/*
 * Subfont management
 */
extern Memsubfont*	allocmemsubfont(char*, int, int, int, Fontchar*, Memimage*);
extern Memsubfont*	openmemsubfont(char*, Rune);
extern void	freememsubfont(Memsubfont*);
extern Point	memsubfontwidth(Memsubfont*, char*);
extern Memsubfont*	getmemdefont(void);

/*
 * Predefined 
 */
extern	Memimage*	memwhite;
extern	Memimage*	memblack;
extern	Memimage*	memopaque;
extern	Memimage*	memtransparent;
extern	Memcmap	*memdefcmap;

/*
 * Kernel interface
 */
void		memimagemove(void*, void*);

/*
 * doprint interface: numbconv bit strings
 */
#pragma varargck type "llb" vlong
#pragma varargck type "llb" uvlong
#pragma varargck type "lb" long
#pragma varargck type "lb" ulong
#pragma varargck type "b" int
#pragma varargck type "b" uint

