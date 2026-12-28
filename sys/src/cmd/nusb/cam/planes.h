/*
 * A picture as planes of Y, Cb and Cr.  Rows of all three are stride
 * apart, and each plane has room for w by h rounded up to 16.
 */
typedef struct Planes Planes;
struct Planes {
	int	w, h;
	int	cw, ch;		/* chroma's size: as w and h, or half */
	int	full;		/* samples are 0 to 255, not 16 to 235 */
	int	stride;
	uchar	*y, *u, *v;
};

int	clamp(int);
int	jpegplanes(uchar*, int, Planes*);
void	yuy2planes(uchar*, Planes*);
int	planesrgb(Planes*, uchar*);
int	planespack(Planes*, uchar*);
