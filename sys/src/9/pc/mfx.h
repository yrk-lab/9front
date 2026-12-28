/*
 * Commands for the video engine (MFX) of Sandy Bridge and Skylake: mfxavc.c, which
 * also builds as a user program, for draw3d's ref/video/hw to test.
 */
/* graphics addresses for the commands of one frame */
typedef struct Mfxaddr Mfxaddr;
struct Mfxaddr
{
	int	gen;	/* 6, or 9 */
	ulong	surf[Avcmaxsurf];	/* NV12, Y-tiled */
	ulong	mv[Avcmaxsurf];	/* each one's motion vectors, Mfxmvsize(mbh) */
	ulong	intra, deblock, bsd, mpr;	/* row stores, Mfxrow(mbw) */
	ulong	data;	/* the coded frame */
	int	pitch;	/* of the surfaces: bytes, a multiple of 128 */
	int	uvrow;	/* the row where chroma begins, a multiple of 32 */
};
/* 64 bytes a macroblock, 128 to a row, in groups of 4 rows, whole ones: it writes past fewer */
#define	Mfxmvsize(mbh)	(128*64*((mbh)+3 & ~3))
#define	Mfxrow(mbw)	(64*4*(mbw))
/* dwords a batch takes at most */
#define	Mfxlen(nslice)	(240 + (nslice)*304)

int	mfxavc(u32int *b, int max, Avcpic*, Avcslice*, Mfxaddr*);
int	avcunpack(uchar *p, ulong np, ulong ndata, Avcpic*, Avcslice*, int nsurf);
