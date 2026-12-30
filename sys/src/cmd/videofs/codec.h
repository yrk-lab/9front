/* a decoder behind videofs */
typedef struct Codec Codec;
typedef struct Codecpic Codecpic;

struct Codec
{
	int	mbw, mbh;
	void	*dec;	/* the decoder's own */
};

struct Codecpic
{
	int	dx, dy;	/* the picture's size, without what is cropped */
	int	bad;	/* the stream was damaged */
};

/* a stream of frames of mbw by mbh macroblocks; nil: no memory */
Codec	*codecopen(int mbw, int mbh);

/*
 * Decode a frame, its parameters as avc.h has them, into surf: Y, Cb
 * and Cr one after the other, whole macroblocks. An error, or nil.
 */
char	*codecdecode(Codec*, uchar *param, ulong nparam, uchar *data, ulong ndata, uchar *surf, Codecpic*);
void	codecclose(Codec*);
