#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/*
 * The CPU's copy of pixels a back end may keep elsewhere: set by
 * the back end, called by memdraw before it touches r of i, and
 * with i nil (allocmemimage) to wait for everything sent.
 */
void	(*memsynchook)(Memimage*, Rectangle, int);
int	memsyncall;
void	(*memfreehook)(Memdata*);
int	(*memfillpolyhook)(Memimage*, Point*, int, int, Memimage*, int, int);
int	(*memdischook)(Memimage*, Rectangle, Memimage*, Memimage*, int);

void
memsync(Memimage *i, Rectangle r, int mode)
{
	if(i != nil && (i->data->hw != nil || memsyncall) && memsynchook != nil)
		memsynchook(i, r, mode);
}
