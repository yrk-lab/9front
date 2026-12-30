#pragma	src	"/sys/src/libh264"

/*
 * A frame of H.264 (AVC) as a decoder that is programmed from
 * parameters takes it: progressive, 8-bit 4:2:0 or grey. draw(3) has
 * the messages that carry it to the video file.
 */

enum {
	Avcmaxref	= 16,
	Avcmaxsurf	= Avcmaxref+1,	/* every reference, and the frame being decoded */
	Avcmaxslice	= 256,		/* in a frame */

	/* Avcslice.type */
	AvcP	= 0,
	AvcB,
	AvcI,

	/* Avcref.ref */
	Avcshort	= 1,
	Avclong,
};

typedef struct Avcref Avcref;
typedef struct Avcpic Avcpic;
typedef struct Avcslice Avcslice;

/* a reference frame, at the index the engine knows it by while it is one */
struct Avcref
{
	int	ref;	/* 0 none, Avcshort, Avclong */
	int	surf;
	int	poc[2];	/* top and bottom field's order count */
};

/* what the engine needs to know of a frame */
struct Avcpic
{
	int	mbw, mbh;	/* size in macroblocks */
	int	surf;	/* decoded into this */
	int	poc[2];
	Avcref	ref[Avcmaxref];
	int	isref;	/* later frames may refer to it */
	int	grey;	/* no chroma */
	int	cabac;
	int	transform8;
	int	direct8;	/* direct_8x8_inference_flag */
	int	constrintra;
	int	wpred;	/* explicit weights in P slices */
	int	wbipred;	/* in B slices: 0 none, 1 explicit, 2 implicit */
	int	chromaqp[2];	/* offsets, for Cb and Cr */
	uchar	scale4[6][16];	/* scaling matrices, row by row */
	uchar	scale8[2][64];
	int	nslice;
};

struct Avcslice
{
	ulong	off, n;	/* its NAL unit in the coded frame, header byte and all */
	int	bit;	/* where macroblock data begin in it, emulation bytes not counted */
	int	type;
	int	firstmb;
	int	qp;
	int	cabacidc;
	int	spatial;	/* direct_spatial_mv_pred_flag */
	int	nodeblock;	/* disable_deblocking_filter_idc */
	int	alpha, beta;	/* filter offsets, halved */
	int	nref[2];
	uchar	ref[2][32];	/* Avcpic.ref indices; 0xff none */
	int	lumadenom, chromadenom;	/* log2 */
	short	weight[2][32][6];	/* weight and offset of Y, Cb, Cr */
};

/*
 * The parameters of a 'D' message. Numbers are little-endian; [n]
 * says how many bytes.
 *
 *	surf[1] flags[1] wbipred[1] chromaqp[2*1] poc[2*4]
 *	16 times: ref[1] surf[1] poc[2*4]
 *	scale4[6*16] scale8[2*64] nslice[2]
 *	each slice:
 *		off[4] n[4] bit[2] firstmb[2] type[1] qp[1]
 *		cabacidc[1] flags[1] nodeblock[1] alpha[1] beta[1]
 *		lumadenom[1] chromadenom[1] nref[2*1]
 *		ref[nref[0]+nref[1]]
 *		weight[(nref[0]+nref[1])*6*1], if flags has Avcweights
 *
 * A weight of 128, for one that is left out with a denominator of 7,
 * does not fit its byte: it is sent as -128, which no stream may use
 * then.
 */
enum {
	Avcpicsz	= 5+8+16*10+6*16+2*64+2,
	Avcslicesz	= 4+4+2+2+9+2,	/* and its references and weights */
	Avcparamsz	= Avcpicsz + Avcmaxslice*(Avcslicesz + 64*(1+6)),	/* at most */

	/* flags of a frame */
	Avcfisref	= 1<<0,
	Avcfgrey	= 1<<1,
	Avcfcabac	= 1<<2,
	Avcftransform8	= 1<<3,
	Avcfdirect8	= 1<<4,
	Avcfconstrintra	= 1<<5,
	Avcfwpred	= 1<<6,

	/* of a slice */
	Avcfspatial	= 1<<0,
	Avcweights	= 1<<1,
};
