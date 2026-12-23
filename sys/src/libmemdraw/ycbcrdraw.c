#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/* apart from ycbcr.c: the kernel has its own, as for memtridraw */
void
memycbcrdraw(Memycbcrparam *par, Rectangle clipr)
{
	memycbcrsync(par, clipr);
	_memycbcrdraw(par, clipr);
}
