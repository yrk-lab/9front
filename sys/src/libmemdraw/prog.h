/*
 * The program format of drawprog(6), and what runs a program.
 * A program is little-endian words: Phdr of header, a word a field,
 * 4 float32s a constant, then Pins words an instruction, the vertex
 * part's before the pixel part's.
 */
enum
{
	Pmagic	= 0x31503344,	/* the bytes D3P1 */

	/* header words */
	Hmagic	= 0,
	Hvsize,	/* bytes in a vertex */
	Hfield,	/* how many: fields, */
	Harg,	/* args, in fours, */
	Hconst,	/* constants, */
	Hpass,	/* values passed from part to part, */
	Hsrc,	/* sources, */
	Hvert,	/* and instructions in each part */
	Hpix,
	Phdr,

	Pins	= 4,	/* words: operation and result, three operands */
	Maxreg	= 1<<16,
	Maxpsrc	= 255,	/* ns of 'G' is a byte */

	/* a field: offset, then type<<16, then count<<24 */
	Ffloat	= 0,	/* float32 */
	Ffixed,	/* 16.16 */
	Fcolour,	/* RGBA32, 0 to 1; four, in 4 bytes */
	Nftype,

	/* register files */
	Rtemp	= 0,
	Rin,
	Rarg,
	Rconst,
	Nread,	/* those before can be operands */
	Rpos	= Nread,	/* the vertex part's position */
	Rout,	/* its passed-on values; the pixel part's colour */
	Raddr,	/* what indexes args; one, rounded down when written */

	/* an operation: code, file<<6, mask<<12 with x lowest, number<<16 */
	Osign	= 0,	/* progrun.c's: -a */
	Omov	= 1,
	Oadd,
	Omul,
	Omad,
	Odp3,
	Odp4,
	Omin,
	Omax,
	Ocmp,
	Oflr,
	Ofrc,
	Orcp,
	Orsq,
	Olg2,
	Oex2,
	Otex,	/* the second operand's word is the source's number */
	Okil,	/* no result */
	Oddx,	/* to the next pixel in the block */
	Oddy,
	Otxl,	/* as tex, from the level its first operand's z gives */
	Nopcode,

	Oin	= Nopcode,	/* progscalar.c's: passed-on value or field n/4's part n%4 */
	Oarg,	/* arg n/4 and an operand on from there, its part n%4; 0 if there is none */

	/* an operand: file, order<<4 with x's lowest, address part<<13, number<<16 */
	Oneg	= 1<<3,
	Orel	= 1<<12,
	Straight	= 0xE4,	/* the order x y z w */
};

#define	NOTNUM(a)	(((a) & 0x7FFFFFFF) > 0x7F800000)

#define	OP(w)	((w) & 0x3F)
#define	DFILE(w)	((w)>>6 & 7)
#define	DMASK(w)	((w)>>12 & 0xF)
#define	SFILE(w)	((w) & 7)
#define	SORDER(w, k)	((w)>>(4+2*(k)) & 3)
#define	SADDR(w)	((w)>>13 & 3)
#define	REG(w)	((w)>>16)

extern struct Opinfo
{
	char	*name;
	int	nsrc;	/* operands, tex's source not counted */
	int	reads;	/* a mask of what an operand gives; 0: what the result's mask has */
} _opinfo[Nopcode];

/* a register is one number of W vertices or pixels */
enum
{
	W	= 32,
	Nwork	= 3,
};

/*
 * Reads source i for n pixels or vertices, at the first two; the third
 * is txl's level, or nil for tex.
 */
typedef void	Progtex(void*, int, u32int*, u32int*, u32int*, u32int(*)[W], int);

typedef struct Progscalar Progscalar;
typedef struct Regs Regs;
struct Regs
{
	Memprog	*p;
	Progscalar	*s;	/* the part of it that runs */
	u32int	*arg;
	u32int	(*v)[W];	/* s's registers, */
	u32int	(*uni)[W];	/* its uniforms, */
	u32int	(*zero)[W];	/* 0, */
	u32int	(*work)[W];	/* and an instruction's operands */
	u32int	(*in)[W];	/* what was passed on, or room for a vertex's position and that */
	u32int	**out;	/* the colour, or the position and what is passed on */
	int	odd;	/* the pixels of a block that come first are its lower ones */
	Progtex	*tex;	/* for those who have sources, and its first argument */
	void	*aux;
};

extern Regs*	_progregs(Memprog*, int, u32int*);
extern void	_progpixels(Regs*, uchar*, int);

/* tri.c: a program's sources, as _progtex wants them */
extern void*	_progsources(Memtriparam*);
extern void	_progsourcesfree(void*);
extern Progtex	_progtex;

/* num.c: images of floats, n of their pixels at a time */
enum
{
	Nnum	= 64,
};

typedef struct Numbuf Numbuf;
struct Numbuf
{
	u32int	c[4][Nnum];	/* the colours to draw, red first */
	ushort	h[4*Nnum];	/* what dst's pixels become */
	u32int	d[4][Nnum];
	u32int	x[4][4][Nnum];	/* texels to read between */
	u32int	fs[Nnum], fd[Nnum];
	u32int	one[Nnum], neg[Nnum];
	u32int	t[4][Nnum];
};

extern void	_getnum(u32int(*)[Nnum], int, uchar*, int);
extern void	_blendnum(Numbuf*, int, uchar*, int);
extern void	_lerpnum(Numbuf*, u32int(*)[W], vlong*, vlong*, int);
extern int	_halvenum(Memimage*, Rectangle, Rectangle);

/* progscalar.c: a part, one number a pixel or vertex at a time */
typedef struct Sarg Sarg;
typedef struct Sop Sop;

enum
{
	Snone,
	Sreg,
	Suni,
	Snum,	/* n is a float32's bits, and neg 0 */
	Sin,	/* a passed-on value, for progrun.c */
};

struct Sarg
{
	uchar	file;
	uchar	neg;
	int	n;
};

struct Sop
{
	uchar	op;
	uchar	nd;	/* results, from register d on: 0 of Okil, 4 of Otex and Otxl, or 1 */
	ushort	n;	/* Otex's and Otxl's source, Oin's and Oarg's number */
	int	d;
	Sarg	s[3];
};

struct Progscalar
{
	int	n;
	int	nonce;	/* the first so many are the same for all, for progrun.c */
	Sop	*o;
	int	nreg;	/* registers used */
	int	nuni;
	int	*uni;	/* where each uniform is: four of each source, args, constants */
	int	nout;	/* the colour's four; or four of the position, and of each value passed on */
	Sarg	*out;	/* file Snone: not written */
};

extern Progscalar*	_progscalar(Memprog*, ulong, int, int);
extern Progscalar*	_progvscalar(Memprog*, int, int);
extern Progscalar*	_progcpu(Memprog*, int);
extern u32int	_progunival(Memprog*, Progscalar*, int, float(*)[4], u32int*);
extern int	_progbetween(u32int*, u32int*, int, double*);

/* progpow.c */
extern void	_proglg2(u32int*, u32int*, int);
extern void	_progex2(u32int*, u32int*, int);

/*
 * What a machine does its own way, progflt.c or progsoft.c: n float32s
 * at a time, as their bits. No trap comes of them between
 * _progenter and _progleave. _progop has the operations up to Orsq but
 * for dp3 and dp4, and may go on to a multiple of four numbers.
 */
extern ulong	_progenter(void);
extern void	_progleave(ulong);
extern void	_progop(int, u32int*, u32int*, u32int*, u32int*, int);
extern void	_progdiv(u32int*, u32int*, u32int*, int);
extern void	_progfix(vlong*, u32int*, int, int);
extern void	_progfloat(u32int*, vlong*, int);
extern void	_proglerp(u32int*, u32int*, u32int*, u32int*, int);
extern void	_progunit(u32int*, u32int*, int);
extern void	_progdepth(u32int*, u32int*, int, int);
