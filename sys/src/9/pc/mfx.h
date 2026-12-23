/*
 * Commands for the video engine (MFX) of Sandy Bridge: mfxavc.c, which
 * also builds as a user program, for draw3d's ref/video/hw to test.
 */
/* graphics addresses for the commands of one frame */
typedef struct Mfxaddr Mfxaddr;
struct Mfxaddr
{
	ulong	surf[Avcmaxsurf];	/* NV12, Y-tiled */
	ulong	mv[Avcmaxsurf];	/* each one's motion vectors, Mfxmvsize(mbh) */
	ulong	intra, deblock, bsd, mpr;	/* row stores, Mfxrow(mbw) */
	ulong	data;	/* the coded frame */
	int	pitch;	/* of the surfaces: bytes, a multiple of 128 */
	int	uvrow;	/* the row where chroma begins, a multiple of 32 */
};
#define	Mfxmvsize(mbh)	(128*64*(mbh))
#define	Mfxrow(mbw)	(64*4*(mbw))

int	mfxavc(u32int *b, int max, Avcpic*, Avcslice*, Mfxaddr*);
int	avcunpack(uchar *p, ulong np, ulong ndata, Avcpic*, Avcslice*, int nsurf);
