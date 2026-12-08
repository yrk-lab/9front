#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>

/* apart from hwdraw.c: a kernel with its own hwdraw may not have this */
int
hwtriangles(Memtriparam*)
{
	return 0;	/* could not satisfy request */
}
