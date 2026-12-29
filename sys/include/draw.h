#pragma src "/sys/src/libdraw"
#pragma lib "libdraw.a"

typedef struct	Cachefont Cachefont;
typedef struct	Cacheinfo Cacheinfo;
typedef struct	Cachesubf Cachesubf;
typedef struct	Display Display;
typedef struct	Font Font;
typedef struct	Fontchar Fontchar;
typedef struct	Image Image;
typedef struct	Mouse Mouse;
typedef struct	Point Point;
typedef struct	Rectangle Rectangle;
typedef struct	RGB RGB;
typedef struct	Screen Screen;
typedef struct	Subfont Subfont;
typedef struct	Warp Warp;
typedef struct	Vblank Vblank;
typedef struct	Vertex Vertex;
typedef struct	Drawsrc Drawsrc;
typedef struct	Stencil Stencil;
typedef struct	Stencilside Stencilside;

#pragma incomplete Mouse

#pragma varargck	type	"R"	Rectangle
#pragma varargck	type	"P"	Point
extern	int	Rfmt(Fmt*);
extern	int	Pfmt(Fmt*);

enum
{
	DOpaque		= 0xFFFFFFFF,
	DTransparent	= 0x00000000,		/* only useful for allocimage, memfillcolor */
	DBlack		= 0x000000FF,
	DWhite		= 0xFFFFFFFF,
	DRed		= 0xFF0000FF,
	DGreen		= 0x00FF00FF,
	DBlue		= 0x0000FFFF,
	DCyan		= 0x00FFFFFF,
	DMagenta		= 0xFF00FFFF,
	DYellow		= 0xFFFF00FF,
	DPaleyellow	= 0xFFFFAAFF,
	DDarkyellow	= 0xEEEE9EFF,
	DDarkgreen	= 0x448844FF,
	DPalegreen	= 0xAAFFAAFF,
	DMedgreen	= 0x88CC88FF,
	DDarkblue	= 0x000055FF,
	DPalebluegreen= 0xAAFFFFFF,
	DPaleblue		= 0x0000BBFF,
	DBluegreen	= 0x008888FF,
	DGreygreen	= 0x55AAAAFF,
	DPalegreygreen	= 0x9EEEEEFF,
	DYellowgreen	= 0x99994CFF,
	DMedblue		= 0x000099FF,
	DGreyblue	= 0x005DBBFF,
	DPalegreyblue	= 0x4993DDFF,
	DPurpleblue	= 0x8888CCFF,

	DNotacolor	= 0xFFFFFF00,
	DNofill		= DNotacolor,
	
};

enum
{
	Displaybufsize	= 8000,
	ICOSSCALE	= 1024,
	Borderwidth =	4,
};

enum
{
	/* refresh methods */
	Refbackup	= 0,
	Refnone		= 1,
	Refmesg		= 2
};
#define	NOREFRESH	((void*)-1)

enum
{
	/* line ends */
	Endsquare	= 0,
	Enddisc		= 1,
	Endarrow	= 2,
	Endmask		= 0x1F
};

#define	ARROW(a, b, c)	(Endarrow|((a)<<5)|((b)<<14)|((c)<<23))

typedef enum
{
	/* Porter-Duff compositing operators */
	Clear	= 0,

	SinD	= 8,
	DinS	= 4,
	SoutD	= 2,
	DoutS	= 1,

	S	= SinD|SoutD,
	SoverD	= SinD|SoutD|DoutS,
	SatopD	= SinD|DoutS,
	SxorD	= SoutD|DoutS,

	D	= DinS|DoutS,
	DoverS	= DinS|DoutS|SoutD,
	DatopS	= DinS|SoutD,
	DxorS	= DoutS|SoutD,	/* == SxorD */

	Ncomp = 12,

	/* for triangles and video alone */
	SmulD	= 12,	/* S·D + D·(1-Sa): multiply */
	SscreenD	= 13,	/* S + D·(1-S), channel by channel */
	Ndrawop,
} Drawop;

/*
 * image channel descriptors 
 */
enum {
	CRed = 0,
	CGreen,
	CBlue,
	CGrey,
	CAlpha,
	CMap,
	CIgnore,

	/* buffer channels: not colours, refused by draw */
	CDepth,		/* z */
	CBuf,		/* bytes: vertices, indices, programs */
	CStencil,	/* below a z */
	NChan,
};

#define __DC(type, nbits)	((((type)&15)<<4)|((nbits)&15))
#define __WC(nbytes)	(8|(nbytes))	/* the nbits of a channel wider than 8 */
#define CHAN1(a,b)		__DC(a,b)
#define CHAN2(a,b,c,d)		(CHAN1((a),(b))<<8|__DC((c),(d)))
#define CHAN3(a,b,c,d,e,f)	(CHAN2((a),(b),(c),(d))<<8|__DC((e),(f)))
#define CHAN4(a,b,c,d,e,f,g,h)	(CHAN3((a),(b),(c),(d),(e),(f))<<8|__DC((g),(h)))

#define NBITS(c) ((c)&15)	/* of a colour; chanbits knows the wider ones */
#define TYPE(c) (((c)>>4)&15)

enum {
	GREY1	= CHAN1(CGrey, 1),
	GREY2	= CHAN1(CGrey, 2),
	GREY4	= CHAN1(CGrey, 4),
	GREY8	= CHAN1(CGrey, 8),
	CMAP8	= CHAN1(CMap, 8),
	RGB15	= CHAN4(CIgnore, 1, CRed, 5, CGreen, 5, CBlue, 5),
	RGB16	= CHAN3(CRed, 5, CGreen, 6, CBlue, 5),
	RGB24	= CHAN3(CRed, 8, CGreen, 8, CBlue, 8),
	RGBA32	= CHAN4(CRed, 8, CGreen, 8, CBlue, 8, CAlpha, 8),
	ARGB32	= CHAN4(CAlpha, 8, CRed, 8, CGreen, 8, CBlue, 8),	/* stupid VGAs */
	XRGB32	= CHAN4(CIgnore, 8, CRed, 8, CGreen, 8, CBlue, 8),
	BGR15	= CHAN4(CIgnore, 1, CBlue, 5, CGreen, 5, CRed, 5),	/* beloved GBA */
	BGR24	= CHAN3(CBlue, 8, CGreen, 8, CRed, 8),
	ABGR32	= CHAN4(CAlpha, 8, CBlue, 8, CGreen, 8, CRed, 8),
	XBGR32	= CHAN4(CIgnore, 8, CBlue, 8, CGreen, 8, CRed, 8),

	/* floats, for 'G' with a program: half floats, and float32s, only a source */
	ABGR64	= CHAN4(CAlpha, __WC(2), CBlue, __WC(2), CGreen, __WC(2), CRed, __WC(2)),
	ABGR128	= CHAN4(CAlpha, __WC(4), CBlue, __WC(4), CGreen, __WC(4), CRed, __WC(4)),

	/* depth buffers */
	Z16	= CHAN1(CDepth, __WC(2)),
	Z24X8	= CHAN2(CDepth, __WC(3), CIgnore, 8),
	ZAUTO	= CHAN1(CDepth, __WC(4)),
	Z24S8	= CHAN2(CDepth, __WC(3), CStencil, 8),

	BUF8	= CHAN1(CBuf, 8),
};

/*
 * Warp flags used to enable optimized paths
 * based on the encoded affine map's properties.
 */
enum {
	WFintupscale	= 1,	/* integer upscaling */
	WFidentity	= 2,	/* identity mapping */
};

extern	char*	chantostr(char*, ulong);
extern	ulong	strtochan(char*);
extern	int	chanbits(ulong);
extern	int	chantodepth(ulong);
extern	int	buftodepth(ulong);
extern	int	isbufchan(ulong);
extern	int	isfloatchan(ulong);

/*
 * Colour roles of the theme, served by the window system as
 * named images theme.desk, theme.back, ... and copied into
 * display->theme at initdraw and getwindow.
 * DShadow is an RGBA colour; DBlend, DTint and DHint are
 * GREY8 masks: how much of a program's own colour to lay
 * over a role (fully, lightly, faintly).
 * DThumb and DThumbedge are the lit scroll bar thumb's fill and
 * the bottom of its outline, which starts at DOutlinehi.
 * DSelblend is the GREY8 mask for a program's own selection colour
 * over the background: a dark theme keeps selections muted.
 */
enum {
	DDesk,
	DDeskmark,
	DBack,
	DBackalt,
	DText,
	DTextdim,
	DSelect,
	DSelect2,
	DSelect3,
	DHold,
	DBorder,
	DOutlinelo,
	DOutline,
	DOutlinehi,
	DFocus,
	DAlert,
	DGood,
	DLink,
	DShadow,
	DBlend,
	DTint,
	DHint,
	DThumb,
	DThumbedge,
	DSelblend,
	Nthemerole,
};

extern	char*	themename[Nthemerole];
extern	ulong	themelight[Nthemerole];

struct	Point
{
	int	x;
	int	y;
};

struct Rectangle
{
	Point	min;
	Point	max;
};

/*
 * A vertex of triangles and, without a program, of drawtris: already
 * in screen space. In a buffer it is Vertexsize bytes, the fields in
 * this order, little-endian (putvertex).
 */
struct Vertex
{
	Point	xy;	/* 28.4 */
	u32int	z;	/* 0.32, 0 nearest */
	u32int	q;	/* 0.32, 1/w scaled by the client, > 0 */
	Point	uv;	/* 16.16 texels from sp */
	u32int	c;	/* RGBA32, premultiplied */
};

enum
{
	Vertexsize	= 7*4,
};

/* a source of drawtris */
struct Drawsrc
{
	Image	*i;
	ulong	how;	/* Gsmooth, Gclampu, Gclampv, Gmip */
};

/*
 * What stenciltris does with the stencil of a Z24S8. func is a set of
 * Zless, Zequal and Zgreater, how ref&rmask must stand to stencil&rmask;
 * the others say what the stencil becomes, in the bits of wmask, if that
 * fails, if the depth test does, and if both pass.
 */
struct Stencilside
{
	uchar	func;
	uchar	fail;
	uchar	zfail;
	uchar	pass;
};

struct Stencil
{
	uchar	ref;
	uchar	rmask;
	uchar	wmask;
	Stencilside	front;
	Stencilside	back;
};

enum
{
	Stkeep,
	Stzero,
	Streplace,	/* ref */
	Stinc,		/* no farther than 255 */
	Stdec,		/* and 0 */
	Stincwrap,
	Stdecwrap,
	Stinvert,
	Nstencilop,

	Stencilsize	= 12,	/* bytes in a message */
};

/* triangles mode */
enum
{
	Zless	= 1<<0,	/* the depth test passes if any relation set here holds */
	Zequal	= 1<<1,
	Zgreater	= 1<<2,
	Zalways	= Zless|Zequal|Zgreater,
	Zfuncmask	= Zalways,
	Zwrite	= 1<<3,
	Noback	= 1<<4,
	Nofront	= 2<<4,
	Cullmask	= 3<<4,
	Gcw	= 1<<6,	/* front faces are clockwise on screen */
	Gsmooth	= 1<<7,	/* bilinear sampling */
	Gmodemask	= 0xFF,
	Gstencil	= 1<<13,	/* stenciltris sets it */

	/* with Gsmooth, how drawtris reads a source: past src->r its edge goes on */
	Gclampu	= 1<<10,
	Gclampv	= 1<<11,
	Gmip	= 1<<12,	/* where drawn smaller, from smaller copies: mipmaps */
	Ghowmask	= Gsmooth|Gclampu|Gclampv|Gmip,

	Zbuf	= Zless|Zwrite,
};

/* yuvdraw flags: Gsmooth's bit, and bits triangles mode does not use */
enum
{
	Ybt709	= 1<<8,	/* the matrix is BT.709's, not BT.601's */
	Yfull	= 1<<9,	/* samples are 0 to 255, not 16 to 235 and 240 */
	Ysmooth	= Gsmooth,	/* bilinear sampling */
	Yflagmask	= Ysmooth|Ybt709|Yfull,
};

typedef void	(*Reffn)(Image*, Rectangle, void*);

struct Screen
{
	Display	*display;	/* display holding data */
	int	id;		/* id of system-held Screen */
	Image	*image;		/* unused; for reference only */
	Image	*fill;		/* color to paint behind windows */
};

struct Display
{
	QLock		qlock;
	RWLock		usrlock;	/* for getwindow(2) and the globals */
	int		locking;	/* ignored (kept for backwards compatibility) */
	int		dirno;
	int		fd;
	int		reffd;
	int		ctlfd;
	int		imageid;
	int		local;
	void		(*error)(Display*, char*);
	char		*devdir;
	char		*windir;
	char		oldlabel[64];
	ulong		dataqid;
	Image		*white;
	Image		*black;
	Image		*opaque;
	Image		*transparent;
	Image		*image;
	uchar		*buf;
	int		bufsize;
	uchar		*bufp;
	Font		*defaultfont;
	Subfont		*defaultsubfont;
	Image		*windows;
	Image		*screenimage;
	Image		*theme[Nthemerole];
	int		dpi;	/* the window's monitor's, DefaultDPI if not known */
	int		basedpi;	/* the screen's: its first monitor's */
	int		vblankfd;	/* -1 before the first waitvblank */
	int		subpix;	/* the order of its stripes: 0 (not known), Subrgb, Subbgr */
	Image		*yuvprog[4];	/* yuvdraw's, by matrix, once it has wanted them */
};

struct Vblank
{
	uvlong		msc;	/* blanks so far */
	vlong		ust;	/* nsec(2) when this one began */
	ulong		shown;	/* this connection's visible flushes */
	int		held;	/* drawing shows only at a visible flush */
};

struct Image
{
	Display		*display;	/* display holding data */
	int		id;		/* id of system-held Image */
	Rectangle	r;		/* rectangle in data area, local coords */
	Rectangle 	clipr;		/* clipping region */
	int		depth;		/* number of bits per pixel */
	ulong		chan;
	int		repl;		/* flag: data replicates to tile clipr */
	Screen		*screen;	/* 0 if not a window */
	Image		*next;	/* next in list of windows */
};

struct RGB
{
	ulong	red;
	ulong	green;
	ulong	blue;
};

struct Warp
{
	long	m[3][3];
	int	flags;		/* set by mkwarp(2). do not touch */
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
 * to draw characters in the specified color (itself an Image) in Image b.
 */

struct	Fontchar
{
	int		x;		/* left edge of bits */
	uchar		top;		/* first non-zero scan-line */
	uchar		bottom;		/* last non-zero scan-line + 1 */
	char		left;		/* offset of baseline */
	uchar		width;		/* width of baseline */
};

struct	Subfont
{
	char		*name;
	short		n;		/* number of chars in font */
	uchar		height;		/* height of image */
	char		ascent;		/* top of image to baseline */
	Fontchar 	*info;		/* n+1 character descriptors */
	Image		*bits;		/* of font */
	int		ref;
};

enum
{
	/* starting values */
	LOG2NFCACHE =	6,
	NFCACHE =	(1<<LOG2NFCACHE),	/* #chars cached */
	NFLOOK =	5,			/* #chars to scan in cache */
	NFSUBF =	2,			/* #subfonts to cache */
	/* max value */
	MAXFCACHE =	1024+NFLOOK,		/* upper limit */
	MAXSUBF =	50,			/* generous upper limit */
	/* deltas */
	DSUBF = 	4,
	/* expiry ages */
	SUBFAGE	=	10000,
	CACHEAGE =	10000
};

struct Cachefont
{
	Rune		min;	/* lowest rune value to be taken from subfont */
	Rune		max;	/* highest rune value+1 to be taken from subfont */
	int		offset;	/* position in subfont of character at min */
	char		*name;			/* stored in font */
	char		*subfontname;		/* to access subfont */
};

struct Cacheinfo
{
	ushort		x;		/* left edge of bits */
	uchar		width;		/* width of baseline */
	schar		left;		/* offset of baseline */
	Rune		value;	/* value of character at this slot in cache */
	ushort		age;
};

struct Cachesubf
{
	ulong		age;	/* for replacement */
	Cachefont	*cf;	/* font info that owns us */
	Subfont		*f;	/* attached subfont */
};

struct Font
{
	char		*name;
	Display		*display;
	short		height;	/* max height of image, interline spacing */
	short		ascent;	/* top of image to baseline */
	short		width;	/* widest so far; used in caching only */	
	short		nsub;	/* number of subfonts */
	ulong		age;	/* increasing counter; used for LRU */
	int		maxdepth;	/* maximum depth of all loaded subfonts */
	int		ncache;	/* size of cache */
	int		nsubf;	/* size of subfont list */
	Cacheinfo	*cache;
	Cachesubf	*subf;
	Cachefont	**sub;	/* as read from file */
	Image		*cacheimage;
};

#define	Dx(r)	((r).max.x-(r).min.x)
#define	Dy(r)	((r).max.y-(r).min.y)

/*
 * One of a kind
 */
extern int		mousescrollsize(int);

/*
 * Image management
 */
extern Image*	_allocimage(Image*, Display*, Rectangle, ulong, int, ulong, int, int);
extern Image*	allocimage(Display*, Rectangle, ulong, int, ulong);
extern int	drawcmd(Display*, char*, ...);
extern int	bytesperline(Rectangle, int);
extern void	closedisplay(Display*);
extern void	drawerror(Display*, char*);
extern int	_flushimage(Display*);
extern int	flushimage(Display*, int);
extern int	waitvblank(Display*, Vblank*);
extern int	freeimage(Image*);
extern int	_freeimage1(Image*);
extern int	geninitdraw(char*, void(*)(Display*, char*), char*, char*, char*, int);
extern int	initdraw(void(*)(Display*, char*), char*, char*);
extern int	newwindow(char*);
extern Display*	initdisplay(char*, char*, void(*)(Display*, char*));
extern int	loadimage(Image*, Rectangle, uchar*, int);
extern int	cloadimage(Image*, Rectangle, uchar*, int);
extern int	getwindow(Display*, int);
extern int	gengetwindow(Display*, char*, Image**, Screen**, int);
extern Image*	readimage(Display*, int, int);
extern Image*	creadimage(Display*, int, int);
extern int	unloadimage(Image*, Rectangle, uchar*, int);
extern int	wordsperline(Rectangle, int);
extern int	writeimage(int, Image*, int);
extern Image*	namedimage(Display*, char*);
extern int	nameimage(Image*, char*, int);
extern int	themeload(Display*);
extern Image*	thememix(Display*, ulong, int, int);

enum
{
	DefaultDPI	= 112,	/* sizes are given at this dpi (plan9port: 133) */
	Subrgb	= 1,	/* the order of a monitor's stripes, from the left */
	Subbgr	= 2,
};
extern int	scalesize(Display*, int);
extern int	scaledpi(Display*, int, int);

/* how a tick or scroll bar is drawn */
enum
{
	Lit,		/* where typing goes */
	Dimmed,		/* elsewhere */
	Held,		/* in hold mode */
};
extern void	drawgrad(Image*, Rectangle, Image*, Image*);
extern void	drawscroll(Image*, Rectangle, Rectangle, Image*, int);
extern void	drawthumb(Image*, Rectangle, Image*, int);
extern Image*	allocimagemix(Display*, ulong, ulong);

/*
 * Colors
 */
extern	void	readcolmap(Display*, RGB*);
extern	void	writecolmap(Display*, RGB*);
extern	ulong	setalpha(ulong, uchar);

/*
 * Windows
 */
extern Screen*	allocscreen(Image*, Image*, int);
extern Image*	_allocwindow(Image*, Screen*, Rectangle, int, ulong);
extern Image*	allocwindow(Screen*, Rectangle, int, ulong);
extern void	bottomnwindows(Image**, int);
extern void	bottomwindow(Image*);
extern int	freescreen(Screen*);
extern Screen*	publicscreen(Display*, int, ulong);
extern void	topnwindows(Image**, int);
extern void	topwindow(Image*);
extern int	originwindow(Image*, Point, Point);

/*
 * Geometry
 */
extern Point		Pt(int, int);
extern Rectangle	Rect(int, int, int, int);
extern Rectangle	Rpt(Point, Point);
extern Point		addpt(Point, Point);
extern Point		subpt(Point, Point);
extern Point		divpt(Point, int);
extern Point		mulpt(Point, int);
extern int		eqpt(Point, Point);
extern int		eqrect(Rectangle, Rectangle);
extern Rectangle	insetrect(Rectangle, int);
extern Rectangle	rectaddpt(Rectangle, Point);
extern Rectangle	rectsubpt(Rectangle, Point);
extern Rectangle	canonrect(Rectangle);
extern int		rectXrect(Rectangle, Rectangle);
extern int		rectinrect(Rectangle, Rectangle);
extern void		combinerect(Rectangle*, Rectangle);
extern int		rectclip(Rectangle*, Rectangle);
extern int		ptinrect(Point, Rectangle);
extern void		replclipr(Image*, int, Rectangle);
extern int		drawreplxy(int, int, int);	/* used to be drawsetxy */
extern Point		drawrepl(Rectangle, Point);
extern int		rgb2cmap(int, int, int);
extern int		cmap2rgb(int);
extern int		cmap2rgba(int);
extern void		icossin(int, int*, int*);
extern void		icossin2(int, int, int*, int*);
extern int		badrect(Rectangle);

/*
 * Graphics
 */
extern void	draw(Image*, Rectangle, Image*, Image*, Point);
extern void	drawop(Image*, Rectangle, Image*, Image*, Point, Drawop);
extern void	gendraw(Image*, Rectangle, Image*, Point, Image*, Point);
extern void	gendrawop(Image*, Rectangle, Image*, Point, Image*, Point, Drawop);
extern void	line(Image*, Point, Point, int, int, int, Image*, Point);
extern void	lineop(Image*, Point, Point, int, int, int, Image*, Point, Drawop);
extern void	poly(Image*, Point*, int, int, int, int, Image*, Point);
extern void	polyop(Image*, Point*, int, int, int, int, Image*, Point, Drawop);
extern void	fillpoly(Image*, Point*, int, int, Image*, Point);
extern void	fillpolyop(Image*, Point*, int, int, Image*, Point, Drawop);
extern int	triangles(Image*, Image*, Image*, Point, Vertex*, int, ulong);
extern int	trianglesop(Image*, Image*, Image*, Point, Vertex*, int, ulong, Drawop);
extern int	stenciltris(Image*, Image*, Image*, ulong, Stencil*, Image*, Image*, ulong, ulong, ulong, Drawsrc*, int, Drawop);
extern int	drawtris(Image*, Image*, Image*, ulong, Image*, Image*, ulong, ulong, ulong, Drawsrc*, int, Drawop);
extern uchar*	putvertex(uchar*, Vertex*);
extern uchar*	putuv(uchar*, Point);
extern Image*	allocprog(Display*, uchar*, int);
extern int	progargs(Image*, int, float*, int);
extern void	yuvdraw(Image*, Rectangle, Image*, Image*, Image*, Rectangle, int);
extern void	yuvdrawop(Image*, Rectangle, Image*, Image*, Image*, Rectangle, int, Drawop);
extern Point	string(Image*, Point, Image*, Point, Font*, char*);
extern Point	stringop(Image*, Point, Image*, Point, Font*, char*, Drawop);
extern Point	stringn(Image*, Point, Image*, Point, Font*, char*, int);
extern Point	stringnop(Image*, Point, Image*, Point, Font*, char*, int, Drawop);
extern Point	runestring(Image*, Point, Image*, Point, Font*, Rune*);
extern Point	runestringop(Image*, Point, Image*, Point, Font*, Rune*, Drawop);
extern Point	runestringn(Image*, Point, Image*, Point, Font*, Rune*, int);
extern Point	runestringnop(Image*, Point, Image*, Point, Font*, Rune*, int, Drawop);
extern Point	stringbg(Image*, Point, Image*, Point, Font*, char*, Image*, Point);
extern Point	stringbgop(Image*, Point, Image*, Point, Font*, char*, Image*, Point, Drawop);
extern Point	stringnbg(Image*, Point, Image*, Point, Font*, char*, int, Image*, Point);
extern Point	stringnbgop(Image*, Point, Image*, Point, Font*, char*, int, Image*, Point, Drawop);
extern Point	runestringbg(Image*, Point, Image*, Point, Font*, Rune*, Image*, Point);
extern Point	runestringbgop(Image*, Point, Image*, Point, Font*, Rune*, Image*, Point, Drawop);
extern Point	runestringnbg(Image*, Point, Image*, Point, Font*, Rune*, int, Image*, Point);
extern Point	runestringnbgop(Image*, Point, Image*, Point, Font*, Rune*, int, Image*, Point, Drawop);
extern Point	_string(Image*, Point, Image*, Point, Font*, char*, Rune*, int, Rectangle, Image*, Point, Drawop);
extern Point	stringsubfont(Image*, Point, Image*, Subfont*, char*);
extern int		bezier(Image*, Point, Point, Point, Point, int, int, int, Image*, Point);
extern int		bezierop(Image*, Point, Point, Point, Point, int, int, int, Image*, Point, Drawop);
extern int		bezierpts(Point, Point, Point, Point, Point**);
extern int		bezspline(Image*, Point*, int, int, int, int, Image*, Point);
extern int		bezsplineop(Image*, Point*, int, int, int, int, Image*, Point, Drawop);
extern int		bezsplinepts(Point*, int, Point**);
extern int		fillbezier(Image*, Point, Point, Point, Point, int, Image*, Point);
extern int		fillbezierop(Image*, Point, Point, Point, Point, int, Image*, Point, Drawop);
extern int		fillbezspline(Image*, Point*, int, int, Image*, Point);
extern int		fillbezsplineop(Image*, Point*, int, int, Image*, Point, Drawop);
extern void	ellipse(Image*, Point, int, int, int, Image*, Point);
extern void	ellipseop(Image*, Point, int, int, int, Image*, Point, Drawop);
extern void	fillellipse(Image*, Point, int, int, Image*, Point);
extern void	fillellipseop(Image*, Point, int, int, Image*, Point, Drawop);
extern void	arc(Image*, Point, int, int, int, Image*, Point, int, int);
extern void	arcop(Image*, Point, int, int, int, Image*, Point, int, int, Drawop);
extern void	fillarc(Image*, Point, int, int, Image*, Point, int, int);
extern void	fillarcop(Image*, Point, int, int, Image*, Point, int, int, Drawop);
extern void	border(Image*, Rectangle, int, Image*, Point);
extern void	borderop(Image*, Rectangle, int, Image*, Point, Drawop);
extern Warp	mkwarp(double[3][3]);
extern void	affinewarp(Image*, Rectangle, Image*, Image*, Point, Warp*, int);
extern void	affinewarpop(Image*, Rectangle, Image*, Image*, Point, Warp*, int, Drawop);
extern void	genaffinewarp(Image*, Point, Rectangle, Image*, Point, Image*, Point, Warp*, int);
extern void	genaffinewarpop(Image*, Point, Rectangle, Image*, Point, Image*, Point, Warp*, int, Drawop);

/*
 * Font management
 */
extern Font*	openfont(Display*, char*);
extern Font*	openfontdpi(Display*, char*, int, int);
extern Font*	buildfont(Display*, char*, char*);
extern void	freefont(Font*);
extern Font*	mkfont(Subfont*, Rune);
extern int	cachechars(Font*, char**, Rune**, ushort*, int, int*, char**);
extern void	agefont(Font*);
extern Subfont*	allocsubfont(char*, int, int, int, Fontchar*, Image*);
extern Subfont*	lookupsubfont(Display*, char*);
extern void	installsubfont(char*, Subfont*);
extern void	uninstallsubfont(Subfont*);
extern void	freesubfont(Subfont*);
extern Subfont*	readsubfont(Display*, char*, int, int);
extern Subfont*	readsubfonti(Display*, char*, int, Image*, int);
extern int	writesubfont(int, Subfont*);
extern void	_unpackinfo(Fontchar*, uchar*, int);
extern Point	stringsize(Font*, char*);
extern int	stringwidth(Font*, char*);
extern int	stringnwidth(Font*, char*, int);
extern Point	runestringsize(Font*, Rune*);
extern int	runestringwidth(Font*, Rune*);
extern int	runestringnwidth(Font*, Rune*, int);
extern Point	strsubfontwidth(Subfont*, char*);
extern int	loadchar(Font*, Rune, Cacheinfo*, int, int, char**);
extern char*	subfontname(char*, char*, int);
extern Subfont*	_getsubfont(Display*, char*);
extern Subfont*	getdefont(Display*);

/*
 * Concurrency
 */
extern void	lockdisplay(Display*);
extern void	unlockdisplay(Display*);
extern void	rlockdisplay(Display*);
extern void	runlockdisplay(Display*);
extern void	_lockdisplay(Display*);
extern void	_unlockdisplay(Display*);

/*
 * Predefined 
 */
extern	uchar		defontdata[];
extern	int		sizeofdefont;
extern	Point		ZP;
extern	Rectangle	ZR;

/*
 * Set up by initdraw()
 */
extern	Display	*display;
extern	Font	*font;
extern	Image	*screen;
extern	Screen	*_screen;
extern	int	_cursorfd;

#define	BGSHORT(p)	((p)[0]|((p)[1]<<8))
#define	BGLONG(p)	((p)[0]|((p)[1]<<8)|((p)[2]<<16)|((p)[3]<<24))
#define BPSHORT(p,v)	do{ushort _v_=(v);(p)[0]=_v_;(p)[1]=_v_>>8;}while(0)
#define BPLONG(p,v)	do{ulong _v_=(v);(p)[0]=_v_;(p)[1]=_v_>>8;(p)[2]=_v_>>16;(p)[3]=_v_>>24;}while(0)

/*
 * Compressed image file parameters and helper routines
 */
#define	NMATCH	3		/* shortest match possible */
#define	NRUN	(NMATCH+31)	/* longest match possible */
#define	NMEM	1024		/* window size */
#define	NDUMP	128		/* maximum length of dump */
#define	NCBLOCK	6000		/* size of compressed blocks */
extern	void	_twiddlecompressed(uchar*, int);
extern	int	_compblocksize(Rectangle, int);

extern	ulong	drawld2chan[];
extern	void	drawsetdebug(int);
