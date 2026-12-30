/* src.c: a film's frames from a file, raw H.264 or MP4; needs mp4.h */

typedef struct Src Src;
struct Src
{
	Mp4	*mp4;	/* nil for raw H.264 */

	/* private */
	Mp4track	*t;
	int	i;	/* the next sample */
	uchar	*start, *p, *e;	/* raw: the file */
	uchar	*buf;	/* mp4: a frame, with start codes */
	ulong	nbuf, max;
	uchar	*raw;	/* and as it is in the file */
	ulong	maxraw;
};

int	srcopen(Src*, char*);
int	srcnext(Src*, uchar **p, ulong *n, vlong *when);	/* when -1: not known */
void	srcrewind(Src*);
double	srcrate(Src*);
