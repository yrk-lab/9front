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
int	(*memfreehook)(Memdata*);
int	(*memfillpolyhook)(Memimage*, Point*, int, int, Memimage*, int, int);
int	(*memdischook)(Memimage*, Rectangle, Memimage*, Memimage*, int);

/* i's pixels are about to change: its mipmaps are of the old ones */
void
memchanged(Memimage *i)
{
	if(i->data->mips != nil)
		i->data->mips->old = 1;
}

/*
 * How often an image changed hands: memdraw touched what a GPU had
 * drawn since memdraw last did, or a GPU drew on what memdraw had
 * changed since. Each has one wait for the other, and has a back end
 * that keeps its own copy of the pixels convert them. An image all
 * drawn over isn't read first, and doesn't count.
 */
ulong	memtocpu, memtogpu;

enum {
	Nboth,		/* the same for both */
	Ncpu,
	Ngpu,
};

/* a GPU drew on i */
void
memgpudrew(Memimage *i)
{
	if(i->data->newest == Ncpu)
		memtogpu++;
	i->data->newest = Ngpu;
}

static void
cputouch(Memimage *i, Rectangle r, int mode)
{
	Memdata *md;

	md = i->data;
	if(md->newest == Ngpu && !(mode == Mover && rectinrect(i->r, r)))
		memtocpu++;
	if(mode != Mread)
		md->newest = Ncpu;
	else if(md->newest == Ngpu)
		md->newest = Nboth;
}

void
memsync(Memimage *i, Rectangle r, int mode)
{
	if(i != nil && mode != Mwait)
		cputouch(i, r, mode);
	if(i != nil && (mode == Mwrite || mode == Mover))
		memchanged(i);
	if(i != nil && (i->data->hw != nil || memsyncall) && memsynchook != nil)
		memsynchook(i, r, mode);
}

/*
 * Memdatas whose images are gone while the GPU still used the pixels,
 * in the order they were freed. The caller holds the draw lock.
 */
static Memdata *kept, *lastkept;

void
memkeep(Memdata *md, ulong seq)
{
	md->imref = nil;
	md->seq = seq;
	md->next = nil;
	if(kept == nil)
		kept = md;
	else
		lastkept->next = md;
	lastkept = md;
}

/* free those the GPU is done with, up to the first it is not */
void
memreap(int (*done)(ulong), void (*drop)(Memdata*))
{
	Memdata *md;

	while((md = kept) != nil && done(md->seq)){
		kept = md->next;
		drop(md);
		freememdata(md);
	}
}
