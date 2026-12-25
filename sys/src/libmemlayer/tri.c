#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include <memlayer.h>

/*
 * Triangles ('T') into a layer, as memdraw draws into one: the
 * visible pieces on the screen, the obscured ones in the backing
 * store. The depth buffer is not a layer: the depth of dst pixel p
 * stays at p - dst->r.min + zbuf->r.min, in dst's own coordinates.
 * A layer's screen may be a layer itself, as a window's own screen
 * (getwindow) is on the window system's window: the piece on such a
 * screen is drawn into it as into any layer.
 */

typedef struct Ltri Ltri;
struct Ltri
{
	Memtriparam	par;	/* in dst's coordinates */
	Vertex	*sv;	/* the vertices in screen coordinates */
	Point	zoff;	/* dst pixel + zoff is its depth */
	Memlayer	*dl;
};

static void	ltri(Memimage*, Rectangle, Memtriparam*, Point);

static void
ltriop(Memimage *img, Rectangle screenr, Rectangle clipr, void *etc, int insave)
{
	Ltri *d;
	Memtriparam par;
	Rectangle r, area;
	Point delta;

	d = etc;
	delta = d->dl->delta;
	if(insave && d->dl->save == nil)
		return;
	par = d->par;
	par.dst = img;
	r = screenr;
	if(!rectclip(&r, clipr))
		return;
	area = rectaddpt(par.r, delta);
	if(!rectclip(&r, area))
		return;
	if(insave){
		/* the backing store is in dst's coordinates */
		memtridraw(&par, rectsubpt(r, delta), d->zoff);
		return;
	}
	par.v = d->sv;
	par.r = area;
	ltri(img, r, &par, subpt(d->zoff, delta));
}

/* par's triangles into dst, a layer or not, clipped to clipr */
static void
ltri(Memimage *dst, Rectangle clipr, Memtriparam *par, Point zoff)
{
	Ltri d;
	Memlayer *dl;
	Rectangle area;
	int i;

	if(!rectclip(&clipr, dst->r) || !rectclip(&clipr, dst->clipr))
		return;
	dl = dst->layer;
	if(dl == nil){
		par->dst = dst;
		memtridraw(par, clipr, zoff);
		return;
	}
	area = par->r;
	if(!rectclip(&area, clipr))
		return;
	d.dl = dl;
	d.par = *par;
	d.par.dst = dst;
	d.par.r = area;
	d.zoff = zoff;
	d.sv = malloc(par->n*sizeof(Vertex));
	if(d.sv == nil)
		return;
	for(i=0; i<par->n; i++){
		d.sv[i] = par->v[i];
		d.sv[i].xy.x += 16*dl->delta.x;
		d.sv[i].xy.y += 16*dl->delta.y;
	}
	area = rectaddpt(area, dl->delta);
	_memlayerop(ltriop, dst, area, area, &d);
	free(d.sv);
}

/*
 * The pixels of a layer that is read as how says; 0 if there are none.
 * They are on the screen, or in the backing store, which ends where the
 * layer does, as clamping and mipmaps need.
 */
static int
unlayer(Memimage **i, Point *sp, ulong how)
{
	Memlayer *l;

	if(*i == nil || (l = (*i)->layer) == nil)
		return 1;
	if(l->clear && (l->save == nil || (how & (Tclampu|Tclampv|Tmip)) == 0)){
		*sp = addpt(*sp, l->delta);
		*i = l->screen->image;
		return 1;
	}
	if(l->save == nil)
		return 0;	/* refresh function makes this unworkable */
	memlhide(*i, l->screenr);
	*i = l->save;
	return 1;
}

/* par's triangles, whose images may be layers */
void
memltris(Memtriparam *par)
{
	Point zoff;
	int i;

	/* a layer as src is read from the screen or its backing store */
	if(!unlayer(&par->src, &par->sp, par->mode))
		return;
	for(i=0; i<nelem(par->more); i++)
		if(!unlayer(&par->more[i].i, &par->more[i].sp, par->more[i].how))
			return;
	if(par->dst->layer == nil){
		memtris(par);
		return;
	}
	if(memtriarea(par->dst, par->v, par->n, &par->r) == 0)
		return;
	zoff = ZP;
	if(par->zbuf != nil)
		zoff = subpt(par->zbuf->r.min, par->dst->r.min);
	ltri(par->dst, par->r, par, zoff);
}

void
memltriangles(Memimage *dst, Memimage *zbuf, Memimage *src, Point sp, Vertex *v, int n, ulong mode, int op)
{
	Memtriparam par;

	memset(&par, 0, sizeof par);
	par.dst = dst;
	par.zbuf = zbuf;
	par.src = src;
	par.sp = sp;
	par.v = v;
	par.n = n;
	par.mode = mode;
	par.op = op;
	memltris(&par);
}
