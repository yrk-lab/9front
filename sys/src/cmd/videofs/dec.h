/*
 * A decoder of H.264 frames: progressive, 8-bit 4:2:0 or grey,
 * baseline, main and high profile. The frame's parameters come ready
 * made (avc.h); this reads the slices' macroblocks.
 */

typedef struct Bits Bits;
typedef struct Cabac Cabac;
typedef struct Mb Mb;
typedef struct Mot Mot;
typedef struct Frame Frame;
typedef struct Dec Dec;

enum {
	Nctx	= 460,

	/* Mb.type; none of the first four is inter */
	Mi4	= 1<<0,
	Mi8	= 1<<1,
	Mi16	= 1<<2,
	Mpcm	= 1<<3,
	Mskip	= 1<<4,
	Mdirect	= 1<<5,	/* a B macroblock with no motion of its own */
	Mt8	= 1<<6,	/* 8x8 transform */
	Mintra	= Mi4|Mi8|Mi16|Mpcm,

	None	= 0xff,	/* no surface */

	/* a macroblock's coefficients: luma, Cb, Cr, 16 to a block */
	Ncoef	= 384,

	/* the caches of motion around a macroblock: block x, y */
	Cstride	= 8,
	Ncache	= 48,
#define	Cat(x, y)	(4+(x) + Cstride*((y)+1))
	Unavail	= -2,	/* a reference in it; -1 is no reference */
};

struct Bits
{
	uchar	*p;
	ulong	i, n;	/* bits: the next, and how many there are */
};

struct Cabac
{
	u32int	val;	/* 9+nb bits of the stream less what is decoded */
	u32int	range;
	int	nb;
	uchar	*p, *e;
	uchar	ctx[Nctx];	/* state<<1 | the likelier bit */
};

/* what neighbours and the filter need to know of a macroblock */
struct Mb
{
	ushort	slice;	/* its number from 1; 0 not decoded */
	uchar	type;
	uchar	cbp;	/* luma's 4 bits, and chroma's number above them */
	uchar	qp, qpc[2];
	uchar	cmode;	/* intra chroma's */
	uchar	dc;	/* coded_block_flag of luma, Cb and Cr's DC */
	uchar	refgt[2];	/* for each 8x8: its reference is not the first */
	ushort	coded;	/* the 4x4s of a transform with coefficients: bits */
	uchar	still;	/* inter, and its motion is the same all over */
	uchar	nz[24];	/* coefficients in each 4x4, row by row */
	schar	mode[16];	/* intra 4x4 or 8x8's */
	uchar	mvd[2][16][2];
};

struct Mot
{
	short	mv[2][16][2];
	schar	ref[2][4];	/* index in the slice's list, or -1 */
	uchar	surf[2][4];	/* the frame that is, or None */
};

struct Frame
{
	uchar	*p[3];
	Mot	*mot;
	u32int	id;	/* each frame decoded has its own */
	u32int	refid[Avcmaxsurf];	/* the ids of the surfaces when it was */
};

struct Dec
{
	int	mbw, mbh;
	int	w, cw;	/* strides */
	Avc	hdr;
	int	crop[4];	/* left, right, top, bottom: what not to show */
	Frame	frame[Avcmaxsurf];
	u32int	id;

	/* the frame */
	Avcpic	pic;
	Avcslice	slice[Avcmaxslice];
	Frame	*cur;
	int	poc;
	Mb	*mbs;
	uchar	scale4[6][16], scale8[2][64];	/* what dq4 and dq8 are made of */
	int	dq4[6][52][16];
	int	dq8[2][52][64];
	uchar	qpctab[2][52];	/* chroma's quantiser */

	/* the slice */
	Avcslice	*s;
	int	nslice;	/* its number from 1 */
	uchar	*buf;	/* it, without the emulation bytes */
	ulong	n;
	ulong	nbuf;	/* room */
	Bits	b;
	Cabac	c;
	int	qp;
	int	lastdqp;
	int	skiprun;
	struct {
		int	poc;
		int	islong;
		int	surf;
	}	ref[2][32];
	short	impl[32][32];	/* implicit weights: the second's */
	int	tscale[32];	/* temporal direct: DistScaleFactor */

	/* the macroblock */
	int	x, y;
	Mb	*m;
	Mb	*A, *B, *C, *D;	/* left, above, above right and left; nil if of another slice */
	Mot	*mot;
	short	coef[Ncoef];
	int	dcs[3][16];
	int	i16mode;
	schar	refc[2][Ncache];
	short	mvc[2][Ncache][2];
	uchar	mvdc[2][Ncache][2];

	/* the last row's bottom pixels, before the filter */
	uchar	*line[3];
	int	bad;

	/* the filter's process: rows for it, and the frame's end back */
	long	ready;
	long	filtered;
	int	nready;
	int	proc;	/* it runs */
	int	quit;
};

extern	uchar	tokencode[5][17][4][2];
extern	uchar	zeroscode[16][16][2];
extern	uchar	dczeroscode[4][4][2];
extern	uchar	runcode[8][7][2];
extern	schar	ctxinit[Nctx][4][2];
extern	uchar	sig8[64], last8[64];
extern	uchar	alphatab[52], betatab[52], tc0tab[52][3];
extern	uchar	lpsrange[64][4], lpsnext[64];

/* parse.c */
extern	uchar	zigzag4[16], zigzag8[64];
void	parseinit(void);
int	parseslice(Dec*);	/* 0 if it is damaged */

/* pixel.c, or pixel-$objtype.s */
#define	clip(x)	((x)&~255 ? (x) < 0 ? 0 : 255 : (x))
void	idct4(uchar *p, int w, short *c);
void	idct8(uchar *p, int w, short *c);
void	half(uchar *d, int dw, uchar *s, int sw, int w, int h, int step);
void	sixrows(short *q, uchar *s, int sw, int w, int h);
void	sixcols(uchar *d, int dw, short *q, int w, int h);
void	average(uchar *d, int dw, uchar *s, int sw, int w, int h);
void	copy(uchar *d, int dw, uchar *s, int sw, int w, int h);
void	blend(uchar *d, int dw, uchar *s, int sw, int fx, int fy, int w, int h);
void	lumaedge(uchar *p, int step, int next, int alpha, int beta, schar *tc);
void	chromaedge(uchar *p, int step, int next, int alpha, int beta, schar *tc);

/* recon.c */
void	recon(Dec*);
void	inter(Dec*, int, int, int, int);
void	reconrow(Dec*, int);

/* filter.c */
void	filterrow(Dec*, int);
