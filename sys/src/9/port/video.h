/*
 * Decoding video in hardware: devdraw's video file (draw(3)) and the
 * screen's driver, which sets videodev if the machine has a decoder.
 */
typedef struct Video Video;
typedef struct Videodev Videodev;

/* a stream */
struct Video
{
	int	mbw, mbh;	/* a frame's size, in macroblocks */
	int	nsurf;	/* frames the decoder keeps */
	uchar	*data;	/* open's: the coded frame goes here */
	ulong	maxdata, maxparam;
	void	*aux;	/* the driver's */
	ulong	frames, bad;	/* decoded so far; of them, those that failed */
	uvlong	busy;	/* ns they took */
};

struct Videodev
{
	char	*name;	/* the format */
	/* called with drawlock held; open and decode return an error, or nil */
	char*	(*open)(Video*);
	void	(*copy)(Video*, int surf, Point, Memimage *y, Memimage *u, Memimage *v);
	void	(*close)(Video*);
	/* called without */
	char*	(*decode)(Video*, uchar *param, ulong nparam, ulong ndata);	/* starts it */
	void	(*wait)(Video*);	/* until no frame is being decoded */
};

extern Videodev	*videodev;
