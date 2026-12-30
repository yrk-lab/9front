/* mp4.c: the tracks of an MP4 file and where their samples are */

typedef struct Mp4track Mp4track;
typedef struct Mp4sample Mp4sample;
typedef struct Mp4 Mp4;

struct Mp4sample
{
	vlong	off;
	ulong	n;
	vlong	when;	/* to be shown or heard, ns */
};

struct Mp4track
{
	char	kind[5];	/* the handler: vide, soun, ... */
	char	codec[5];	/* the sample entry: avc1, mp4a, ... */
	uchar	*conf;	/* what avcC holds, or the AudioSpecificConfig */
	int	nconf;
	ulong	scale;	/* its units a second */
	Mp4sample	*s;	/* in the order they are decoded */
	int	ns;
};

struct Mp4
{
	int	fd;
	Mp4track	*t;
	int	nt;
};

Mp4*	mp4open(int fd);	/* nil if it is not one or has nothing to play */
Mp4track*	mp4track(Mp4*, char *kind);	/* the first, or nil */
