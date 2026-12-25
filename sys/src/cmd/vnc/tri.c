#include "vnc.h"
#include "vncv.h"

/*
 * scaling by the draw device, with smooth triangles, which a GPU can
 * draw.  a smooth sample reads 4 texels, so the server's screen is
 * halved, exactly, until at most two of its pixels make one of the
 * window's.  the halves are kept, for updates of parts of them.
 */

enum {
	Nlevel	= 16,
};

static	Image	*level[Nlevel];	/* the server's screen, and its halves */
static	int	nlevel;

/* does the draw device have triangles? */
int
hastri(void)
{
	Vertex v[1];

	flushimage(display, 0);
	triangles(screen, nil, display->white, ZP, v, 0, 0);
	return flushimage(display, 0) >= 0;
}

/* 16.16 texel under the edge x of a pixel, scaling ns pixels to nd */
static int
texel(int x, int ns, int nd)
{
	/* going up, stay inside the outer texels' centres: past them is black */
	if(nd > ns)
		return ((vlong)x*(ns-1)<<16)/nd + (1<<15);
	return ((vlong)x*ns<<16)/nd;
}

/*
 * draw r of the picture that src makes when scaled to size d,
 * with the picture's corner at o in dst
 */
static void
smooth(Image *dst, Point o, Rectangle r, Point d, Image *src)
{
	Vertex v[6];
	Point p;
	int i;

	for(i = 0; i < 6; i++){
		p.x = i==1 || i==2 || i==4 ? r.max.x : r.min.x;
		p.y = i==2 || i==4 || i==5 ? r.max.y : r.min.y;
		v[i].xy = mulpt(addpt(p, o), 1<<4);
		v[i].uv.x = texel(p.x, src->r.max.x, d.x);
		v[i].uv.y = texel(p.y, src->r.max.y, d.y);
		v[i].z = 0;
		v[i].q = 1<<31;
		v[i].c = 0xFFFFFFFF;
	}
	trianglesop(dst, nil, src, ZP, v, 6, Gsmooth, S);
}

static Point
half(Point p, Point d)
{
	if(p.x > 2*d.x)
		p.x = (p.x+1)/2;
	if(p.y > 2*d.y)
		p.y = (p.y+1)/2;
	return p;
}

void
trifree(void)
{
	while(nlevel > 0)
		freeimage(level[--nlevel]);
}

/*
 * make the images to scale s to d.  -1 if there is no room for them.
 */
int
trisize(Point s, Point d)
{
	Point p;

	trifree();
	for(p = s; nlevel < Nlevel; p = half(p, d)){
		if(nlevel > 0 && eqpt(p, level[nlevel-1]->r.max))
			break;
		level[nlevel] = allocimage(display, Rpt(ZP, p), XRGB32, 0, DBlack);
		if(level[nlevel] == nil){
			trifree();
			return -1;
		}
		nlevel++;
	}
	return 0;
}

/*
 * the n bytes at p are the new pixels of r in the server's screen.
 * show them: wr of the scaled picture, which has size d and its
 * corner at o in the window's image.
 */
void
triload(Rectangle r, uchar *p, long n, Rectangle wr, Point d, Point o)
{
	int i;
	Point s;

	loadimage(level[0], r, p, n);
	for(i = 1; i < nlevel; i++){
		s = level[i-1]->r.max;
		if(level[i]->r.max.x < s.x){
			r.min.x = r.min.x/2 - 1;
			r.max.x = r.max.x/2 + 2;
		}
		if(level[i]->r.max.y < s.y){
			r.min.y = r.min.y/2 - 1;
			r.max.y = r.max.y/2 + 2;
		}
		rectclip(&r, level[i]->r);
		smooth(level[i], ZP, r, level[i]->r.max, level[i-1]);
	}
	wr = insetrect(wr, -1);
	if(rectclip(&wr, Rpt(ZP, d)))
		smooth(screen, o, wr, d, level[nlevel-1]);
}
