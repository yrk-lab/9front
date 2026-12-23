#include <u.h>
#include <libc.h>
#include <draw.h>

void
ycbcrdrawop(Image *dst, Rectangle r, Image *y, Image *u, Image *v, Rectangle sr, int flags, Drawop op)
{
	Display *d;

	d = dst->display;
	_lockdisplay(d);
	drawcmd(d, "OblRlllRl", op, 'V', dst->id, &r, y->id, u->id, v->id, &sr, flags);
	_unlockdisplay(d);
}

void
ycbcrdraw(Image *dst, Rectangle r, Image *y, Image *u, Image *v, Rectangle sr, int flags)
{
	ycbcrdrawop(dst, r, y, u, v, sr, flags, SoverD);
}
