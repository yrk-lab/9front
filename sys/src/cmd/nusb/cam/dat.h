typedef struct Buf Buf;
typedef struct Cam Cam;
typedef struct Format Format;

enum {
	/* what an open file of frames gives */
	Kvideo,		/* image(6), one after another */
	Kframe,		/* the same, with an end of file after each */
	Kyuv,		/* YUV4MPEG2 */
	Kmjpeg,		/* the camera's JPEGs */

	Nbuf	= 3,	/* one filling, one ready, one being read */
};

struct Format {
	char name[5];
	int bpp;		/* bits a pixel, or 0 where compressed */
	int mjpeg;
	int defframe;
	int nframe;
	VSUncompressedFrame **frame;
};

/* a frame as the camera sent it */
struct Buf {
	uchar *p;
	int n;
	ulong seq;
	vlong time;
	Buf *next;
};

struct Cam {
	Dev *dev, *ep;
	Iface *iface;
	VSInputHeader *hdr;
	int nformat;
	Format **format;
	ProbeControl pc;
	Cam *next;
	File *ctlfile, *formatsfile, *descfile;
	File *videofile, *framefile, *yuvfile, *mjpegfile;

	/* while a file of frames is open; active and what follows it by qulock */
	int kind;
	int abort;		/* closed: the procs are to end */
	int capid;
	Format *fmt;
	Planes pic;
	int frsz;		/* bytes in a frame, or most bytes */

	QLock qulock;
	Rendez work;		/* for cvtproc */
	Rendez idle;		/* active is 0 */
	int active;
	int capturing;
	char err[ERRMAX];	/* why there are no more frames */
	Buf buf[Nbuf];
	Buf *freeb;
	Buf *ready;		/* the newest whole frame, if no one has read it */
	Req *delreq;
	uchar *out;		/* the frame being read */
	int outn;		/* its bytes, or 0 if there is none */
	int left;		/* those not read yet */
	vlong base;		/* its offset in the file */
	int head;		/* the yuv file's first line is out */
	int eof;		/* the next read of Kframe says so */
};

extern int nunit;
extern int uvcver;		/* bcdUVC */
extern QLock ctllock;		/* for requests to the camera */
extern VCUnit **unit;
extern Iface **unitif;
