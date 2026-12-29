#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include <pool.h>

/*
 * Before an image's pixels: its Memdata* and the caller's pc, then
 * padding so that the pixels start on 128 bytes; a 32-bit image's end
 * on 128 too, but for the tiniest. A GPU may write back more than the
 * pixels it draws: Sandy Bridge's, blending, writes whole units of 128
 * bytes, and what the CPU stored in the rest of one meanwhile, such as
 * the pool's header of the next block, is undone. The kernel's pool
 * gives no such alignment by itself, and a block it moves may lose it:
 * memapart tells.
 */
enum {
	Align	= 128,
	Hdr	= sizeof(Memdata*)+sizeof(ulong)+Align-1,	/* at most */

	Padwidth	= 16,	/* 32-bit images wider than this have padded rows */
};

void
memimagemove(void *from, void *to)
{
	Memdata *md;

	md = *(Memdata**)to;
	if(md->base != from){
		print("compacted data not right: #%p\n", md->base);
		abort();
	}
	md->base = to;
	md->bdata = (uchar*)to + (md->bdata - (uchar*)from);
}

/* whether a GPU may draw on md's pixels: no unit of Align holds them and something else */
int
memapart(Memdata *md)
{
	return !md->allocd || md->apart && ((uintptr)md->bdata & (Align-1)) == 0;
}

/* depth of a colour or buffer descriptor */
static int
memchandepth(ulong chan)
{
	int d;

	if((d = chantodepth(chan)) == 0)
		d = buftodepth(chan);
	return d;
}

Memimage*
allocmemimaged(Rectangle r, ulong chan, Memdata *md)
{
	int d;
	Memimage *i;

	if((d = memchandepth(chan)) == 0) {
		werrstr("bad channel descriptor %.8lux", chan);
		return nil;
	}
	if(badrect(r)){
		werrstr("bad rectangle %R", r);
		return nil;
	}

	i = mallocz(sizeof(Memimage), 1);
	if(i == nil)
		return nil;

	i->data = md;
	i->width = wordsperline(r, d);
	i->zero = r.min.y*(int)(sizeof(ulong)*i->width) + ((r.min.x*d) >> 3);
	i->zero = -i->zero;

	i->r = r;
	i->clipr = r;
	i->flags = Dx(r) == 1 && Dy(r) == 1? Fsimple: 0;
	i->layer = nil;
	i->cmap = memdefcmap;
	if(memsetchan(i, chan) < 0){
		free(i);
		return nil;
	}
	return i;
}

/*
 * The pool may move blocks to make room, and the GPU must not be
 * drawing on one then. It seldom has to: only if there is no room
 * without moving any does this wait for the GPU, which also gives
 * back what the back end kept (memkeep).
 */
static void*
imagalloc(ulong n)
{
	void (*move)(void*, void*);
	void *v;

	if(memsynchook == nil)
		return poolalloc(imagmem, n);
	move = imagmem->move;
	imagmem->move = nil;
	v = poolalloc(imagmem, n);
	imagmem->move = move;
	if(v == nil){
		memsynchook(nil, ZR, Mwrite);
		v = poolalloc(imagmem, n);
	}
	return v;
}

Memimage*
allocmemimage(Rectangle r, ulong chan)
{
	int d, w, apart;
	ulong nw;
	uchar *p;
	Memdata *md;
	Memimage *i;

	if((d = memchandepth(chan)) == 0) {
		werrstr("bad channel descriptor %.8lux", chan);
		return nil;
	}
	/* badrect's limits are for 32 bits a pixel */
	if(badrect(r) || d > 32 && badrect(Rect(r.min.x*(d/32), r.min.y, r.max.x*(d/32), r.max.y))){
		werrstr("bad rectangle %R", r);
		return nil;
	}
	/*
	 * A GPU may draw only on rows of a multiple of 16 bytes; tiny
	 * images are not worth its time, nor the memory.
	 */
	w = wordsperline(r, d);
	if(d >= 32 && w > Padwidth)
		w = (w+3) & ~3;
	nw = w*Dy(r);
	apart = d >= 32 && w > Padwidth;
	if(apart)
		nw = (nw + Align/sizeof(ulong)-1) & ~(ulong)(Align/sizeof(ulong)-1);
	if(nw >= ((1UL<<31)-Hdr)/sizeof(ulong)){
		werrstr("bad rectangle %R, depth %d", r, d);
		return nil;
	}

	md = malloc(sizeof(Memdata));
	if(md == nil)
		return nil;

	md->ref = 1;
	md->hw = nil;
	md->next = nil;
	md->mips = nil;
	md->newest = 0;
	md->apart = apart;
	md->base = imagalloc(Hdr+nw*sizeof(ulong));
	if(md->base == nil){
		free(md);
		return nil;
	}

	p = (uchar*)md->base;
	*(Memdata**)p = md;
	p += sizeof(Memdata*);

	*(ulong*)(p) = getcallerpc(&r);

	p += sizeof(ulong);
	p += -(uintptr)p & (Align-1);
	md->bdata = p;
	md->allocd = 1;

	i = allocmemimaged(r, chan, md);
	if(i == nil){
		poolfree(imagmem, md->base);
		free(md);
		return nil;
	}
	i->width = w;
	i->zero = -(r.min.y*(int)(sizeof(ulong)*w) + ((r.min.x*d) >> 3));
	md->imref = i;
	return i;
}

void
freememdata(Memdata *md)
{
	if(md->base != nil)
		poolfree(imagmem, md->base);
	free(md);
}

void
freememimage(Memimage *i)
{
	Memdata *md;
	int kept;

	if(i == nil)
		return;
	md = i->data;
	kept = 0;
	if(md->ref == 1)
		_memfreemips(md);
	if(md->ref == 1 && (md->hw != nil || memsyncall) && memfreehook != nil)
		kept = memfreehook(md);
	if(--md->ref == 0 && md->allocd && !kept)
		freememdata(md);
	free(i);
}

/*
 * Wordaddr is deprecated.
 */
ulong*
wordaddr(Memimage *i, Point p)
{
	return (ulong*) ((uintptr)byteaddr(i, p) & ~(sizeof(ulong)-1));
}

uchar*
byteaddr(Memimage *i, Point p)
{
	uchar *a = i->data->bdata+i->zero;
	return a + p.y*(int)(sizeof(ulong)*i->width) + ((p.x*i->depth) >> 3);
}

int
memsetchan(Memimage *i, ulong chan)
{
	int d;
	int t, j, k;
	ulong cc;
	int bytes, usedt;

	if((d = memchandepth(chan)) == 0) {
		werrstr("bad channel descriptor");
		return -1;
	}

	i->depth = d;
	i->chan = chan;
	i->flags &= ~(Fgrey|Falpha|Fcmap|Fbytes|Fbuf|Fcomp);
	if(isbufchan(chan)){
		/* buffers do not fill shift, mask and nbits */
		i->flags |= Fbuf;
		for(k=0; chan; chan>>=8)
			k++;
		i->nchan = k;
		return 0;
	}
	bytes = 1;
	usedt = 0;
	for(cc=chan, j=0, k=0; cc; j+=chanbits(cc), cc>>=8, k++){
		t=TYPE(cc);
		if(t < 0 || t >= NChan || (t != CIgnore && usedt & (1<<t))){
			werrstr("bad channel string");
			return -1;
		}
		if(t == CGrey)
			i->flags |= Fgrey;
		if(t == CAlpha)
			i->flags |= Falpha;
		if(t == CMap && i->cmap == nil){
			i->cmap = memdefcmap;
			i->flags |= Fcmap;
		}

		i->shift[t] = j;
		i->mask[t] = (1<<chanbits(cc))-1;
		i->nbits[t] = chanbits(cc);
		usedt |= 1<<t;
		if(chanbits(cc) != 8)
			bytes = 0;
	}
	i->nchan = k;
	if(bytes)
		i->flags |= Fbytes;
	return 0;
}
