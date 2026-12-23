#include <u.h>
#include <libc.h>
#include <draw.h>

void
yuvdrawop(Image *dst, Rectangle r, Image *y, Image *u, Image *v, Rectangle sr, int flags, Drawop op)
{
	Display *d;

	d = dst->display;
	_lockdisplay(d);
	drawcmd(d, "OblRlllRl", op, 'V', dst->id, &r, y->id, u->id, v->id, &sr, flags);
	_unlockdisplay(d);
}

void
yuvdraw(Image *dst, Rectangle r, Image *y, Image *u, Image *v, Rectangle sr, int flags)
{
	yuvdrawop(dst, r, y, u, v, sr, flags, SoverD);
}
