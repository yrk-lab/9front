#pragma	lib	"libh264.a"
#pragma	src	"/sys/src/libh264"

/*
 * H.264 (AVC) for a decoder that is programmed from parameters: the
 * headers read, references tracked, the slices' data left as it is.
 * Progressive frames, 8-bit 4:2:0 or grey.
 */

typedef struct Avcsps Avcsps;
typedef struct Avcpps Avcpps;
typedef struct Avcframe Avcframe;
typedef struct Avc Avc;

struct Avcsps
{
	int	ok;
	int	profile, level, constr;
	int	chroma;
	int	lframenum;	/* log2_max_frame_num */
	int	poctype;
	int	lpoclsb;
	int	deltazero;	/* delta_pic_order_always_zero_flag */
	int	offnonref, offbottom;
	int	ncycle;
	int	offref[256];
	int	nref;
	int	gaps;
	int	mbw, mbh;
	int	direct8;
	int	crop[4];	/* left, right, top, bottom, in pixels */
	int	scaling;
	uchar	has[8];	/* 0 fall back, 1 the default, 2 in list */
	uchar	list[8][64];	/* in the stream's order */
	int	fullrange;
	int	matrix;	/* matrix_coefficients; 2 not said */
	ulong	tick, timescale;	/* a field's time is tick/timescale; 0 not said */
	int	reorder, dpb;	/* -1 not said */
};

struct Avcpps
{
	int	ok;
	int	sps;
	int	cabac;
	int	bottompoc;
	int	nref[2];
	int	wpred, wbipred;
	int	qp;
	int	chromaqp[2];
	int	deblock;
	int	constrintra;
	int	redundant;
	int	transform8;
	int	scaling;
	uchar	has[8];
	uchar	list[8][64];
};

/* a frame kept: a reference, or not shown yet */
struct Avcframe
{
	int	surf;
	int	idx;	/* in Avcpic.ref; -1 none yet */
	int	ref;
	int	show;	/* still to be shown */
	int	missing;	/* made up for a gap in frame_num */
	int	poc[2];
	int	order;	/* the lower poc */
	int	framenum;
	int	picnum;
	int	longidx;
};

struct Avc
{
	Avcsps	sps[32];
	Avcpps	pps[256];
	Avcsps	*cur;	/* the stream's now */
	int	curid;
	Avcframe	dpb[Avcmaxref];
	int	ndpb, dpbsize, reorder;
	uvlong	used[Avcmaxref];	/* when each index was last in use */
	uvlong	age;
	int	prevref;	/* prevRefFrameNum */
	int	prevnum, prevoff;	/* prevFrameNum, prevFrameNumOffset */
	int	prevmsb, prevlsb;

	/* the frame avcdecode read */
	Avcpic	pic;
	Avcslice	slice[Avcmaxslice];

	/* surfaces to show now, in order, before the next avcdecode */
	int	show[Avcmaxsurf];
	int	nshow;

	char	*err;
};

ulong	avcunit(uchar *p, ulong n);
Avcsps	*avcsps(Avc*, uchar *p, ulong n);
int	avcdecode(Avc*, uchar *p, ulong n);
void	avcflush(Avc*);
int	avcpack(Avc*, uchar*);
