#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/*
 * apart from tri.c: the kernel has its own, which draws in bands on
 * several processors
 */
void
memtridraw(Memtriparam *par, Rectangle clipr, Point zoff)
{
	memtrimips(par);
	memchanged(par->dst);
	memtrisync(par, clipr, zoff);
	_memtridraw(par, clipr, zoff);
}
