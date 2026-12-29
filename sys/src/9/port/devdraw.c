#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"../port/error.h"
#include	<pool.h>

#define	Image	IMAGE
#include	<draw.h>
#include	<memdraw.h>
#include	<memlayer.h>
#include	<cursor.h>
#include	"screen.h"
#include	"../port/video.h"

enum
{
	Qtopdir		= 0,
	Qnew,
	Qwinname,
	Q3rd,
	Q2nd,
	Qcolormap,
	Qctl,
	Qdata,
	Qrefresh,
	Qvblank,
	Qvideo,
	Qstats,
};

/*
 * Qid path is:
 *	 4 bits of file type (qids above)
 *	24 bits of mux slot number +1; 0 means not attached to client
 */
#define	QSHIFT	4	/* location in qid of client # */

#define	QID(q)		((((ulong)(q).path)&0x0000000F)>>0)
#define	CLIENTPATH(q)	((((ulong)q)&0x7FFFFFF0)>>QSHIFT)
#define	CLIENT(q)	CLIENTPATH((q).path)

#define	NHASH		(1<<5)
#define	HASHMASK	(NHASH-1)
#define	IOUNIT		(64*1024)

#define	Vmsgsz		32	/* the parts of a video message but parameters and data */

enum
{
	/* the messages that drawstats counts */
	ST,
	SV,
	SG,
	Nstat,

	Nwhy	= 9,	/* whynames */
};

typedef struct Client Client;
typedef struct Draw Draw;
typedef struct DImage DImage;
typedef struct DScreen DScreen;
typedef struct CScreen CScreen;
typedef struct FChar FChar;
typedef struct Refresh Refresh;
typedef struct Refx Refx;
typedef struct DName DName;
typedef struct Vstream Vstream;

struct Draw
{
	int		clientid;
	int		nclient;
	Client**	client;
	int		nname;
	DName*		name;
	int		vers;
	int		softscreen;
};

struct Client
{
	Ref		r;
	DImage*		dimage[NHASH];
	CScreen*	cscreen;
	Refresh*	refresh;
	Rendez		refrend;
	QLock		refq;
	uchar*		readdata;
	int		nreaddata;
	int		busy;
	int		clientid;
	int		slot;
	int		refreshme;
	int		infoid;
	int		op;
	ulong		nflush;		/* 'v's so far */
	ulong		stats[Nstat][Nwhy];	/* who drew its 'T', 'V' and 'G' */
	ulong		tocpu, togpu;	/* images that changed hands (memgpudrew) */
};

struct Refresh
{
	DImage*		dimage;
	Rectangle	r;
	Refresh*	next;
};

struct Refx
{
	Client*		client;
	DImage*		dimage;
};

struct DName
{
	char		*name;
	Client		*client;
	DImage*		dimage;
	int		vers;
};

struct FChar
{
	int		minx;	/* left edge of bits */
	int		maxx;	/* right edge of bits */
	uchar		miny;	/* first non-zero scan-line */
	uchar		maxy;	/* last non-zero scan-line + 1 */
	schar		left;	/* offset of baseline */
	uchar		width;	/* width of baseline */
};

/*
 * Reference counts in DImages:
 *	one per open by original client
 *	one per screen image or fill
 * 	one per image derived from this one by name
 */
struct DImage
{
	int		id;
	int		ref;
	char		*name;
	int		vers;
	Memimage*	image;
	int		ascent;
	int		nfchar;
	FChar*		fchar;
	int		prog;	/* a built-in program (builtins), or 0 */
	Memprog*	code;	/* what 'B' made of a buffer, or nil */
	u32int*		arg;	/* a program's args, float32s; 'U' sets them */
	DScreen*	dscreen;	/* 0 if not a window */
	DImage*		fromname;	/* image this one is derived from, by name */
	DImage*		next;
};

struct CScreen
{
	DScreen*	dscreen;
	CScreen*	next;
};

struct DScreen
{
	int		id;
	int		public;
	int		ref;
	DImage		*dimage;
	DImage		*dfill;
	Memscreen*	screen;
	Client*		owner;
	DScreen*	next;
};

/* a stream of video to decode, its messages read as they come */
struct Vstream
{
	QLock;
	Video;
	int	open;
	int	dead;		/* a bad message: where the next begins is lost */
	int	state;
	uchar	msg[Vmsgsz];
	uchar	*param;
	ulong	nparam, ndata;
	uchar	*p;		/* the part being read, */
	ulong	got, want;	/* and how much of it is here */
};

static	Draw		sdraw;
	QLock		drawlock;

static	Memimage	*screenimage;
static	DImage*		screendimage;
static	char		screenname[40];
static	int		screennameid;

static	Rectangle	flushrect;
static	int		waste;
static	DScreen*	dscreen;
extern	void		flushmemscreen(Rectangle);
	void		drawmesg(Client*, void*, int);
	void		drawuninstall(Client*, int);
	void		drawfreedimage(DImage*);
	Client*		drawclientofpath(ulong);
	DImage*		allocdimage(Memimage*);
static	void		videoclose(Vstream*);

static	char Enodrawimage[] =	"unknown id for draw image";
static	char Enodrawscreen[] =	"unknown id for draw screen";
static	char Eshortdraw[] =	"short draw message";
static	char Eshortread[] =	"draw read too short";
static	char Eimageexists[] =	"image id in use";
static	char Escreenexists[] =	"screen id in use";
static	char Edrawmem[] =	"image memory allocation failed";
static	char Ereadoutside[] =	"readimage outside image";
static	char Ewriteoutside[] =	"writeimage outside image";
static	char Enotfont[] =	"image not a font";
static	char Eindex[] =		"character index out of range";
static	char Enoclient[] =	"no such draw client";
static	char Enameused[] =	"image name in use";
static	char Enoname[] =	"no image with that name";
static	char Eoldname[] =	"named image no longer valid";
static	char Enamed[] = 	"image already has name";
static	char Ewrongname[] = 	"wrong name for image";
static	char Emisbuf[] =	"misused buffer";
static	char Ebaddepth[] =	"bad depth image";
static	char Ebadop[] =	"bad drawop";
static	char Ebadvertex[] =	"bad vertex";
static	char Ebadvbuf[] =	"bad vertex buffer";
static	char Ebadvindex[] =	"bad vertex index";
static	char Ebadprog[] =	"bad program";
static	char Ebadplanes[] =	"bad video planes";

static void
dlock(void)
{
	qlock(&drawlock);
}

static int
candlock(void)
{
	return canqlock(&drawlock);
}

static void
dunlock(void)
{
	qunlock(&drawlock);
}

static int
drawgen(Chan *c, char*, Dirtab*, int, int s, Dir *dp)
{
	int t;
	Qid q;
	ulong path;
	Client *cl;

	q.vers = 0;

	if(s == DEVDOTDOT){
		switch(QID(c->qid)){
		case Qtopdir:
		case Q2nd:
			mkqid(&q, Qtopdir, 0, QTDIR);
			devdir(c, q, "#i", 0, eve, 0500, dp);
			break;
		case Q3rd:
			dlock();
			cl = drawclientofpath(c->qid.path);
			if(cl == nil)
				strcpy(up->genbuf, "??");
			else
				sprint(up->genbuf, "%d", cl->clientid);
			dunlock();
			mkqid(&q, Q2nd, 0, QTDIR);
			devdir(c, q, up->genbuf, 0, eve, 0500, dp);
			break;
		default:
			panic("drawwalk %llux", c->qid.path);
		}
		return 1;
	}

	/*
	 * Top level directory contains the name of the device.
	 */
	t = QID(c->qid);
	switch(t){
	case Qtopdir:
		if(s == 0){
			mkqid(&q, Q2nd, 0, QTDIR);
			devdir(c, q, "draw", 0, eve, 0555, dp);
			return 1;
		}
		if(s == 1){
	case Qwinname:
			mkqid(&q, Qwinname, 0, QTFILE);
			devdir(c, q, "winname", 0, eve, 0444, dp);
			return 1;
		}
		return -1;
	}

	/*
	 * Second level contains "new" plus all the clients.
	 */
	switch(t){
	case Q2nd:
		if(s == 0){
	case Qnew:
			mkqid(&q, Qnew, 0, QTFILE);
			devdir(c, q, "new", 0, eve, 0666, dp);
			return 1;
		}
		dlock();
		if(s <= sdraw.nclient){
			cl = sdraw.client[s-1];
			if(cl == nil){
				dunlock();
				return 0;
			}
			sprint(up->genbuf, "%d", cl->clientid);
			dunlock();
			mkqid(&q, (s<<QSHIFT)|Q3rd, 0, QTDIR);
			devdir(c, q, up->genbuf, 0, eve, 0555, dp);
			return 1;
		}
		dunlock();
		return -1;
	}

	/*
	 * Third level.
	 */
	path = c->qid.path&~((1<<QSHIFT)-1);	/* slot component */
	q.vers = c->qid.vers;
	q.type = QTFILE;
	switch(s){
	case 0:
		q.path = path|Qcolormap;
		devdir(c, q, "colormap", 0, eve, 0600, dp);
		break;
	case 1:
		q.path = path|Qctl;
		devdir(c, q, "ctl", 0, eve, 0600, dp);
		break;
	case 2:
		q.path = path|Qdata;
		devdir(c, q, "data", 0, eve, 0600, dp);
		break;
	case 3:
		q.path = path|Qrefresh;
		devdir(c, q, "refresh", 0, eve, 0400, dp);
		break;
	case 4:
		q.path = path|Qvblank;
		devdir(c, q, "vblank", 0, eve, 0400, dp);
		break;
	case 5:
		q.path = path|Qvideo;
		devdir(c, q, "video", 0, eve, 0600, dp);
		break;
	case 6:
		q.path = path|Qstats;
		devdir(c, q, "drawstats", 0, eve, 0400, dp);
		break;
	default:
		return -1;
	}
	return 1;
}

static
int
drawrefactive(void *a)
{
	Client *c;

	c = a;
	return c->refreshme || c->refresh!=0;
}

static
void
drawrefreshscreen(DImage *l, Client *client)
{
	while(l != nil && l->dscreen == nil)
		l = l->fromname;
	if(l != nil && l->dscreen->owner != client)
		l->dscreen->owner->refreshme = 1;
}

static
void
drawrefresh(Memimage*, Rectangle r, void *v)
{
	Refx *x;
	DImage *d;
	Client *c;
	Refresh *ref;

	if(v == 0)
		return;
	x = v;
	c = x->client;
	d = x->dimage;
	for(ref=c->refresh; ref; ref=ref->next)
		if(ref->dimage == d){
			combinerect(&ref->r, r);
			return;
		}
	ref = malloc(sizeof(Refresh));
	if(ref){
		ref->dimage = d;
		ref->r = r;
		ref->next = c->refresh;
		c->refresh = ref;
	}
}

static void
addflush(Rectangle r)
{
	int abb, ar, anbb;
	Rectangle nbb;

	if(sdraw.softscreen==0 || screenimage == nil || !rectclip(&r, screenimage->r))
		return;
	if(flushrect.min.x >= flushrect.max.x){
		flushrect = r;
		waste = 0;
		return;
	}
	nbb = flushrect;
	combinerect(&nbb, r);
	ar = Dx(r)*Dy(r);
	abb = Dx(flushrect)*Dy(flushrect);
	anbb = Dx(nbb)*Dy(nbb);
	/*
	 * Area of new waste is area of new bb minus area of old bb,
	 * less the area of the new segment, which we assume is not waste.
	 * This could be negative, but that's OK.
	 */
	waste += anbb-abb - ar;
	if(waste < 0)
		waste = 0;
	/*
	 * absorb if:
	 *	total area is small
	 *	waste is less than half total area
	 * 	rectangles touch
	 */
	if(anbb<=1024 || waste*2<anbb || rectXrect(flushrect, r)){
		flushrect = nbb;
		return;
	}
	/* emit current state */
	if(flushrect.min.x < flushrect.max.x)
		flushmemscreen(flushrect);
	flushrect = r;
	waste = 0;
}


/*
 * Compositing, for a screen whose window system asks for it with 'K'.
 * A layer of devdraw's own, the cover, is kept in front of the
 * screen's windows and never drawn, so all drawing in them goes to
 * their backing store.  At flush, the damaged part of the screen is
 * made again from the fill and the windows, back to front: each
 * marked with 'k' gets a shadow and rounded corners, sliced from
 * images the window system made once and handed over, and the
 * corners of its border drawn over it from another such image, so
 * what a program draws in its corners does not show there.  A bar
 * along the top casts its own shadow, down only, from a column
 * image replicated across.  Nothing is allocated here per window or
 * per flush.
 */
typedef struct Comp Comp;
typedef struct Deco Deco;

enum
{
	Plain,		/* square, no shadow */
	Shadow,		/* rounded, the shadow of windows */
	Topshadow,	/* rounded, the shadow of the top window */
	Barshadow,	/* square, a shadow below it only, under every window */
	Floatbar,	/* as Barshadow, its shadow over what is under it */
	Fullscreen,	/* square, no shadow, its border never shown */
	Nshadow	= 3,
	Ndeco	= 128,
};

struct Deco
{
	Memimage	*l;
	int		how;
	DImage		*edge;	/* 2r×2r: the border's corners, over the window's */
};

struct Comp
{
	DScreen		*ds;
	Memimage	*cover;
	DImage		*mask;		/* GREY8 2r×2r: a disc; its quarters are the corners */
	DImage		*shadow[Nshadow];	/* Shadow, Topshadow, Barshadow */
	int		margin;		/* how far shadows reach out of a window */
	Rectangle	damage;
	ulong		hold;		/* not put up until then (ms), if not 0 */
	Memimage	*holdl;		/* or until a client of this window flushes */
	Client		*holder;	/* that is not this one, which held it */
	Deco		deco[Ndeco];
	int		ndeco;
	Comp		*next;
};

extern	Rectangle	mousedisp[4];	/* the monitors' parts of the screen: devmouse.c */
extern	int	nmousedisp;

static	Comp	*comps;
static	void	addflush(Rectangle);
static	void	compfree(Comp*);
static	Comp*	compof(Memscreen*);
void	(*drawscreengone)(void);	/* the screen's driver: no window system on it now */
	DImage*	drawlookup(Client*, int, int);

/* whether a window system has its screen on the display; with drawlock held */
int
drawscreenused(void)
{
	DScreen *ds;

	if(screenimage == nil)
		return 0;
	for(ds=dscreen; ds!=nil; ds=ds->next)
		if(ds->screen->image->layer == nil && ds->screen->image->data == screenimage->data)
			return 1;
	return 0;
}

/* whether a client other than cl has its screen on the display; with drawlock held */
static int
drawscreenother(Client *cl)
{
	DScreen *ds;

	if(screenimage == nil)
		return 0;
	for(ds=dscreen; ds!=nil; ds=ds->next)
		if(ds->owner != cl && ds->screen->image->layer == nil
		&& ds->screen->image->data == screenimage->data)
			return 1;
	return 0;
}

/*
 * the client that made a screen on the display is gone, its window
 * system with it: the windows its programs still hold are put off
 * the display, not composed, and the whole screen is the console's
 */
static void
drawwsysgone(Client *cl)
{
	CScreen *cs;
	DScreen *ds;
	Memscreen *s;
	Memimage *l;
	Comp *c;
	Point far;
	int n;

	for(cs=cl->cscreen; cs!=nil; cs=cs->next){
		ds = cs->dscreen;
		s = ds->screen;
		if(ds->owner != cl || screenimage == nil || s->image->layer != nil
		|| s->image->data != screenimage->data)
			continue;
		if((c = compof(s)) != nil)
			compfree(c);
		far = addpt(s->image->r.max, Pt(Dx(s->image->r), Dy(s->image->r)));
		n = 0;
		for(l=s->frontmost; l!=nil; l=l->layer->rear)
			n++;
		while(n-- > 0 && (l = s->rearmost) != nil)
			memlorigin(l, l->r.min, far);
		/*
		 * a program run outside a window system that is still on
		 * the display: no console, drawfreedscreen has that one
		 * show again what this covered
		 */
		if(drawscreenother(cl))
			continue;
		if(drawscreengone != nil)
			drawscreengone();
	}
}

/* whether the client has image i, a window it was given by name */
static int
drawhas(Client *cl, Memimage *i)
{
	DImage *d;
	int k;

	for(k=0; k<NHASH; k++)
		for(d=cl->dimage[k]; d!=nil; d=d->next)
			if(d->image == i)
				return 1;
	return 0;
}

static Comp*
compof(Memscreen *s)
{
	Comp *c;

	for(c=comps; c!=nil; c=c->next)
		if(c->ds->screen == s)
			return c;
	return nil;
}

static void
compdamage(Comp *c, Rectangle r)
{
	if(c->damage.min.x >= c->damage.max.x)
		c->damage = r;
	else
		combinerect(&c->damage, r);
}

/* a window behind the cover filled with val: its backing store only */
static void
compfill(Memimage *l, ulong val)
{
	static Memimage *paint;

	if(paint == nil){
		paint = allocmemimage(Rect(0, 0, 1, 1), RGBA32);
		if(paint == nil)
			return;
		paint->flags |= Frepl;
		paint->clipr = Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF);
	}
	memfillcolor(paint, val);
	memdraw(l, l->r, paint, ZP, nil, ZP, S);
}

/*
 * windows lp[0..n) to just behind the cover, lp[0] in front.  Behind
 * it every window is in its backing store, so this only reorders:
 * memltofrontn would put each in front of the cover for a moment and
 * paint it on the screen, square, where a hold would leave it shown.
 */
static void
compbehind(Comp *c, Memimage **lp, int n)
{
	Memscreen *s;
	Memimage *i, *cv;
	Memlayer *l;

	cv = c->cover;
	s = cv->layer->screen;
	while(--n >= 0){
		i = lp[n];
		l = i->layer;
		if(i == cv || l->front == cv)
			continue;
		if(l->front == nil)
			s->frontmost = l->rear;
		else
			l->front->layer->rear = l->rear;
		if(l->rear == nil)
			s->rearmost = l->front;
		else
			l->rear->layer->front = l->front;
		l->front = cv;
		l->rear = cv->layer->rear;
		if(l->rear == nil)
			s->rearmost = i;
		else
			l->rear->layer->front = i;
		cv->layer->rear = i;
	}
	_memlsetclear(s);
}

/*
 * memlorigin for a window behind the cover: the same move, to just
 * behind it, without painting the screen
 */
static int
comporigin(Comp *c, Memimage *i, Point log, Point scr)
{
	Memlayer *l;
	Memimage *nsave;
	Point delta;

	l = i->layer;
	if(eqpt(log, i->r.min) && eqpt(scr, l->screenr.min))
		return 0;
	if(!eqpt(log, i->r.min) && l->save != nil){
		nsave = allocmemimage(rectaddpt(l->save->r, subpt(log, i->r.min)), i->chan);
		if(nsave == nil)
			return -1;
		memimagedraw(nsave, nsave->r, l->save, l->save->r.min, nil, ZP, S);
		freememimage(l->save);
		l->save = nsave;
	}
	delta = subpt(log, i->r.min);
	i->r = rectaddpt(i->r, delta);
	i->clipr = rectaddpt(i->clipr, delta);
	l->screenr = rectaddpt(l->screenr, subpt(scr, l->screenr.min));
	l->delta = subpt(scr, i->r.min);
	compbehind(c, &i, 1);
	return 1;
}

static Deco*
decoof(Comp *c, Memimage *l)
{
	Deco *d;

	for(d=c->deco; d<c->deco+c->ndeco; d++)
		if(d->l == l)
			return d;
	return nil;
}

static int
howof(Comp *c, Memimage *l)
{
	Deco *d;

	d = decoof(c, l);
	if(d == nil)
		return Plain;
	return d->how;
}

static Memimage*
edgeof(Comp *c, Memimage *l)
{
	Deco *d;

	d = decoof(c, l);
	if(d == nil || d->edge == nil)
		return nil;
	return d->edge->image;
}

/* what a layer covers on the screen, its shadow included */
static Rectangle
extent(Comp *c, Memimage *l)
{
	Rectangle r;

	switch(howof(c, l)){
	case Plain:
		return l->layer->screenr;
	case Fullscreen:
		return insetrect(l->layer->screenr, Borderwidth);
	case Barshadow:
	case Floatbar:
		r = l->layer->screenr;
		if(c->shadow[Barshadow-Shadow] != nil)
			r.max.y += Dy(c->shadow[Barshadow-Shadow]->image->r);
		return r;
	}
	return insetrect(l->layer->screenr, -c->margin);
}

static void
compdeco(Comp *c, Memimage *l, int how, DImage *edge)
{
	Deco *d;
	DImage *old;

	d = decoof(c, l);
	if(d != nil && d->how == how && d->edge == edge)
		return;
	compdamage(c, extent(c, l));
	if(how == Plain){
		if(d != nil){
			old = d->edge;
			*d = c->deco[--c->ndeco];
			if(old != nil)
				drawfreedimage(old);
		}
		return;
	}
	if(d == nil){
		if(c->ndeco == Ndeco)
			return;
		d = &c->deco[c->ndeco++];
		d->l = l;
		d->edge = nil;
	}
	d->how = how;
	if(edge != nil)
		edge->ref++;
	if(d->edge != nil)
		drawfreedimage(d->edge);
	d->edge = edge;
	compdamage(c, extent(c, l));
}

/* draw the part of d inside clip, from sp in src through mp in mask */
static void
piece(Memimage *dst, Rectangle clip, Rectangle d, Memimage *src, Point sp, Memimage *mask, Point mp, int op)
{
	Rectangle r;

	r = d;
	if(!rectclip(&r, clip))
		return;
	sp = addpt(sp, subpt(r.min, d.min));
	mp = addpt(mp, subpt(r.min, d.min));
	memdraw(dst, r, src, sp, mask, mp, op);
}

/*
 * The shadow image is that of a model window [0,n)×[0,n): its
 * rectangle is the model's, out by o on every side and down by dy.
 * Its corners, k a side inside the model, with k the larger of o
 * and the corner radius rc, are drawn at a window's corners (less,
 * where the window is too small), and the middle repeated along the
 * edges a tile at a time; the middle is under the window.
 */
static void
shadowin(Memimage *dst, Rectangle clip, Rectangle R, Memimage *s, int rc)
{
	int o, n, dy, k, t, x, y, w, l, r, u, b, top, bot;

	o = -s->r.min.x;
	n = s->r.max.x - o;
	dy = s->r.min.y + o;
	k = o > rc? o : rc;
	t = n - 2*k;
	if(t <= 0 || Dx(R) <= 0 || Dy(R) <= 0)
		return;
	l = k < Dx(R)/2? k : Dx(R)/2;
	r = k < Dx(R)-l? k : Dx(R)-l;
	u = k < Dy(R)/2? k : Dy(R)/2;
	b = k < Dy(R)-u? k : Dy(R)-u;
	top = R.min.y - o + dy;
	bot = R.max.y + o + dy;
	piece(dst, clip, Rect(R.min.x-o, top, R.min.x+l, R.min.y+u+dy), s, Pt(-o, -o+dy), memopaque, ZP, SoverD);
	piece(dst, clip, Rect(R.max.x-r, top, R.max.x+o, R.min.y+u+dy), s, Pt(n-r, -o+dy), memopaque, ZP, SoverD);
	piece(dst, clip, Rect(R.min.x-o, R.max.y-b+dy, R.min.x+l, bot), s, Pt(-o, n-b+dy), memopaque, ZP, SoverD);
	piece(dst, clip, Rect(R.max.x-r, R.max.y-b+dy, R.max.x+o, bot), s, Pt(n-r, n-b+dy), memopaque, ZP, SoverD);
	for(x=R.min.x+l; x<R.max.x-r; x+=t){
		w = R.max.x-r - x;
		if(w > t)
			w = t;
		piece(dst, clip, Rect(x, top, x+w, R.min.y+u+dy), s, Pt(k, -o+dy), memopaque, ZP, SoverD);
		piece(dst, clip, Rect(x, R.max.y-b+dy, x+w, bot), s, Pt(k, n-b+dy), memopaque, ZP, SoverD);
	}
	for(y=R.min.y+u+dy; y<R.max.y-b+dy; y+=t){
		w = R.max.y-b+dy - y;
		if(w > t)
			w = t;
		piece(dst, clip, Rect(R.min.x-o, y, R.min.x+l, y+w), s, Pt(-o, k+dy), memopaque, ZP, SoverD);
		piece(dst, clip, Rect(R.max.x-r, y, R.max.x+o, y+w), s, Pt(n-r, k+dy), memopaque, ZP, SoverD);
	}
}

/*
 * the window covers its shadow but at its corners, where its mask
 * lets it show: the shadow only round the window and in its corner
 * squares, blended nowhere the window then hides
 */
static void
drawshadow(Memimage *dst, Rectangle clip, Rectangle R, Memimage *s, int rc)
{
	Rectangle a[8], e;
	int i, o;

	o = -s->r.min.x + abs(s->r.min.y - s->r.min.x);
	e = insetrect(R, -o);
	a[0] = Rect(e.min.x, e.min.y, e.max.x, R.min.y);
	a[1] = Rect(e.min.x, R.max.y, e.max.x, e.max.y);
	a[2] = Rect(e.min.x, R.min.y, R.min.x, R.max.y);
	a[3] = Rect(R.max.x, R.min.y, e.max.x, R.max.y);
	a[4] = Rect(R.min.x, R.min.y, R.min.x+rc, R.min.y+rc);
	a[5] = Rect(R.max.x-rc, R.min.y, R.max.x, R.min.y+rc);
	a[6] = Rect(R.min.x, R.max.y-rc, R.min.x+rc, R.max.y);
	a[7] = Rect(R.max.x-rc, R.max.y-rc, R.max.x, R.max.y);
	for(i=0; i<nelem(a); i++)
		if(rectclip(&a[i], clip))
			shadowin(dst, a[i], R, s, rc);
}

/*
 * on a screen extended over several monitors a window's shadow
 * stays on those the window is on
 */
static void
dispshadow(Memimage *dst, Rectangle clip, Rectangle R, Memimage *s, int rc)
{
	Rectangle r;
	int i, j, n;

	n = nmousedisp;
	if(n > nelem(mousedisp))
		n = nelem(mousedisp);
	/* one over another would get the shadow twice */
	for(i=0; i<n; i++)
		for(j=0; j<i; j++)
			if(rectXrect(mousedisp[i], mousedisp[j]))
				n = 0;
	if(n == 0){
		drawshadow(dst, clip, R, s, rc);
		return;
	}
	for(i=0; i<n; i++){
		r = clip;
		if(rectXrect(R, mousedisp[i]) && rectclip(&r, mousedisp[i]))
			drawshadow(dst, r, R, s, rc);
	}
}

/* the radius of l's corners, 0 if square */
static int
roundof(Comp *c, Memimage *l)
{
	switch(howof(c, l)){
	case Shadow:
	case Topshadow:
		if(c->mask != nil)
			return Dx(c->mask->image->r)/2;
	}
	return 0;
}

/*
 * whether l, drawn opaque, hides all of r: inside it but for its
 * corner squares, which its mask may let through
 */
static int
hides(Comp *c, Memimage *l, Rectangle r)
{
	Rectangle R;
	int rc;

	if(l->layer->save == nil)
		return 0;
	R = l->layer->screenr;
	if(howof(c, l) == Fullscreen)
		R = insetrect(R, Borderwidth);
	rc = roundof(c, l);
	return rectinrect(r, Rect(R.min.x+rc, R.min.y, R.max.x-rc, R.max.y))
		|| rectinrect(r, Rect(R.min.x, R.min.y+rc, R.max.x, R.max.y-rc));
}

/*
 * a window from its backing store, its corners through the mask,
 * and over them the corners of its border, from e
 */
static void
drawlayer(Memimage *dst, Rectangle clip, Memimage *l, Memimage *m, Memimage *e)
{
	Memlayer *ly;
	Memimage *sv;
	Rectangle R;
	Point d;
	int rc;

	ly = l->layer;
	sv = ly->save;
	if(sv == nil)
		return;
	R = ly->screenr;
	d = ly->delta;
	rc = 0;
	if(m != nil)
		rc = Dx(m->r)/2;
	if(rc == 0 || Dx(R) < 2*rc || Dy(R) < 2*rc){
		piece(dst, clip, R, sv, subpt(R.min, d), memopaque, ZP, S);
		return;
	}
	piece(dst, clip, Rect(R.min.x+rc, R.min.y, R.max.x-rc, R.min.y+rc), sv, subpt(Pt(R.min.x+rc, R.min.y), d), memopaque, ZP, S);
	piece(dst, clip, Rect(R.min.x, R.min.y+rc, R.max.x, R.max.y-rc), sv, subpt(Pt(R.min.x, R.min.y+rc), d), memopaque, ZP, S);
	piece(dst, clip, Rect(R.min.x+rc, R.max.y-rc, R.max.x-rc, R.max.y), sv, subpt(Pt(R.min.x+rc, R.max.y-rc), d), memopaque, ZP, S);
	piece(dst, clip, Rect(R.min.x, R.min.y, R.min.x+rc, R.min.y+rc), sv, subpt(R.min, d), m, m->r.min, SoverD);
	piece(dst, clip, Rect(R.max.x-rc, R.min.y, R.max.x, R.min.y+rc), sv, subpt(Pt(R.max.x-rc, R.min.y), d), m, addpt(m->r.min, Pt(rc, 0)), SoverD);
	piece(dst, clip, Rect(R.min.x, R.max.y-rc, R.min.x+rc, R.max.y), sv, subpt(Pt(R.min.x, R.max.y-rc), d), m, addpt(m->r.min, Pt(0, rc)), SoverD);
	piece(dst, clip, Rect(R.max.x-rc, R.max.y-rc, R.max.x, R.max.y), sv, subpt(Pt(R.max.x-rc, R.max.y-rc), d), m, addpt(m->r.min, Pt(rc, rc)), SoverD);
	if(e == nil || Dx(e->r) != 2*rc || Dy(e->r) != 2*rc)
		return;
	piece(dst, clip, Rect(R.min.x, R.min.y, R.min.x+rc, R.min.y+rc), e, e->r.min, m, m->r.min, SoverD);
	piece(dst, clip, Rect(R.max.x-rc, R.min.y, R.max.x, R.min.y+rc), e, addpt(e->r.min, Pt(rc, 0)), m, addpt(m->r.min, Pt(rc, 0)), SoverD);
	piece(dst, clip, Rect(R.min.x, R.max.y-rc, R.min.x+rc, R.max.y), e, addpt(e->r.min, Pt(0, rc)), m, addpt(m->r.min, Pt(0, rc)), SoverD);
	piece(dst, clip, Rect(R.max.x-rc, R.max.y-rc, R.max.x, R.max.y), e, addpt(e->r.min, Pt(rc, rc)), m, addpt(m->r.min, Pt(rc, rc)), SoverD);
}

/* a bar's shadow, down from under layer l */
static void
barshadow(Memimage *dst, Rectangle clip, Memimage *l, Memimage *sh)
{
	Rectangle R;

	R = l->layer->screenr;
	piece(dst, clip, Rect(R.min.x, R.max.y, R.max.x, R.max.y+Dy(sh->r)), sh, sh->r.min, memopaque, ZP, SoverD);
}

/*
 * make r of the screen again in dst, which is the screen or an image
 * in its coordinates, leaving out layer skip and, if nobar, the bars'
 * shadows.  A bar's shadow falls on the backdrop, under every window;
 * a floating bar's, over what is under it.
 */
static void
compose1(Comp *c, Memimage *dst, Rectangle r, Memimage *skip, int nobar)
{
	Memscreen *s;
	Memimage *l, *f, *m, *sh, *bsh;
	Rectangle R;
	int how;

	s = c->ds->screen;
	if(r.min.x >= r.max.x || r.min.y >= r.max.y)
		return;
	m = nil;
	if(c->mask != nil)
		m = c->mask->image;
	bsh = nil;
	if(c->shadow[Barshadow-Shadow] != nil && !nobar)
		bsh = c->shadow[Barshadow-Shadow]->image;
	/* from the frontmost window that hides all of r, if one does */
	for(f=s->frontmost; f!=nil; f=f->layer->rear)
		if(f != c->cover && f != skip && hides(c, f, r))
			break;
	if(f == nil){
		piece(dst, r, r, s->fill!=nil? s->fill : memwhite, r.min, memopaque, ZP, S);
		if(bsh != nil)
			for(l=s->rearmost; l!=nil; l=l->layer->front)
				if(l != c->cover && l != skip && howof(c, l) == Barshadow)
					barshadow(dst, r, l, bsh);
		f = s->rearmost;
	}
	for(l=f; l!=nil; l=l->layer->front){
		if(l == c->cover || l == skip)
			continue;
		how = howof(c, l);
		switch(how){
		case Floatbar:
			if(bsh != nil)
				barshadow(dst, r, l, bsh);
			/* fall through */
		case Plain:
		case Barshadow:
			drawlayer(dst, r, l, nil, nil);
			continue;
		case Fullscreen:
			/* past its screen's edge it may be over another one */
			R = r;
			if(rectclip(&R, insetrect(l->layer->screenr, Borderwidth)))
				drawlayer(dst, R, l, nil, nil);
			continue;
		}
		sh = nil;
		if(c->shadow[how-Shadow] != nil)
			sh = c->shadow[how-Shadow]->image;
		if(sh != nil)
			dispshadow(dst, r, l->layer->screenr, sh, m!=nil? Dx(m->r)/2 : 0);
		drawlayer(dst, r, l, m, edgeof(c, l));
	}
}

static int
min(int a, int b)
{
	return a < b? a : b;
}

static int
max(int a, int b)
{
	return a > b? a : b;
}

/*
 * r inside a round window but over its corner squares, as what a
 * program draws in it inside its border is: the window's corners and
 * the bands between them made apart, so all but the corners comes
 * from the window alone
 */
static void
composeinto(Comp *c, Memimage *dst, Rectangle r, Memimage *skip, int nobar)
{
	Memscreen *s;
	Memimage *f;
	Rectangle R;
	int rc, x0, x1, y0, y1;

	s = c->ds->screen;
	if(!rectclip(&r, s->image->r) || !rectclip(&r, dst->r))
		return;
	for(f=s->frontmost; f!=nil; f=f->layer->rear)
		if(f != c->cover && f != skip && f->layer->save != nil && rectinrect(r, f->layer->screenr))
			break;
	if(f == nil || hides(c, f, r) || (rc = roundof(c, f)) == 0){
		compose1(c, dst, r, skip, nobar);
		return;
	}
	R = f->layer->screenr;
	x0 = R.min.x+rc;
	x1 = R.max.x-rc;
	y0 = R.min.y+rc;
	y1 = R.max.y-rc;
	compose1(c, dst, Rect(r.min.x, max(r.min.y, y0), r.max.x, min(r.max.y, y1)), skip, nobar);
	compose1(c, dst, Rect(max(r.min.x, x0), r.min.y, min(r.max.x, x1), min(r.max.y, y0)), skip, nobar);
	compose1(c, dst, Rect(max(r.min.x, x0), max(r.min.y, y1), min(r.max.x, x1), r.max.y), skip, nobar);
	compose1(c, dst, Rect(r.min.x, r.min.y, min(r.max.x, x0), min(r.max.y, y0)), skip, nobar);
	compose1(c, dst, Rect(max(r.min.x, x1), r.min.y, r.max.x, min(r.max.y, y0)), skip, nobar);
	compose1(c, dst, Rect(r.min.x, max(r.min.y, y1), min(r.max.x, x0), r.max.y), skip, nobar);
	compose1(c, dst, Rect(max(r.min.x, x1), max(r.min.y, y1), r.max.x, r.max.y), skip, nobar);
}

/*
 * a screen in the framebuffer, itself or as a window of the boot
 * screen, is made in RAM and r copied out, so the fill and what is
 * under a window never show
 */
static void
compose(Comp *c, Rectangle r)
{
	static Memimage *ram;
	Memimage *i;

	i = c->ds->screen->image;
	if(sdraw.softscreen || screenimage == nil || i->data != screenimage->data){
		composeinto(c, i, r, nil, 0);
		return;
	}
	if(!rectclip(&r, i->r))
		return;
	if(ram == nil || !eqrect(ram->r, i->r) || ram->chan != i->chan){
		if(ram != nil)
			freememimage(ram);
		ram = allocmemimage(i->r, i->chan);
		if(ram == nil){
			composeinto(c, i, r, nil, 0);
			return;
		}
	}
	composeinto(c, ram, r, nil, 0);
	memimagedraw(i, r, ram, r.min, nil, ZP, S);
}

static void
compflush(void)
{
	Comp *c;
	Rectangle r;
	Memimage *i;
	Memlayer *l;

	for(c=comps; c!=nil; c=c->next){
		r = c->damage;
		if(r.min.x >= r.max.x)
			continue;
		if(c->hold != 0){
			if((long)(c->hold - TK2MS(MACHP(0)->ticks)) > 0)
				continue;
			c->hold = 0;
		}
		c->damage = Rect(0, 0, 0, 0);
		compose(c, r);
		/* up to the display */
		i = c->ds->screen->image;
		if(screenimage == nil || i->data != screenimage->data)
			continue;
		for(l=i->layer; l!=nil; l=l->screen->image->layer)
			r = rectaddpt(r, l->delta);
		addflush(r);
	}
}

static DImage*
compimage(Client *client, int id)
{
	DImage *d;

	if(id == 0)
		return nil;
	d = drawlookup(client, id, 1);
	if(d == nil)
		error(Enodrawimage);
	return d;
}

static void
compfree(Comp *c)
{
	Comp **cp;
	int i;

	for(cp=&comps; *cp!=nil; cp=&(*cp)->next)
		if(*cp == c){
			*cp = c->next;
			break;
		}
	memldelete(c->cover);	/* shows the windows, square */
	addflush(c->ds->screen->image->r);
	for(i=0; i<c->ndeco; i++)
		if(c->deco[i].edge != nil)
			drawfreedimage(c->deco[i].edge);
	if(c->mask != nil)
		drawfreedimage(c->mask);
	for(i=0; i<Nshadow; i++)
		if(c->shadow[i] != nil)
			drawfreedimage(c->shadow[i]);
	free(c);
}

/*
 * 'K': compose screen ds with corner mask and shadow images
 * (ids of the client's, 0 for none); all 0 stops it.  The bar's
 * shadow is a replicated column, its top under the bar's bottom.
 */
static void
compset(Client *client, DScreen *ds, int maskid, int shid, int topid, int barid)
{
	DImage *mask, *sh[Nshadow], *d;
	Memscreen *s;
	Comp *c;
	int i, o, dy;

	s = ds->screen;
	c = compof(s);
	if(maskid == 0 && shid == 0 && topid == 0 && barid == 0){
		if(c != nil)
			compfree(c);
		return;
	}
	mask = compimage(client, maskid);
	sh[0] = compimage(client, shid);
	sh[1] = compimage(client, topid);
	sh[2] = compimage(client, barid);
	if(sh[2] != nil && (sh[2]->image->flags&Frepl) == 0)
		error("bar shadow not replicated");
	if(mask != nil && (mask->image->depth != 8 || Dx(mask->image->r) != Dy(mask->image->r)))
		error("bad corner mask");
	if(c == nil){
		c = malloc(sizeof(Comp));
		if(c == nil)
			error(Enomem);
		c->cover = memlalloc(s, s->image->r, memlnorefresh, nil, DNofill);
		if(c->cover == nil){
			free(c);
			error(Edrawmem);
		}
		c->ds = ds;
		c->next = comps;
		comps = c;
	}
	if(mask != nil)
		mask->ref++;
	if(c->mask != nil)
		drawfreedimage(c->mask);
	c->mask = mask;
	c->margin = 0;
	for(i=0; i<Nshadow; i++){
		d = sh[i];
		if(d != nil && i == Barshadow-Shadow)
			d->ref++;
		else if(d != nil){
			d->ref++;
			o = -d->image->r.min.x;
			dy = d->image->r.min.y + o;
			if(dy < 0)
				dy = -dy;
			if(o+dy > c->margin)
				c->margin = o+dy;
		}
		if(c->shadow[i] != nil)
			drawfreedimage(c->shadow[i]);
		c->shadow[i] = d;
	}
	compdamage(c, s->image->r);
}

static
void
dstflush(int dstid, Memimage *dst, Rectangle r)
{
	Memlayer *l;
	Comp *c;

	/* drawing under a composed screen's windows: compose them over it again */
	for(c=comps; c!=nil; c=c->next)
		if(dst != nil && dst == c->ds->screen->image)
			compdamage(c, r);
	if(dstid == 0){
		combinerect(&flushrect, r);
		return;
	}
	if(screenimage == nil || dst == nil || (l = dst->layer) == nil)
		return;
	do{
		if(comps != nil && (c = compof(l->screen)) != nil)
			compdamage(c, rectaddpt(r, l->delta));
		if(l->screen->image->data != screenimage->data)
			return;
		r = rectaddpt(r, l->delta);
		l = l->screen->image->layer;
	}while(l);
	addflush(r);
}

/* sends the GPU what its driver has queued, before the screen is shown */
void (*gpuflush)(void);

void
drawflush(void)
{
	compflush();
	if(gpuflush != nil)
		gpuflush();
	if(screenimage && flushrect.min.x < flushrect.max.x)
		flushmemscreen(flushrect);
	flushrect = Rect(10000, 10000, -10000, -10000);
}

static
int
drawcmp(char *a, char *b, int n)
{
	if(strlen(a) != n)
		return 1;
	return memcmp(a, b, n);
}

DName*
drawlookupname(int n, char *str)
{
	DName *name, *ename;

	name = sdraw.name;
	ename = &name[sdraw.nname];
	for(; name<ename; name++)
		if(drawcmp(name->name, str, n) == 0)
			return name;
	return 0;
}

int
drawgoodname(DImage *d)
{
	DName *n;

	/* if window, validate the screen's own images */
	if(d->dscreen)
		if(drawgoodname(d->dscreen->dimage) == 0
		|| drawgoodname(d->dscreen->dfill) == 0)
			return 0;
	if(d->name == nil)
		return 1;
	n = drawlookupname(strlen(d->name), d->name);
	if(n==nil || n->vers!=d->vers)
		return 0;
	return 1;
}

DImage*
drawlookup(Client *client, int id, int checkname)
{
	DImage *d;

	d = client->dimage[id&HASHMASK];
	while(d){
		if(d->id == id){
			if(checkname && !drawgoodname(d))
				error(Eoldname);
			return d;
		}
		d = d->next;
	}
	return 0;
}

DScreen*
drawlookupdscreen(int id)
{
	DScreen *s;

	s = dscreen;
	while(s){
		if(s->id == id)
			return s;
		s = s->next;
	}
	return 0;
}

DScreen*
drawlookupscreen(Client *client, int id, CScreen **cs)
{
	CScreen *s;

	s = client->cscreen;
	while(s){
		if(s->dscreen->id == id){
			*cs = s;
			return s->dscreen;
		}
		s = s->next;
	}
	error(Enodrawscreen);
}

DImage*
allocdimage(Memimage *i)
{
	DImage *d;

	d = malloc(sizeof(DImage));
	if(d == 0)
		return 0;
	d->ref = 1;
	d->name = 0;
	d->vers = 0;
	d->image = i;
	d->dscreen = 0;
	d->nfchar = 0;
	d->fchar = 0;
	d->prog = 0;
	d->code = 0;
	d->arg = 0;
	d->fromname = 0;
	return d;
}

Memimage*
drawinstall(Client *client, int id, Memimage *i, DScreen *dscreen)
{
	DImage *d;

	d = allocdimage(i);
	if(d == 0)
		return 0;
	d->id = id;
	d->dscreen = dscreen;
	d->next = client->dimage[id&HASHMASK];
	client->dimage[id&HASHMASK] = d;
	return i;
}

Memscreen*
drawinstallscreen(Client *client, DScreen *d, int id, DImage *dimage, DImage *dfill, int public)
{
	Memscreen *s;
	CScreen *c;

	c = malloc(sizeof(CScreen));
	if(dimage && dimage->image && dimage->image->chan == 0)
		panic("bad image %p in drawinstallscreen", dimage->image);

	if(c == 0)
		return 0;
	if(d == 0){
		d = malloc(sizeof(DScreen));
		if(d == 0){
			free(c);
			return 0;
		}
		s = malloc(sizeof(Memscreen));
		if(s == 0){
			free(c);
			free(d);
			return 0;
		}
		s->frontmost = 0;
		s->rearmost = 0;
		d->dimage = dimage;
		if(dimage){
			s->image = dimage->image;
			dimage->ref++;
		}
		d->dfill = dfill;
		if(dfill){
			s->fill = dfill->image;
			dfill->ref++;
		}
		d->ref = 0;
		d->id = id;
		d->screen = s;
		d->public = public;
		d->next = dscreen;
		d->owner = client;
		dscreen = d;
	}
	c->dscreen = d;
	d->ref++;
	c->next = client->cscreen;
	client->cscreen = c;
	return d->screen;
}

void
drawdelname(DName *name)
{
	int i;

	free(name->name);
	i = name-sdraw.name;
	memmove(name, name+1, (sdraw.nname-(i+1))*sizeof(DName));
	sdraw.nname--;
}

void
drawfreedscreen(DScreen *this)
{
	DScreen *ds, *next;
	Comp *c;

	this->ref--;
	if(this->ref < 0)
		print("negative ref in drawfreedscreen\n");
	if(this->ref > 0)
		return;
	ds = dscreen;
	if(ds == this){
		dscreen = this->next;
		goto Found;
	}
	while((next = ds->next) != nil){
		if(next == this){
			ds->next = this->next;
			goto Found;
		}
		ds = next;
	}
	error(Enodrawimage);

    Found:
	if((c = compof(this->screen)) != nil)
		compfree(c);
	/*
	 * a window system's screen on the display gone: the console's
	 * again, unless another screen is on it (a window system
	 * making its screen anew after a resize, or the one this was
	 * drawn over: composed, it shows again what this covered)
	 */
	if(screenimage != nil && this->screen->image->layer == nil
	&& this->screen->image->data == screenimage->data){
		if(drawscreenused()){
			for(c=comps; c!=nil; c=c->next)
				if(c->ds->screen->image->data == screenimage->data)
					compdamage(c, this->screen->image->r);
		}else if(drawscreengone != nil)
			drawscreengone();
	}
	if(this->dimage)
		drawfreedimage(this->dimage);
	if(this->dfill)
		drawfreedimage(this->dfill);
	free(this->screen);
	free(this);
}

/*
 * take a window off its screen's front to rear list without the
 * graphics of memldelete: memlfree leaves it there, and a composed
 * screen can outlive it and walk the list again
 */
static void
layerunlink(Memimage *i)
{
	Memlayer *l;

	l = i->layer;
	if(l->front != nil)
		l->front->layer->rear = l->rear;
	else
		l->screen->frontmost = l->rear;
	if(l->rear != nil)
		l->rear->layer->front = l->front;
	else
		l->screen->rearmost = l->front;
}

static	Client	*gone;	/* being closed: with drawlock held */

/*
 * a window of the client being closed, on an image it was given by
 * name: the window it ran in, say.  That is its owner's to paint, who
 * may have done so already: the client lives until the last file of
 * its connection is closed, after its mouse if vblank was opened later.
 */
static int
gonewindow(DScreen *ds)
{
	return gone != nil && ds->owner == gone
		&& ds->dimage != nil && ds->dimage->fromname != nil;
}

void
drawfreedimage(DImage *dimage)
{
	int i;
	Memimage *l;
	DScreen *ds;
	Comp *c;

	dimage->ref--;
	if(dimage->ref < 0)
		print("negative ref in drawfreedimage\n");
	if(dimage->ref > 0)
		return;

	/* any names? */
	for(i=0; i<sdraw.nname; )
		if(sdraw.name[i].dimage == dimage)
			drawdelname(sdraw.name+i);
		else
			i++;
	if(dimage->fromname){	/* acquired by name; owned by someone else*/
		drawfreedimage(dimage->fromname);
		goto Return;
	}
	ds = dimage->dscreen;
	if(ds){
		l = dimage->image;
		if((c = compof(l->layer->screen)) != nil){
			compdamage(c, extent(c, l));
			compdeco(c, l, Plain, nil);
		}
		if(screenimage && l->data == screenimage->data)
			addflush(l->layer->screenr);
		if(l->layer->refreshfn == drawrefresh)	/* else true owner will clean up */
			free(l->layer->refreshptr);
		l->layer->refreshptr = nil;
		if(drawgoodname(dimage) && !gonewindow(ds))
			memldelete(l);
		else{
			layerunlink(l);
			memlfree(l);
		}
		drawfreedscreen(ds);
	}else
		freememimage(dimage->image);
    Return:
	free(dimage->name);
	free(dimage->fchar);
	freememprog(dimage->code);
	free(dimage->arg);
	free(dimage);
}

void
drawuninstallscreen(Client *client, CScreen *this)
{
	CScreen *cs, *next;

	cs = client->cscreen;
	if(cs == this){
		client->cscreen = this->next;
		drawfreedscreen(this->dscreen);
		free(this);
		return;
	}
	while((next = cs->next) != nil){
		if(next == this){
			cs->next = this->next;
			drawfreedscreen(this->dscreen);
			free(this);
			return;
		}
		cs = next;
	}
}

void
drawuninstall(Client *client, int id)
{
	DImage *d, *next;

	d = client->dimage[id&HASHMASK];
	if(d == 0)
		error(Enodrawimage);
	if(d->id == id){
		client->dimage[id&HASHMASK] = d->next;
		drawfreedimage(d);
		return;
	}
	while((next = d->next) != nil){
		if(next->id == id){
			d->next = next->next;
			drawfreedimage(next);
			return;
		}
		d = next;
	}
	error(Enodrawimage);
}

void
drawaddname(Client *client, DImage *di, int n, char *str)
{
	DName *name, *ename, *new, *t;

	name = sdraw.name;
	ename = &name[sdraw.nname];
	for(; name<ename; name++)
		if(drawcmp(name->name, str, n) == 0)
			error(Enameused);
	t = smalloc((sdraw.nname+1)*sizeof(DName));
	memmove(t, sdraw.name, sdraw.nname*sizeof(DName));
	free(sdraw.name);
	sdraw.name = t;
	new = &sdraw.name[sdraw.nname++];
	new->name = smalloc(n+1);
	memmove(new->name, str, n);
	new->name[n] = 0;
	new->dimage = di;
	new->client = client;
	new->vers = ++sdraw.vers;
}

Client*
drawnewclient(void)
{
	Client *cl, **cp;
	int i;

	for(i=0; i<sdraw.nclient; i++){
		cl = sdraw.client[i];
		if(cl == 0)
			break;
	}
	if(i == sdraw.nclient){
		cp = malloc((sdraw.nclient+1)*sizeof(Client*));
		if(cp == 0)
			return 0;
		memmove(cp, sdraw.client, sdraw.nclient*sizeof(Client*));
		free(sdraw.client);
		sdraw.client = cp;
		sdraw.nclient++;
		cp[i] = 0;
	}
	cl = malloc(sizeof(Client));
	if(cl == 0)
		return 0;
	memset(cl, 0, sizeof(Client));
	cl->slot = i;
	cl->clientid = ++sdraw.clientid;
	cl->op = SoverD;
	sdraw.client[i] = cl;
	return cl;
}

static int
drawclientop(Client *cl)
{
	int op;

	op = cl->op;
	cl->op = SoverD;
	return op;
}

/* for the messages that refuse a Drawop they do not know */
static int
drawtriop(Client *cl)
{
	int op;

	op = drawclientop(cl);
	if(op < 0 || op >= Ndrawop)
		error(Ebadop);
	return op;
}

/*
 * With drawlock held, as for drawclient: to make room for one more
 * client, drawnewclient frees the array that this reads.
 */
Client*
drawclientofpath(ulong path)
{
	Client *cl;
	int slot;

	slot = CLIENTPATH(path);
	if(slot == 0)
		return nil;
	cl = sdraw.client[slot-1];
	if(cl==0 || cl->clientid==0)
		return nil;
	return cl;
}


Client*
drawclient(Chan *c)
{
	Client *client;

	client = drawclientofpath(c->qid.path);
	if(client == nil)
		error(Enoclient);
	return client;
}

/*
 * drawclient for one without drawlock.  The client is not freed while
 * c is open.
 */
static Client*
openclient(Chan *c)
{
	Client *cl;

	dlock();
	cl = drawclientofpath(c->qid.path);
	dunlock();
	if(cl == nil)
		error(Enoclient);
	return cl;
}

Memimage*
drawimage(Client *client, int id)
{
	DImage *d;

	d = drawlookup(client, id, 1);
	if(d == nil)
		error(Enodrawimage);
	return d->image;
}

/* a buffer (depth) image or one of floats, which draw refuses as a colour */
static int
isbuf(Memimage *i)
{
	return i != nil && (i->flags&Fbuf) != 0;
}

static void
nobuf(Memimage *a, Memimage *b)
{
	if(isbuf(a) || isbuf(b))
		error(Emisbuf);
}

/*
 * Who drew each call of 'T', 'V' and 'G': a GPU, or memdraw and why.
 * A driver that leaves a call says why with gpuleft; every driver
 * uses these words. A call drawn in pieces, for the parts of a
 * window, is a GPU's if all of them are.
 */
static char *whynames[Nwhy] = {
	"gpu",
	"engine",	/* none, or off */
	"drawop",
	"dst",
	"src",
	"depth",
	"program",
	"size",
	"memory",
};
static int gpuwhy, callwhy;

int
gpuleft(char *why)
{
	int i;

	for(i=1; i<Nwhy; i++)
		if(strcmp(whynames[i], why) == 0)
			gpuwhy = i;
	return 0;
}

/* a piece of a call was offered to the GPU, which drew it or not */
static void
countpiece(int drew)
{
	if(!drew)
		callwhy = gpuwhy;
	else if(callwhy < 0)
		callwhy = 0;
}

static void
countcall(Client *client, int msg)
{
	if(callwhy >= 0)
		client->stats[msg][callwhy]++;
}

static void
drawstats(Client *cl, char *p, int n)
{
	char *e;
	int i, j;

	e = p+n;
	*p = 0;
	for(i=0; i<Nstat; i++)
		for(j=0; j<Nwhy; j++)
			if(cl->stats[i][j] != 0)
				p = seprint(p, e, "%c %s %lud\n", "TVG"[i], whynames[j], cl->stats[i][j]);
	if(cl->tocpu != 0)
		p = seprint(p, e, "image tocpu %lud\n", cl->tocpu);
	if(cl->togpu != 0)
		seprint(p, e, "image togpu %lud\n", cl->togpu);
}

/* a mask that lets every pixel through */
static int
isopaque(Memimage *m)
{
	if(m == memopaque)
		return 1;
	if(!(m->flags&Frepl) || Dx(m->r) != 1 || Dy(m->r) != 1)
		return 0;
	return (_imgtorgba(m, _pixelbits(m, m->r.min)) & 0xFF) == 0xFF;
}

/*
 * The vertices of 'T': each field a delta from the same field of
 * the previous vertex, 1 to 4 bytes with 7 to 28 bits, big-endian,
 * or 0xF0 and 4 bytes of an absolute value. Checks them, and
 * returns a pointer past the last.
 */
static uchar*
drawvertices(uchar *p, uchar *e, Vertex *v, int nv)
{
	/* the bytes after the first, by its top four bits (0xF_ only 0xF0) */
	static uchar more[16] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,3,4};
	u32int f[7], x;
	int b, i, j, k;

	memset(f, 0, sizeof f);
	for(i=0; i<nv; i++){
		for(j=0; j<7; j++){
			if(p >= e)
				error(Eshortdraw);
			b = *p++;
			k = more[b>>4];
			if(e-p < k)
				error(Eshortdraw);
			switch(k){
			case 0:
				x = (int)((u32int)b<<25)>>25;
				break;
			case 1:
				x = (int)((u32int)(b<<8 | p[0])<<18)>>18;
				break;
			case 2:
				x = (int)((u32int)(b<<16 | p[0]<<8 | p[1])<<11)>>11;
				break;
			case 3:
				x = (int)(((u32int)b<<24 | p[0]<<16 | p[1]<<8 | p[2])<<4)>>4;
				break;
			default:
				if(b != 0xF0)
					error(Ebadvertex);
				x = (u32int)p[0]<<24 | p[1]<<16 | p[2]<<8 | p[3];
				f[j] = x;
				p += 4;
				continue;
			}
			p += k;
			f[j] += x;
		}
		v[i].xy.x = f[0];
		v[i].xy.y = f[1];
		v[i].z = f[2];
		v[i].q = f[3];
		v[i].uv.x = f[4];
		v[i].uv.y = f[5];
		v[i].c = f[6];
		/* x and y in [-2^30, 2^30) */
		if(f[0]+(1<<30) >= 1U<<31 || f[1]+(1<<30) >= 1U<<31 || f[3] == 0)
			error(Ebadvertex);
	}
	return p;
}

/* zb must cover area, what the vertices of a 'T' or 'G' draw of dst */
static void
checkdepth(Memimage *dst, Memimage *zb, Rectangle area)
{
	/* the depth buffer is anchored at dst->r.min */
	if(zb != nil && !rectinrect(rectaddpt(area, subpt(zb->r.min, dst->r.min)), zb->r))
		error(Ebaddepth);
}

static int
iszbuf(Memimage *i)
{
	return isbuf(i) && (i->chan == Z16 || i->chan == Z24X8 || i->chan == ZAUTO || i->chan == Z24S8);
}

static void
checkzbuf(Memimage *zb)
{
	if(zb != nil && !iszbuf(zb))
		error(Ebaddepth);
}

/*
 * Programs built before channels were wider than 8 bits name depth
 * buffers as rows of channels; the bytes are the same.
 */
static ulong
widechan(ulong chan)
{
	enum { Z8 = CHAN1(CDepth, 8) };

	switch(chan){
	case Z8<<8|Z8:
		return Z16;
	case (ulong)Z8<<24|Z8<<16|Z8<<8|CHAN1(CIgnore, 8):
		return Z24X8;
	case (ulong)Z8<<24|Z8<<16|Z8<<8|Z8:
		return ZAUTO;
	}
	return chan;
}

/*
 * The programs of 'G' that every client has (draw3d §10.4), by
 * Memtriparam.prog; the first is no program. 'n' finds them by name.
 */
static struct {
	char	*name;
	int	nsrc;
	int	vsize;	/* bytes a vertex */
	int	narg;
} builtins[] = {
[0]	{ nil,		1, Vertexsize,		0 },
[Pmul]	{ "builtin/mul",	2, Vertexsize+2*4,	0 },
[Pyuv]	{ "builtin/yuv",	3, Vertexsize,		12 },
};

/*
 * 'n' of a built-in program: an image of the client's own, which
 * keeps the args. Its rectangle is empty, so nothing loads into it.
 * 0 if there is no such program.
 */
static int
drawbuiltin(Client *client, int id, int n, char *str)
{
	Memimage *i;
	DImage *di;
	u32int *arg;
	int p;

	for(p=1; p<nelem(builtins); p++)
		if(drawcmp(builtins[p].name, str, n) == 0)
			break;
	if(p == nelem(builtins))
		return 0;
	arg = mallocz((builtins[p].narg+1)*sizeof arg[0], 1);
	i = allocmemimage(Rect(0, 0, 4, 1), BUF8);
	if(arg == nil || i == nil || drawinstall(client, id, i, 0) == 0){
		free(arg);
		freememimage(i);
		error(Edrawmem);
	}
	i->r = i->clipr = ZR;
	di = drawlookup(client, id, 0);
	di->prog = p;
	di->arg = arg;
	return 1;
}

/* a program's args: 'U' progid[4] first[4] n[4] n*(value[4]); returns its length */
static int
drawargsmesg(Client *client, uchar *a, int n)
{
	enum { Hdr = 1+3*4 };
	DImage *di;
	ulong first, na, i;

	if(n < Hdr)
		error(Eshortdraw);
	first = BGLONG(a+5);
	na = BGLONG(a+9);
	if((ulong)(n-Hdr)/4 < na)
		error(Eshortdraw);
	di = drawlookup(client, BGLONG(a+1), 1);
	if(di == nil)
		error(Enodrawimage);
	if(di->prog == 0 && di->code == nil)
		error(Ebadprog);
	if((uvlong)first + na > (di->code != nil ? di->code->narg : builtins[di->prog].narg))
		error("bad program args");
	a += Hdr;
	for(i=0; i<na; i++)
		if((BGLONG(a+4*i)>>23 & 0xFF) == 0xFF)	/* infinite, or not a number */
			error("bad program args");
	for(i=0; i<na; i++)
		di->arg[first+i] = BGLONG(a+4*i);
	return Hdr + 4*na;
}

/*
 * 'B' id[4]: the program in buffer id (drawprog(6)) is what the
 * buffer draws from now on, with args of 0; its length. A bad one
 * leaves the buffer as it was.
 */
static int
drawprogmesg(Client *client, uchar *a, int n)
{
	enum { Hdr = 1+4 };
	char err[ERRMAX];
	Memimage *i;
	Memprog *p;
	DImage *di;
	u32int *arg;
	int where;

	if(n < Hdr)
		error(Eshortdraw);
	di = drawlookup(client, BGLONG(a+1), 1);
	if(di == nil)
		error(Enodrawimage);
	i = di->image;
	if(di->prog != 0 || i->chan != BUF8 || i->layer != nil || (i->r.min.x&3) != 0 || (Dx(i->r)&3) != 0)
		error(Emisbuf);
	memsync(i, i->r, Mread);
	p = allocmemprog(byteaddr(i, i->r.min), Dx(i->r)*Dy(i->r), err, &where);
	if(p == nil)
		error(err);
	arg = mallocz((p->narg+1)*sizeof arg[0], 1);
	if(arg == nil){
		freememprog(p);
		error(Edrawmem);
	}
	freememprog(di->code);
	free(di->arg);
	di->code = p;
	di->arg = arg;
	return Hdr;
}

/* the vertices of a 'G' */
typedef struct Gverts Gverts;
struct Gverts
{
	uchar	*v;	/* the vertex buffer's bytes */
	uchar	*i;	/* the indices', or nil */
	Memimage	*vb;	/* the images these are of */
	Memimage	*ib;
	ulong	nv;	/* vertices in v */
	int	size;	/* bytes each */
	Memprog	*code;	/* if not nil, only x, y, z and q are as without */
	ulong	base;
	ulong	first;
};

/* the bytes of a u8 image whose rows, n wide if n is not 0, have no padding */
static uchar*
bufbytes(Memimage *b, int n)
{
	if(b->chan != BUF8 || b->layer != nil || (b->r.min.x&3) != 0 || (Dx(b->r)&3) != 0
	|| n != 0 && Dx(b->r) != n)
		error(Ebadvbuf);
	memsync(b, b->r, Mread);
	return byteaddr(b, b->r.min);
}

/*
 * n vertices from the k'th of the message on, checked. Uv2 may be nil;
 * pass gets what they pass on to a program's pixel part.
 */
static void
gvertices(Gverts *g, ulong k, Vertex *v, Point *uv2, u32int *pass, int n)
{
	uvlong i;
	uchar *p;

	for(; n>0; n--, k++, v++){
		i = (uvlong)g->first + k;
		if(g->i != nil){
			p = g->i + 2*i;
			i = p[0] | p[1]<<8;
		}
		i += g->base;
		if(i >= g->nv)
			error(Ebadvindex);
		p = g->v + i*g->size;
		v->xy.x = BGLONG(p);
		v->xy.y = BGLONG(p+4);
		v->z = BGLONG(p+8);
		v->q = BGLONG(p+12);
		if(g->code != nil){
			v->uv = ZP;
			v->c = 0;
			memprogfields(g->code, p, pass);
			pass += 4*g->code->npass;
		}else{
			v->uv.x = BGLONG(p+16);
			v->uv.y = BGLONG(p+20);
			v->c = BGLONG(p+24);
		}
		if(uv2 != nil){
			uv2->x = BGLONG(p+28);
			uv2->y = BGLONG(p+32);
			uv2++;
		}
		if((u32int)v->xy.x+(1<<30) >= 1U<<31 || (u32int)v->xy.y+(1<<30) >= 1U<<31 || v->q == 0)
			error(Ebadvertex);
	}
}

/*
 * Whether the six vertices v, with builtin/yuv, are a plain rectangle
 * that 'V' draws: r of dst, at whole pixels, from sr of the picture.
 * That is what yuvdraw sends, and 'V' has the faster code.
 */
static int
videorect(Memtriparam *par, Vertex *v, Rectangle *r, Rectangle *sr, int *flags)
{
	Memimage *s;
	Vertex *p;
	int i, c, seen[2];

	if(par->zbuf != nil || (par->mode&~Gsmooth) != (Gclampu|Gclampv))
		return 0;
	for(i=0; i<3; i++){
		s = i == 0 ? par->src : par->more[i-1].i;
		if(!rectinrect(s->r, s->clipr) || i > 0 && par->more[i-1].how != par->mode)
			return 0;
	}
	*r = Rpt(v->xy, v->xy);
	*sr = Rpt(v->uv, v->uv);
	for(p=v; p<v+6; p++){
		if(p->c != ~0 || p->q != v->q || ((p->xy.x|p->xy.y)&15) != 0)
			return 0;
		combinerect(r, Rpt(p->xy, p->xy));
		combinerect(sr, Rpt(p->uv, p->uv));
	}
	if(sr->min.x == sr->max.x || sr->min.y == sr->max.y)
		return 0;
	/* each triangle has three of the corners, and they lack opposite ones */
	seen[0] = seen[1] = 0;
	for(i=0; i<6; i++){
		p = &v[i];
		c = (p->xy.x == r->max.x) | (p->xy.y == r->max.y)<<1;
		if(p->xy.x != (c&1 ? r->max.x : r->min.x) || p->uv.x != (c&1 ? sr->max.x : sr->min.x)
		|| p->xy.y != (c&2 ? r->max.y : r->min.y) || p->uv.y != (c&2 ? sr->max.y : sr->min.y))
			return 0;
		seen[i/3] |= 1<<c;
	}
	if((seen[0]^15)*(seen[1]^15) != 8)
		return 0;
	*flags = _memyuvflags(par->arg);
	if(*flags < 0)
		return 0;
	*flags |= par->mode & Ysmooth;
	*r = Rect(r->min.x/16, r->min.y/16, r->max.x/16, r->max.y/16);
	return 1;
}

/*
 * The ni/3 triangles of 'G' whose vertices are finished, Maxgv of them
 * at a time or fewer: all are checked before any is drawn.
 */
enum
{
	Maxgv	= 3*4096,
};

static void
drawbuffers(int dstid, Memtriparam *par, Gverts *g, ulong ni)
{
	Memtriparam t;
	Vertex *v, box[2];
	Point *uv2;
	Rectangle area, r, sr;
	ulong k;
	u32int *pass;
	int i, n, max, flags;

	max = Maxgv;
	pass = nil;
	if(g->code != nil)
		max = memprogbatch(g->code);
	n = ni < max ? ni : max;
	v = malloc(n*(sizeof(Vertex)+sizeof(Point)));
	if(g->code != nil)
		pass = malloc(n*(g->code->npass*4*sizeof(u32int)+1));
	if(v == nil || g->code != nil && pass == nil){
		free(v);
		free(pass);
		error(Enomem);
	}
	uv2 = nil;
	if(par->prog == Pmul)
		uv2 = (Point*)(v+n);
	if(waserror()){
		free(v);
		free(pass);
		nexterror();
	}
	memset(box, 0, sizeof box);
	for(k=0; k<ni; k+=n){
		n = ni-k < max ? ni-k : max;
		gvertices(g, k, v, uv2, pass, n);
		if(k == 0)
			box[0] = box[1] = v[0];
		for(i=0; i<n; i++){
			if(v[i].xy.x < box[0].xy.x) box[0].xy.x = v[i].xy.x;
			if(v[i].xy.y < box[0].xy.y) box[0].xy.y = v[i].xy.y;
			if(v[i].xy.x > box[1].xy.x) box[1].xy.x = v[i].xy.x;
			if(v[i].xy.y > box[1].xy.y) box[1].xy.y = v[i].xy.y;
		}
	}
	if(memtriarea(par->dst, box, 2, &area)){
		checkdepth(par->dst, par->zbuf, area);
		if(par->prog == Pyuv && ni == 6 && videorect(par, v, &r, &sr, &flags)){
			memlyuv(par->dst, r, par->src, par->more[0].i, par->more[1].i, sr, flags, par->op);
			ni = 0;
		}
		for(k=0; k<ni; k+=n){
			n = ni-k < max ? ni-k : max;
			if(ni > max)
				gvertices(g, k, v, uv2, pass, n);
			t = *par;
			t.v = v;
			t.uv2 = uv2;
			t.pass = pass;
			t.n = n;
			memltris(&t);
		}
		dstflush(dstid, par->dst, area);
	}
	poperror();
	free(v);
	free(pass);
}

/*
 * The same with the program p, whose vertex part gives the vertices.
 * Where they land is not known before, so the depth buffer must cover
 * all of dst that can be drawn.
 */
static void
drawprogram(int dstid, Memprog *p, Memtriparam *par, Gverts *g, ulong ni)
{
	Memprogtris m;
	Rectangle all;
	uvlong k;
	ulong i;

	for(i=0; i<ni; i++){
		k = (uvlong)g->first + i;
		if(g->i != nil)
			k = g->i[2*k] | g->i[2*k+1]<<8;
		if(k + g->base >= g->nv)
			error(Ebadvindex);
	}
	all = par->dst->r;
	if(!rectclip(&all, par->dst->clipr))
		return;
	checkdepth(par->dst, par->zbuf, all);
	memset(&m, 0, sizeof m);
	m.p = p;
	m.arg = par->arg;
	m.v = g->v;
	m.nv = g->nv;
	m.i = g->i;
	m.base = g->base;
	m.first = g->first;
	m.n = ni;
	m.vb = g->vb;
	m.ib = g->ib;
	par->verts = &m;
	memltris(par);
	dstflush(dstid, par->dst, all);
}

Point
drawchar(Memimage *dst, Memimage *rdst, Point p, Memimage *src, Point *sp, DImage *font, int index, int op)
{
	FChar *fc;
	Rectangle r;
	Point sp1;
	static Memimage *tmp;

	fc = &font->fchar[index];
	r.min.x = p.x+fc->left;
	r.min.y = p.y-(font->ascent-fc->miny);
	r.max.x = r.min.x+(fc->maxx-fc->minx);
	r.max.y = r.min.y+(fc->maxy-fc->miny);
	sp1.x = sp->x+fc->left;
	sp1.y = sp->y+fc->miny;

	/*
	 * If we're drawing greyscale fonts onto a VGA screen,
	 * it's very costly to read the screen memory to do the
	 * alpha blending inside memdraw.  If this is really a stringbg,
	 * then rdst is the bg image (in main memory) which we can
	 * refer to for the underlying dst pixels instead of reading dst
	 * directly.
	 */
	if(ishwimage(dst) && !ishwimage(rdst) && font->image->depth > 1){
		if(tmp == nil || tmp->chan != dst->chan || Dx(tmp->r) < Dx(r) || Dy(tmp->r) < Dy(r)){
			if(tmp)
				freememimage(tmp);
			tmp = allocmemimage(Rect(0,0,Dx(r),Dy(r)), dst->chan);
			if(tmp == nil)
				goto fallback;
		}
		memdraw(tmp, Rect(0,0,Dx(r),Dy(r)), rdst, r.min, memopaque, ZP, S);
		memdraw(tmp, Rect(0,0,Dx(r),Dy(r)), src, sp1, font->image, Pt(fc->minx, fc->miny), op);
		memdraw(dst, r, tmp, ZP, memopaque, ZP, S);
	}else{
	fallback:
		memdraw(dst, r, src, sp1, font->image, Pt(fc->minx, fc->miny), op);
	}

	p.x += fc->width;
	sp->x += fc->width;
	return p;
}

static DImage*
makescreenimage(void)
{
	int width, depth;
	ulong chan;
	DImage *di;
	Memdata *md;
	Memimage *i;
	Rectangle r;

	if((md = attachscreen(&r, &chan, &depth, &width, &sdraw.softscreen)) == nil)
		return nil;
	assert(md->ref > 0);
	if((i = allocmemimaged(r, chan, md)) == nil){
		if(--md->ref == 0 && md->allocd)
			free(md);
		return nil;
	}
	i->width = width;
	i->clipr = r;
	di = allocdimage(i);
	if(di == nil){
		freememimage(i);	/* frees md */
		return nil;
	}
	if(!waserror()){
		snprint(screenname, sizeof screenname, "noborder.screen.%d", ++screennameid);
		drawaddname(nil, di, strlen(screenname), screenname);
		poperror();
	}
	return di;
}

static int
initscreenimage(void)
{
	if(screenimage != nil)
		return 1;

	screendimage = makescreenimage();
	if(screendimage == nil)
		return 0;
	screenimage = screendimage->image;
// iprint("initscreenimage %p %p\n", screendimage, screenimage);
	mouseresize();
	return 1;
}

void
deletescreenimage(void)
{
	if(screenimage){
		/* will be freed via screendimage; disable */
		screenimage->clipr = ZR;
		screenimage = nil;
	}
	if(screendimage){
		drawfreedimage(screendimage);
		screendimage = nil;
	}
}

void
resetscreenimage(void)
{
	initscreenimage();
}

static Chan*
drawattach(char *spec)
{
	dlock();
	if(!initscreenimage()){
		dunlock();
		error("no frame buffer");
	}
	dunlock();
	return devattach('i', spec);
}

static Walkqid*
drawwalk(Chan *c, Chan *nc, char **name, int nname)
{
	if(screenimage == nil)
		error("no frame buffer");
	return devwalk(c, nc, name, nname, 0, 0, drawgen);
}

static int
drawstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, 0, 0, drawgen);
}

static Chan*
drawopen(Chan *c, int omode)
{
	Client *cl;
	DName *dn;
	DImage *di;

	if(c->qid.type & QTDIR){
		c = devopen(c, omode, 0, 0, drawgen);
		c->iounit = IOUNIT;
	}

	dlock();
	if(waserror()){
		dunlock();
		nexterror();
	}

	if(QID(c->qid) == Qnew){
		cl = drawnewclient();
		if(cl == 0)
			error(Enodev);
		c->qid.path = Qctl|((cl->slot+1)<<QSHIFT);
	}

	switch(QID(c->qid)){
	case Qwinname:
		break;

	case Qnew:
		break;

	case Qctl:
		cl = drawclient(c);
		if(cl->busy)
			error(Einuse);
		cl->busy = 1;
		flushrect = Rect(10000, 10000, -10000, -10000);
		dn = drawlookupname(strlen(screenname), screenname);
		if(dn == 0)
			error("draw: cannot happen 2");
		if(drawinstall(cl, 0, dn->dimage->image, 0) == 0)
			error(Edrawmem);
		di = drawlookup(cl, 0, 0);
		if(di == 0)
			error("draw: cannot happen 1");
		di->vers = dn->vers;
		di->name = smalloc(strlen(screenname)+1);
		strcpy(di->name, screenname);
		di->fromname = dn->dimage;
		di->fromname->ref++;
		incref(&cl->r);
		break;

	case Qcolormap:
	case Qdata:
	case Qrefresh:
	case Qvblank:
	case Qstats:
		cl = drawclient(c);
		incref(&cl->r);
		break;

	case Qvideo:
		if(videodev == nil)
			error(Enodev);
		cl = drawclient(c);
		c->aux = smalloc(sizeof(Vstream));
		incref(&cl->r);
		break;
	}
	dunlock();
	poperror();
	c->mode = openmode(omode);
	c->flag |= COPEN;
	c->offset = 0;
	c->iounit = IOUNIT;
	return c;
}

static void
drawclose(Chan *c)
{
	int i;
	DImage *d, **dp;
	Client *cl;
	Refresh *r;

	if(QID(c->qid) < Qcolormap)	/* Qtopdir, Qnew, Q3rd, Q2nd have no client */
		return;
	if(QID(c->qid) == Qvideo && (c->flag&COPEN))
		videoclose(c->aux);
	dlock();
	if(waserror()){
		dunlock();
		nexterror();
	}

	cl = drawclient(c);
	if(QID(c->qid) == Qctl)
		cl->busy = 0;
	if((c->flag&COPEN) && (decref(&cl->r)==0)){
		while((r = cl->refresh) != nil){
			cl->refresh = r->next;
			free(r);
		}
		/* free names */
		for(i=0; i<sdraw.nname; )
			if(sdraw.name[i].client == cl)
				drawdelname(sdraw.name+i);
			else
				i++;
		drawwsysgone(cl);
		while(cl->cscreen)
			drawuninstallscreen(cl, cl->cscreen);
		/* all screens are freed, so now we can free images */
		gone = cl;
		dp = cl->dimage;
		for(i=0; i<NHASH; i++){
			while((d = *dp) != nil){
				*dp = d->next;
				drawfreedimage(d);
			}
			dp++;
		}
		gone = nil;
		sdraw.client[cl->slot] = 0;
		drawflush();	/* to erase visible, now dead windows */
		free(cl);
	}
	dunlock();
	poperror();
}

int	drawdpi;	/* the screen's, set by its driver; 0 if not known */
int	dispdpi[4];	/* that of each of mousedisp; 0 if not known */
int	samesize = 1;	/* sizes the same on every monitor, by its dpi */
int	drawsubpix;	/* the order of the screen's stripes, Subrgb or Subbgr; 0 if not known */
int	dispsubpix[4];	/* with several monitors, that of each of mousedisp */

/* the order of a panel's stripes by name, - for not known; -1: no such */
int
subpixorder(char *s)
{
	if(strcmp(s, "-") == 0)
		return 0;
	if(strcmp(s, "rgb") == 0)
		return Subrgb;
	if(strcmp(s, "bgr") == 0)
		return Subbgr;
	return -1;
}

/*
 * the monitor what is drawn on i shows on: of mousedisp the one i's
 * middle is on, or the nearest; the first for the screen itself; -1
 * for an image not on the screen
 */
static int
imagemon(Memimage *i)
{
	Point p;
	Rectangle r;
	int j, m, d, md;

	if(i == screenimage)
		return 0;
	p = divpt(addpt(i->r.min, i->r.max), 2);
	for(; i->layer != nil; i = i->layer->screen->image)
		p = addpt(p, i->layer->delta);
	if(i != screenimage)
		return -1;
	m = 0;
	md = -1;
	for(j=0; j<nmousedisp && j<nelem(mousedisp); j++){
		r = mousedisp[j];
		d = 0;
		if(p.x < r.min.x)
			d += r.min.x - p.x;
		else if(p.x >= r.max.x)
			d += p.x - r.max.x + 1;
		if(p.y < r.min.y)
			d += r.min.y - p.y;
		else if(p.y >= r.max.y)
			d += p.y - r.max.y + 1;
		if(md < 0 || d < md){
			m = j;
			md = d;
		}
	}
	return m;
}

/*
 * the dpi for what is drawn on i: on a screen extended over several
 * monitors that of the one i is on (imagemon), to the
 * screen's as that monitor's own is to the first's; 0, not known, for
 * an image not on the screen
 */
static int
imagedpi(Memimage *i)
{
	int m;

	if(!samesize || i == screenimage || nmousedisp < 2 || drawdpi <= 0 || dispdpi[0] <= 0)
		return drawdpi;
	if((m = imagemon(i)) < 0)
		return 0;
	if(dispdpi[m] <= 0)
		return drawdpi;
	return (drawdpi*dispdpi[m] + dispdpi[0]/2) / dispdpi[0];
}

/*
 * the order of the stripes under i, for text smoothed by them; 0,
 * for grey, if not known or the screen has no 8 bits of each colour
 */
static int
imagesubpix(Memimage *i)
{
	int m;

	if(screenimage == nil || (screenimage->flags&(Fbytes|Fgrey|Fcmap)) != Fbytes)
		return 0;
	m = imagemon(i);
	if(m < 0 || nmousedisp < 2)
		return m < 0 ? 0 : drawsubpix;
	return dispsubpix[m];
}

/*
 * The vertical blank, for /dev/draw/n/vblank, of the monitor the
 * client's window is on. blankleft, set by the screen's driver, returns
 * in how many lines the next blank begins of the monitor that shows the
 * screen from the point given; 0 if it can't tell at this moment, -1 if
 * it can't at all, and then a 60 Hz timer stands in. The rest is done
 * here, for each monitor on its own: the times of a line and of a frame
 * are measured, and corrected from one look at the line in each frame
 * waited for, a while before its end.
 * Nothing runs while nobody reads. Times are uptimes, which don't jump.
 */
int	(*blankleft)(Point);

enum {
	Second	= 1000000000,
	Msec	= 1000000,
	Nlook	= 80,
};

typedef struct Vb Vb;
struct Vb
{
	QLock;
	uvlong	msc;		/* blanks so far */
	vlong	time;		/* of the last */
	vlong	period;
	vlong	line;		/* a line's time, 0 for the timer */
	vlong	seen;		/* last look at the line */
	Lock	look;		/* keeps a process from sched while it measures */
};
static Vb vbs[nelem(mousedisp)];

/* the lines left, and the time that was so */
static int
vbleft(Vb *vb, vlong *time)
{
	int l, s;
	Point p;

	l = vb - vbs;
	p = l < nmousedisp ? mousedisp[l].min : ZP;
	s = splhi();
	l = blankleft != nil ? blankleft(p) : -1;
	todget(nil, nil, nil, time);
	splx(s);
	return l;
}

typedef struct Nap Nap;
struct Nap
{
	Timer;
	Rendez	r;
	int	done;
};

static void
napwake(Ureg*, Timer *t)
{
	Nap *n;

	n = t->ta;
	n->done = 1;
	wakeup(&n->r);
}

static int
napdone(void *a)
{
	return ((Nap*)a)->done;
}

/* tsleep counts in ms, too coarse to wake within the blank */
static void
nap(vlong ns)
{
	Nap n;

	memset(&n, 0, sizeof n);
	n.tmode = Trelative;
	n.tns = ns;
	n.tf = napwake;
	n.ta = &n;
	timeradd(&n);
	if(waserror()){
		timerdel(&n);
		nexterror();
	}
	sleep(&n.r, napdone, &n);
	poperror();
	timerdel(&n);
}

/* the last blank was at t */
static void
vblast(Vb *vb, vlong t)
{
	vlong n;

	n = (t - vb->time + vb->period/2)/vb->period;
	if(n > 0)
		vb->msc += n;
	vb->time = t;
}

/*
 * Measures the times of a line and a frame, from a look every ms. The
 * looks of one frame are a run of falling numbers: its first and last
 * give a line's time, and the last where the frame ends. It takes two
 * or three frames, spent waiting in place: the looks must not be a
 * frame apart, which they could be if other processes ran.
 */
static int
vbmeasure(Vb *vb)
{
	int i, n, left, left0, last;
	vlong t, t0, tlast, end[2], line;

	n = 0;
	line = 0;
	left0 = last = 0;
	t0 = tlast = 0;
	lock(&vb->look);
	for(i=0; i<Nlook && n<2; i++){
		left = vbleft(vb, &t);
		if(left < 0)
			break;
		if(last != 0 && (left == 0 || left >= last)){
			if(tlast - t0 >= 2*Msec){
				line = (tlast - t0)/(left0 - last);
				end[n++] = tlast + last*line;
			}else
				n = 0;
			last = 0;
		}
		if(left > 0){
			if(last == 0){
				left0 = left;
				t0 = t;
			}
			last = left;
			tlast = t;
		}
		microdelay(1000);
	}
	unlock(&vb->look);
	if(n < 2)
		return 0;
	t = end[1] - end[0];
	if(t < Second/250 || t > Second/28)
		return 0;
	vb->line = line;
	vb->period = t;
	vb->seen = end[1];
	vblast(vb, end[1]);
	return 1;
}

/* brings vb up to date, by a look at the line */
static void
vbupdate(Vb *vb)
{
	int left;
	vlong t, n, off;

	left = vbleft(vb, &t);
	if(left > 0 && vb->line != 0 && t-vb->seen < Second){
		off = t + left*vb->line - vb->time;
		n = (off + vb->period/2)/vb->period;
		off -= n*vb->period;
		if(off < vb->period/50 && off > -vb->period/50){
			vb->time += off/2;
			if(n > 0)
				vb->period += off/n/4;
			vb->seen = t;
		}else
			vb->line = 0;	/* another mode */
	}
	if(left < 0)
		vb->line = 0;
	else if(vb->line == 0 || t-vb->seen >= Second){
		vb->line = 0;
		vbmeasure(vb);
	}
	vbleft(vb, &t);
	if(vb->line == 0){
		vb->period = Second/60;
		vblast(vb, t - t%vb->period);
	}else if(t-vb->time >= vb->period)
		vblast(vb, t - (t-vb->time)%vb->period);
}

/*
 * what is drawn but not shown is composed, and the GPU sent to work,
 * while a client waits for the blank: its flush in it is then left with
 * the copy to the monitor alone
 */
static void
vbready(void)
{
	if(!sdraw.softscreen)
		return;
	dlock();
	if(waserror()){
		dunlock();
		nexterror();
	}
	compflush();
	if(gpuflush != nil)
		gpuflush();
	dunlock();
	poperror();
}

/* the monitor cl's window is on; the main one if it has none */
static Vb*
clientvb(Client *cl)
{
	DImage *d;
	int i, m;

	m = -1;
	dlock();
	for(i=0; i<NHASH && m<0; i++)
		for(d=cl->dimage[i]; d!=nil && m<0; d=d->next)
			if(d->image != nil && d->image->layer != nil)
				m = imagemon(d->image);
	dunlock();
	return &vbs[m < 0 ? 0 : m];
}

/* waits for the next blank of a monitor */
static void
vblank(Vb *vb, uvlong *msc, vlong *ust)
{
	uvlong last;
	vlong t, now, ns;

	eqlock(vb);
	if(waserror()){
		qunlock(vb);
		nexterror();
	}
	vbupdate(vb);
	last = vb->msc;
	while(vb->msc == last){
		vbleft(vb, &now);
		t = vb->time + vb->period - now;
		if(vb->line != 0 && t > vb->period/4 + Msec/2)
			t -= vb->period/4;
		if(t < Msec/50)
			t = Msec/50;
		qunlock(vb);
		if(waserror()){
			qlock(vb);
			nexterror();
		}
		nap(t);
		poperror();
		qlock(vb);
		vbupdate(vb);
	}
	*msc = vb->msc;
	todget(&ns, nil, nil, &now);
	*ust = ns - (now - vb->time);
	qunlock(vb);
	poperror();
}

/*
 * Hardware video decoding, for /dev/draw/n/video: an open is a
 * stream, of messages that begin with their size and may span writes.
 * What a frame's parameters say is the driver's business.
 */
Videodev	*videodev;

enum {
	Vhead,		/* size[4] type[1] */
	Vmsg,		/* the rest of an 'O' or 'S', the start of a 'D' */
	Vparam,
	Vdata,
};

static void
videopart(Vstream *v, int state, uchar *p, ulong want)
{
	v->state = state;
	v->p = p;
	v->got = 0;
	v->want = want;
}

static DImage*
videoplane(Client *cl, uchar *p, int dx, int dy)
{
	DImage *d;
	Memimage *i;

	d = drawlookup(cl, BGLONG(p), 1);
	if(d == nil)
		error(Enodrawimage);
	i = d->image;
	if(i->chan != GREY8 || i->layer != nil || dx > 0 && (Dx(i->r) != dx || Dy(i->r) != dy))
		error("bad video plane");
	return d;
}

/*
 * With drawlock held: image memory stays where it is until as many
 * calls with -1, the pool moves no block to make room.
 */
static void
pinimages(int n)
{
	static int npin;
	static void (*move)(void*, void*);

	if(npin == 0){
		move = imagmem->move;
		imagmem->move = nil;
	}
	npin += n;
	if(npin == 0)
		imagmem->move = move;
}

/* 'S' surf[1] yid[4] uid[4] vid[4] x[2] y[2] */
static void
videoshow(Client *cl, Vstream *v, uchar *a)
{
	DImage *d[3];
	Memimage *y, *cb, *cr;
	Point p;
	int i, dx, dy;

	if(a[0] >= v->nsurf)
		error("bad video frame");
	videodev->wait(v, a[0]);
	dlock();
	if(waserror()){
		dunlock();
		nexterror();
	}
	p = Pt(BGSHORT(a+13), BGSHORT(a+15));
	d[0] = videoplane(cl, a+1, 0, 0);
	y = d[0]->image;
	dx = Dx(y->r);
	dy = Dy(y->r);
	d[1] = videoplane(cl, a+5, (dx+1)/2, (dy+1)/2);
	cb = d[1]->image;
	d[2] = videoplane(cl, a+9, (dx+1)/2, (dy+1)/2);
	cr = d[2]->image;
	if((p.x|p.y) & 1
	|| p.x+dx > v->mbw*16 || p.y+dy > v->mbh*16)
		error("bad video frame");
	memsync(y, y->r, Mover);
	memsync(cb, cb->r, Mover);
	memsync(cr, cr->r, Mover);
	for(i = 0; i < 3; i++)
		d[i]->ref++;
	pinimages(1);
	poperror();
	dunlock();

	/* it takes milliseconds: the others draw meanwhile */
	videodev->copy(v, a[0], p, y, cb, cr);

	dlock();
	pinimages(-1);
	for(i = 0; i < 3; i++){
		/* the client may have drawn from it: a copy made of it is old */
		memsync(d[i]->image, d[i]->image->r, Mover);
		drawfreedimage(d[i]);
	}
	dunlock();
}

/* a part is here: act on it, and say what comes next */
static void
videomesg(Client *cl, Vstream *v)
{
	ulong n;
	char *s;

	switch(v->state){
	case Vhead:
		n = BGLONG(v->msg);
		switch(v->msg[4]){
		case 'O':
			if(v->open || n != 5+5)
				break;
			videopart(v, Vmsg, v->msg+5, 5);
			return;
		case 'S':
			if(!v->open || n != 5+17)
				break;
			videopart(v, Vmsg, v->msg+5, 17);
			return;
		case 'D':
			if(!v->open || n < 5+4)
				break;
			v->ndata = n - (5+4);
			videopart(v, Vmsg, v->msg+5, 4);
			return;
		}
		error("bad video message");

	case Vmsg:
		switch(v->msg[4]){
		case 'O':		/* mbw[2] mbh[2] nsurf[1] */
			v->mbw = BGSHORT(v->msg+5);
			v->mbh = BGSHORT(v->msg+7);
			v->nsurf = v->msg[9];
			if(v->mbw == 0 || v->mbh == 0 || v->nsurf == 0)
				error("bad video size");
			dlock();
			if(waserror()){
				dunlock();
				nexterror();
			}
			if((s = videodev->open(v)) != nil)
				error(s);
			v->open = 1;
			poperror();
			dunlock();
			v->param = smalloc(v->maxparam);
			break;
		case 'S':
			videoshow(cl, v, v->msg+5);
			break;
		case 'D':		/* nparam[4] param[nparam] data */
			n = BGLONG(v->msg+5);
			if(n == 0 || n > v->maxparam || n >= v->ndata || v->ndata-n > v->maxdata)
				error("bad video frame");
			v->nparam = n;
			v->ndata -= n;
			videopart(v, Vparam, v->param, n);
			return;
		}
		break;

	case Vparam:
		videodev->wait(v, -1);	/* it reads the last frame's data */
		videopart(v, Vdata, v->data, v->ndata);
		return;

	case Vdata:
		if((s = videodev->decode(v, v->param, v->nparam, v->ndata)) != nil)
			error(s);
		break;
	}
	videopart(v, Vhead, v->msg, 5);
}

static long
videowrite(Client *cl, Vstream *v, uchar *a, long n)
{
	uchar *e;
	ulong m;

	eqlock(v);
	if(waserror()){
		v->dead = 1;
		qunlock(v);
		nexterror();
	}
	if(v->dead)
		error("video stream failed");
	if(v->want == 0)
		videopart(v, Vhead, v->msg, 5);
	for(e = a+n; a < e; a += m){
		m = v->want - v->got;
		if(m > e-a)
			m = e-a;
		memmove(v->p + v->got, a, m);
		v->got += m;
		if(v->got == v->want)
			videomesg(cl, v);
	}
	poperror();
	qunlock(v);
	return n;
}

static void
videoclose(Vstream *v)
{
	if(v->open){
		videodev->wait(v, -1);
		dlock();
		videodev->close(v);
		dunlock();
	}
	free(v->param);
	free(v);
}

long
drawread(Chan *c, void *a, long n, vlong off)
{
	int index, m;
	ulong red, green, blue;
	Client *cl;
	uchar *p;
	Refresh *r;
	DImage *di;
	Memimage *i;
	ulong offset = off;
	uvlong msc;
	vlong ust;
	Vstream *v;
	char buf[80];

	if(c->qid.type & QTDIR)
		return devdirread(c, a, n, 0, 0, drawgen);
	if(QID(c->qid) == Qwinname)
		return readstr(off, a, n, screenname);

	if(QID(c->qid) == Qvblank){
		cl = openclient(c);
		vbready();
		vblank(clientvb(cl), &msc, &ust);
		snprint(buf, sizeof buf, "msc %llud ust %lld shown %lud held %d\n",
			msc, ust, cl->nflush, sdraw.softscreen);
		return readstr(0, a, n, buf);
	}
	if(QID(c->qid) == Qvideo){
		v = c->aux;
		snprint(buf, sizeof buf, "%s frames %lud bad %lud busy %llud\n",
			videodev->name, v->frames, v->bad, v->busy);
		return readstr(off, a, n, buf);
	}
	dlock();
	if(waserror()){
		dunlock();
		nexterror();
	}
	cl = drawclient(c);
	switch(QID(c->qid)){
	case Qstats:
		p = malloc((Nstat*Nwhy+2)*32);
		if(p == nil)
			error(Enomem);
		drawstats(cl, (char*)p, (Nstat*Nwhy+2)*32);
		n = readstr(offset, a, n, (char*)p);
		free(p);
		break;

	case Qctl:
		if(n < 12*12)
			error(Eshortread);
		if(cl->infoid < 0)
			error(Enodrawimage);
		if(cl->infoid == 0){
			i = screenimage;
			if(i == nil)
				error(Enodrawimage);
		}else{
			di = drawlookup(cl, cl->infoid, 1);
			if(di == nil)
				error(Enodrawimage);
			i = di->image;
		}
		m = sprint(a, "%11d %11d %11s %11d %11d %11d %11d %11d %11d %11d %11d %11d",
			cl->clientid, cl->infoid, chantostr(buf, i->chan), (i->flags&Frepl)==Frepl,
			i->r.min.x, i->r.min.y, i->r.max.x, i->r.max.y,
			i->clipr.min.x, i->clipr.min.y, i->clipr.max.x, i->clipr.max.y);
		((char*)a)[m++] = ' ';
		/* the image's dpi, 0 if not known, for a reader with room for 13 fields */
		if(n >= 13*12)
			m += sprint((char*)a+m, "%11d ", imagedpi(i));
		/* and the order of its monitor's stripes, with room for 14 */
		if(n >= 14*12)
			m += sprint((char*)a+m, "%11d ", imagesubpix(i));
		n = m;
		cl->infoid = -1;
		break;

	case Qcolormap:
		p = malloc(4*12*256+1);
		if(p == 0)
			error(Enomem);
		m = 0;
		for(index = 0; index < 256; index++){
			getcolor(index, &red, &green, &blue);
			m += sprint((char*)p+m, "%11d %11lud %11lud %11lud\n", index, red>>24, green>>24, blue>>24);
		}
		n = readstr(offset, a, n, (char*)p);
		free(p);
		break;

	case Qdata:
		if(cl->readdata == nil)
			error("no draw data");
		if(n < cl->nreaddata)
			error(Eshortread);
		n = cl->nreaddata;
		memmove(a, cl->readdata, cl->nreaddata);
		free(cl->readdata);
		cl->readdata = nil;
		break;

	case Qrefresh:
		if(n < 5*4)
			error(Ebadarg);
		for(;;){
			if(cl->refreshme || cl->refresh)
				break;
			dunlock();
			if(waserror()){
				dlock();
				nexterror();
			}
			eqlock(&cl->refq);
			if(waserror()){
				qunlock(&cl->refq);
				nexterror();
			}
			sleep(&cl->refrend, drawrefactive, cl);
			poperror();
			qunlock(&cl->refq);
			poperror();
			dlock();
		}
		p = a;
		while(cl->refresh && n>=5*4){
			r = cl->refresh;
			BPLONG(p+0*4, r->dimage->id);
			BPLONG(p+1*4, r->r.min.x);
			BPLONG(p+2*4, r->r.min.y);
			BPLONG(p+3*4, r->r.max.x);
			BPLONG(p+4*4, r->r.max.y);
			cl->refresh = r->next;
			free(r);
			p += 5*4;
			n -= 5*4;
		}
		cl->refreshme = 0;
		n = p-(uchar*)a;
		break;
	}
	dunlock();
	poperror();
	return n;
}

void
drawwakeall(void)
{
	Client *cl;
	int i;

	for(i=0; i<sdraw.nclient; i++){
		cl = sdraw.client[i];
		if(cl && (cl->refreshme || cl->refresh))
			wakeup(&cl->refrend);
	}
}

static long
drawwrite(Chan *c, void *a, long n, vlong)
{
	char buf[128], *fields[4], *q;
	Client *cl;
	int i, m, red, green, blue, x;
	ulong tocpu, togpu;

	if(c->qid.type & QTDIR)
		error(Eisdir);
	/* a kernel dump has the screen: nothing drawn over it */
	if(consdump)
		error("kernel dump on the screen");
	if(QID(c->qid) == Qvideo)
		return videowrite(openclient(c), c->aux, a, n);
	dlock();
	if(waserror()){
		drawwakeall();
		dunlock();
		nexterror();
	}
	cl = drawclient(c);
	switch(QID(c->qid)){
	case Qctl:
		if(n != 4)
			error("unknown draw control request");
		cl->infoid = BGLONG((uchar*)a);
		break;

	case Qcolormap:
		m = n;
		n = 0;
		while(m > 0){
			x = m;
			if(x > sizeof(buf)-1)
				x = sizeof(buf)-1;
			q = memccpy(buf, a, '\n', x);
			if(q == 0)
				break;
			i = q-buf;
			n += i;
			a = (char*)a + i;
			m -= i;
			*q = 0;
			if(tokenize(buf, fields, nelem(fields)) != 4)
				error(Ebadarg);
			i = strtoul(fields[0], 0, 0);
			red = strtoul(fields[1], 0, 0);
			green = strtoul(fields[2], 0, 0);
			blue = strtoul(fields[3], &q, 0);
			if(fields[3] == q)
				error(Ebadarg);
			if(red>255 || green>255 || blue>255 || i<0 || i>255)
				error(Ebadarg);
			red |= red<<8;
			red |= red<<16;
			green |= green<<8;
			green |= green<<16;
			blue |= blue<<8;
			blue |= blue<<16;
			setcolor(i, red, green, blue);
		}
		break;

	case Qdata:
		tocpu = memtocpu;
		togpu = memtogpu;
		if(waserror()){
			cl->tocpu += memtocpu - tocpu;
			cl->togpu += memtogpu - togpu;
			nexterror();
		}
		drawmesg(cl, a, n);
		poperror();
		cl->tocpu += memtocpu - tocpu;
		cl->togpu += memtogpu - togpu;
		drawwakeall();
		break;

	default:
		error(Ebadusefd);
	}
	dunlock();
	poperror();
	return n;
}

uchar*
drawcoord(uchar *p, uchar *maxp, int oldx, int *newx)
{
	int b, x;

	if(p >= maxp)
		error(Eshortdraw);
	b = *p++;
	x = b & 0x7F;
	if(b & 0x80){
		if(p+1 >= maxp)
			error(Eshortdraw);
		x |= *p++ << 7;
		x |= *p++ << 15;
		if(x & (1<<22))
			x |= ~0<<23;
	}else{
		if(b & 0x40)
			x |= ~0<<7;
		x += oldx;
	}
	*newx = x;
	return p;
}

static int
vdrawunpack(uchar *b, ulong n, char *fmt, va_list va)
{
	Rectangle *r;
	Point *p;
	Warp *w;
	uchar *a, *e;

	a = b;
	e = b+n;
	while(*fmt != 0)
		switch(*fmt++){
		case 'b':
			if(a+1 > e)
				error(Eshortdraw);
			*va_arg(va, int*) = *a++;
			break;
		case 's':
			if(a+2 > e)
				error(Eshortdraw);
			*va_arg(va, int*) = BGSHORT(a);
			a += 2;
			break;
		case 'l':
			if(a+4 > e)
				error(Eshortdraw);
			*va_arg(va, ulong*) = BGLONG(a);
			a += 4;
			break;
		case 'P':
			if(a+2*4 > e)
				error(Eshortdraw);
			p = va_arg(va, Point*);
			p->x = BGLONG(a);
			p->y = BGLONG(a+4);
			a += 2*4;
			break;
		case 'R':
			if(a+4*4 > e)
				error(Eshortdraw);
			r = va_arg(va, Rectangle*);
			r->min.x = BGLONG(a);   r->min.y = BGLONG(a+4);
			r->max.x = BGLONG(a+8); r->max.y = BGLONG(a+12);
			a += 4*4;
			break;
		case 'M':
			if(a+3*3*4 > e)
				error(Eshortdraw);
			w = va_arg(va, Warp*);
			w->m[0][0] = BGLONG(a);    w->m[0][1] = BGLONG(a+4);  w->m[0][2] = BGLONG(a+8);
			w->m[1][0] = BGLONG(a+12); w->m[1][1] = BGLONG(a+16); w->m[1][2] = BGLONG(a+20);
			w->m[2][0] = BGLONG(a+24); w->m[2][1] = BGLONG(a+28); w->m[2][2] = BGLONG(a+32);
			a += 3*3*4;
			break;
		case 'z':
			if(a+1+a[0] > e)
				error(Eshortdraw);
			*va_arg(va, int*) = *a;
			*va_arg(va, void**) = a+1;
			a += 1+a[0];
			break;
		case '_':
			if(++a > e)
				error(Eshortdraw);
			break;
		default:
			error("unknown unpack field format specifier");
		}

	return a - b;
}

static int
drawunpack(uchar *b, ulong n, char *fmt, ...)
{
	va_list va;
	int rc;

	va_start(va, fmt);
	rc = vdrawunpack(b, n, fmt, va);
	va_end(va);
	return rc;
}

static void
printmesg(char *fmt, uchar *a, int plsprnt)
{
	char buf[256];
	char *p, *q;
	int s;

	if(1|| plsprnt==0){
		SET(s,q,p);
		USED(fmt, a, buf, p, q, s);
		return;
	}
	q = buf;
	*q++ = *a++;
	for(p=fmt; *p; p++){
		switch(*p){
		case 'l':
			q += sprint(q, " %ld", (long)BGLONG(a));
			a += 4;
			break;
		case 'L':
			q += sprint(q, " %.8lux", (ulong)BGLONG(a));
			a += 4;
			break;
		case 'R':
			q += sprint(q, " [%d %d %d %d]", BGLONG(a), BGLONG(a+4), BGLONG(a+8), BGLONG(a+12));
			a += 16;
			break;
		case 'P':
			q += sprint(q, " [%d %d]", BGLONG(a), BGLONG(a+4));
			a += 8;
			break;
		case 'M':
			q += sprint(q, " [[%d %d %d][%d %d %d][%d %d %d]]",
				BGLONG(a),    BGLONG(a+4),  BGLONG(a+8),
				BGLONG(a+12), BGLONG(a+16), BGLONG(a+20),
				BGLONG(a+24), BGLONG(a+28), BGLONG(a+32));
			a += 36;
			break;
		case 'b':
			q += sprint(q, " %d", *a++);
			break;
		case 's':
			q += sprint(q, " %d", BGSHORT(a));
			a += 2;
			break;
		case 'S':
			q += sprint(q, " %.4ux", BGSHORT(a));
			a += 2;
			break;
		case 'z':
			q += sprint(q, " %.*q", (int)*a, (char*)(a+1));
			a += 1 + *a;
			break;
		}
	}
	*q++ = '\n';
	*q = 0;
	iprint("%.*s", (int)(q-buf), buf);
}

/*
 * Triangles ('T') and video ('V') in bands of rows shared out among
 * kprocs, one for each processor but this one. Bands touch disjoint
 * pixels of dst and the depth buffer, so the result is that of one
 * _memtridraw or _memyuvdraw. The caller holds drawlock, so there
 * is one job at a time.
 *
 * The caller draws bands until none is left unclaimed, and then waits
 * only for bands a helper has begun: a helper slow to run, its
 * processor busy, finds nothing left and costs the caller nothing.
 * A message is often less work than an idle processor takes to notice
 * a woken kproc, so helpers stay awake, yielding to other processes,
 * until the client's flush ('v') ends the frame, or for Spin ticks
 * without a band.
 */
enum
{
	Minband	= 16,	/* rows */
	Minarea	= 64*64,	/* pixels: smaller areas are not split */
	Maxhelp	= 15,
	Spin	= 2,	/* ticks */
};

typedef struct Tjob Tjob;
typedef struct Thelp Thelp;

struct Tjob
{
	Lock;
	Memtriparam	*par;
	Memyuvparam	*video;	/* the job instead, if not nil */
	Rectangle	r;
	Point	zoff;
	int	h;	/* rows per band */
	int	nband;
	int	next;	/* the next band to claim */
	int	busy;	/* bands helpers are drawing */
	Rendez	done;
};

struct Thelp
{
	Rendez;
	int	go;
};

static Tjob	tjob;
static Thelp	thelp[Maxhelp];
static int	nthelp;
static int	tframe;	/* bands drawn since the last flush */

/* claim and draw bands until none is left; a helper counts its own */
static void
tbands(int helper)
{
	Tjob *j;
	Rectangle r;
	int b, idle;

	j = &tjob;
	for(;;){
		lock(j);
		if(j->next >= j->nband){
			unlock(j);
			return;
		}
		b = j->next++;
		j->busy += helper;
		r = j->r;
		r.min.y += b*j->h;
		if(r.min.y + j->h < r.max.y)
			r.max.y = r.min.y + j->h;
		unlock(j);
		if(j->video != nil)
			_memyuvdraw(j->video, r);
		else
			_memtridraw(j->par, r, j->zoff);
		if(helper){
			lock(j);
			idle = --j->busy == 0;
			unlock(j);
			if(idle)
				wakeup(&j->done);
		}
	}
}

static int
tgo(void *a)
{
	return ((Thelp*)a)->go;
}

static int
tidle(void*)
{
	return tjob.busy == 0;
}

static void
thelper(void *a)
{
	Thelp *h;
	ulong t;

	h = a;
	for(;;){
		t = m->ticks;
		while(!h->go && tframe && m->ticks - t < Spin){
			if(tjob.next < tjob.nband){
				tbands(1);
				t = m->ticks;
			}
			yield();
			coherence();
		}
		while(waserror())
			;
		sleep(h, tgo, h);
		poperror();
		h->go = 0;
		tbands(1);
	}
}

/* par or, if not nil, video, clipped to clipr; 0 if too small to split */
static int
inbands(Memtriparam *par, Memyuvparam *video, Rectangle clipr, Point zoff)
{
	static int started;
	Tjob *j;
	int i, n;

	if(!started){
		started = 1;
		nthelp = conf.nmach-1;
		if(nthelp > Maxhelp)
			nthelp = Maxhelp;
		for(i=0; i<nthelp; i++)
			kproc("drawtri", thelper, &thelp[i]);
	}
	n = Dy(clipr)/Minband;
	if(nthelp == 0 || n < 2 || Dx(clipr)*Dy(clipr) < Minarea)
		return 0;
	if(n > 4*(nthelp+1))
		n = 4*(nthelp+1);
	j = &tjob;
	lock(j);
	j->par = par;
	j->video = video;
	j->r = clipr;
	j->zoff = zoff;
	j->h = (Dy(clipr)+n-1)/n;
	j->nband = (Dy(clipr)+j->h-1)/j->h;
	j->next = 0;
	unlock(j);
	tframe = 1;
	for(i=0; i<nthelp && i<j->nband-1; i++){
		thelp[i].go = 1;
		wakeup(&thelp[i]);
	}
	tbands(0);
	while(waserror())
		;
	while(!tidle(nil))
		sleep(&j->done, tidle, nil);
	poperror();
	return 1;
}

/* a GPU's 'T', set by its driver; 0 leaves the call to memdraw */
int (*gputri)(Memtriparam*, Rectangle, Point);
/* the same of one that runs vertex parts, for a par->verts */
int (*gpuverts)(Memtriparam*, Rectangle, Point);

void
memtridraw(Memtriparam *par, Rectangle clipr, Point zoff)
{
	int drew;

	memtrimips(par);
	memchanged(par->dst);
	gpuleft("engine");
	drew = 0;
	if(par->verts != nil){
		if(gpuverts != nil)
			drew = gpuverts(par, clipr, zoff);
		if(!drew){
			memprogdraw(par, clipr, zoff);
			return;
		}
	}else if(gputri != nil)
		drew = gputri(par, clipr, zoff);
	countpiece(drew);
	if(drew){
		memgpudrew(par->dst);
		if(par->zbuf != nil && par->mode & (Zwrite|Gstencil))
			memgpudrew(par->zbuf);
		return;
	}
	memtrisync(par, clipr, zoff);
	if(!inbands(par, nil, clipr, zoff))
		_memtridraw(par, clipr, zoff);
}

/* a GPU's memyuvdraw, set by its driver; 0 leaves the picture to memdraw */
int (*gpuyuv)(Memyuvparam*, Rectangle);
ulong gpuyuvs;	/* it drew */

void
memyuvdraw(Memyuvparam *par, Rectangle clipr)
{
	static Memdrawparam avoid;

	memchanged(par->dst);
	gpuleft("engine");
	if(gpuyuv != nil && !_memyuvdirect(par))
		gpuleft("dst");
	if(gpuyuv != nil && _memyuvdirect(par)){
		/* keep a software cursor out of the way, as memyuvsync does */
		avoid.dst = par->dst;
		avoid.r = clipr;
		hwdraw(&avoid);
		if(gpuyuv(par, clipr)){
			gpuyuvs++;
			countpiece(1);
			memgpudrew(par->dst);
			return;
		}
	}
	countpiece(0);
	memyuvsync(par, clipr);
	/* the others go through memimagedraw, for one process at a time */
	if(!_memyuvdirect(par) || !inbands(nil, par, clipr, ZP))
		_memyuvdraw(par, clipr);
}

/* the 12 bytes of a stencil */
static void
getstencil(Stencil *s, uchar *a)
{
	int i;

	if(a[3] != 0)
		error("bad triangle mode");
	for(i=4; i<Stencilsize; i++)
		if(a[i] >= Nstencilop)
			error("bad triangle mode");
	s->ref = a[0];
	s->rmask = a[1];
	s->wmask = a[2];
	s->front.func = a[4];
	s->front.fail = a[5];
	s->front.zfail = a[6];
	s->front.pass = a[7];
	s->back.func = a[8];
	s->back.fail = a[9];
	s->back.zfail = a[10];
	s->back.pass = a[11];
}

/*
 * 'G' dstid[4] zid[4] progid[4] mode[4] vid[4] iid[4] base[4]
 * first[4] ni[4] ns[1] ns*(srcid[4] how[4]) and, with Gstencil in
 * mode, 12 bytes of it; returns its length.
 */
static int
drawtrismesg(Client *client, uchar *a, int n)
{
	enum { Hdr = 1+9*4+1 };
	static Memtrisrc src[255];	/* drawlock is held */
	Memimage *vb, *ib;
	Memtriparam par;
	DImage *di;
	Memprog *code;
	Gverts g;
	Stencil stencil;
	ulong mode, ni;
	int dstid, i, ns, w, len, pixels;

	if(n < Hdr)
		error(Eshortdraw);
	ns = a[Hdr-1];
	mode = BGLONG(a+13);
	len = Hdr + 8*ns;
	if(mode & Gstencil)
		len += Stencilsize;
	if(n < len)
		error(Eshortdraw);
	memset(&par, 0, sizeof par);
	dstid = BGLONG(a+1);
	par.dst = drawimage(client, dstid);
	vb = ib = nil;
	code = nil;
	if(BGLONG(a+5) != 0)
		par.zbuf = drawimage(client, BGLONG(a+5));
	if(BGLONG(a+17) != 0)
		vb = drawimage(client, BGLONG(a+17));
	if(BGLONG(a+21) != 0)
		ib = drawimage(client, BGLONG(a+21));
	g.base = BGLONG(a+25);
	g.first = BGLONG(a+29);
	ni = BGLONG(a+33);
	if(BGLONG(a+9) != 0){
		di = drawlookup(client, BGLONG(a+9), 1);
		if(di == nil)
			error(Enodrawimage);
		if(di->prog == 0 && di->code == nil)
			error(Ebadprog);
		par.prog = di->prog;
		par.arg = di->arg;
		code = di->code;
	}
	g.size = builtins[par.prog].vsize;
	if(code != nil)
		g.size = code->vsize;
	if(ns != (code != nil ? code->nsrc : builtins[par.prog].nsrc))
		error("bad source count");
	for(i=0; i<ns; i++){
		src[i].i = drawimage(client, BGLONG(a+Hdr+8*i));
		src[i].sp = ZP;
		src[i].how = BGLONG(a+Hdr+8*i+4);
		src[i].mip = nil;
	}
	par.op = drawtriop(client);
	if(ni%3 != 0)
		error("bad vertex count");
	if((mode&~(Gmodemask&~Gsmooth|Gstencil)) != 0 || (mode&Cullmask) == Cullmask)
		error("bad triangle mode");
	if(mode & Gstencil)
		getstencil(&stencil, a+Hdr+8*ns);
	for(i=0; i<ns; i++)
		if((src[i].how&~Ghowmask) != 0 || par.prog == Pyuv && (src[i].how&Gmip) != 0)
			error("bad source mode");
	pixels = code != nil && code->npix > 0;
	/* half floats need a pixel part to say what they are */
	if(isbuf(par.dst) && (par.dst->chan != ABGR64 || !pixels))
		error(Emisbuf);
	for(i=0; i<ns; i++){
		if(!isbuf(src[i].i))
			continue;
		if(!pixels || !iszbuf(src[i].i) && !isfloatchan(src[i].i->chan))
			error(Emisbuf);
		/* it may read a depth buffer that it does not draw with */
		if(par.zbuf != nil && par.zbuf->data == src[i].i->data)
			error(Emisbuf);
		if(src[i].i->chan != ABGR64 && (src[i].how&(Gsmooth|Gmip)) != 0)
			error("bad source mode");
	}
	par.mode = mode;
	if(ns > 0){
		par.src = src[0].i;
		par.mode |= src[0].how;
		par.more = src+1;
		par.nmore = ns-1;
	}
	if(pixels)
		par.code = code;
	if(par.prog == Pyuv){
		if(!memyuvok(src[0].i, src[1].i, src[2].i))
			error(Ebadplanes);
		/* u, v count from the luma plane's corner, and a chroma plane from its own */
		for(i=1; i<ns; i++)
			src[i].sp = subpt(src[i].i->r.min, src[0].i->r.min);
	}
	checkzbuf(par.zbuf);
	if(mode & Gstencil){
		if(par.zbuf == nil)
			par.mode &= ~Gstencil;	/* nothing to test */
		else if(par.zbuf->chan != Z24S8)
			error(Ebaddepth);
		par.stencil = &stencil;
	}
	g.v = g.i = nil;
	g.vb = vb;
	g.ib = ib;
	g.nv = 0;
	if(vb != nil){
		g.v = bufbytes(vb, g.size);
		g.nv = Dy(vb->r);
	}
	w = 0;
	if(ib != nil){
		g.i = bufbytes(ib, 0);
		w = Dx(ib->r)/2;
	}
	if(ni != 0){
		if(vb == nil)
			error(Ebadvbuf);
		if(ib != nil && (uvlong)g.first + ni > (uvlong)w*Dy(ib->r)
		|| ib == nil && (uvlong)g.base + g.first + ni > g.nv)
			error(Ebadvindex);
		callwhy = -1;
		g.code = par.code;
		if(code != nil && code->nvert > 0)
			drawprogram(dstid, code, &par, &g, ni);
		else
			drawbuffers(dstid, &par, &g, ni);
		countcall(client, SG);
	}
	return len;
}

void
drawmesg(Client *client, void *av, int n)
{
	int c, m, y, dstid, scrnid, ni, ci, j, nw, e0, e1, op, ox, oy, oesize, esize, doflush;
	int refresh, repl;
	uchar *u, *a;
	char *fmt;
	ulong value, chan, mode;
	Rectangle r, clipr;
	Point p, q, *pp, sp;
	Memimage *i, *bg, *dst, *src, *mask, *zb;
	Vertex *vp;
	Memimage *l, **lp;
	Memscreen *scrn;
	DImage *font, *ll, *di, *ddst, *dsrc;
	DName *dn;
	DScreen *dscrn;
	FChar *fc;
	Refx *refx;
	CScreen *cs;
	Refreshfn reffn;
	Warp w;
	Comp *cp;

	a = av;
	m = 0;
	fmt = nil;
	if(waserror()){
		if(fmt) printmesg(fmt, a, 1);
	/*	iprint("error: %s\n", up->errstr);	*/
		nexterror();
	}
	while((n-=m) > 0){
		USED(fmt);
		a += m;
		switch(*a){
		default:
			error("bad draw command");
		/* new allocate: 'b' id[4] screenid[4] refresh[1] chan[4] repl[1] R[4*4] clipR[4*4] rrggbbaa[4] */
		case 'b':
			printmesg(fmt="LLbLbRRL", a, 0);
			m = drawunpack(a, n, "_llblbRRl", &dstid, &scrnid, &refresh, &chan, &repl, &r, &clipr, &value);
			chan = widechan(chan);
			if(drawlookup(client, dstid, 0))
				error(Eimageexists);
			if(scrnid){
				dscrn = drawlookupscreen(client, scrnid, &cs);
				scrn = dscrn->screen;
				if(repl || chan!=scrn->image->chan || isbufchan(chan))
					error("image parameters incompatible with screen");
				reffn = nil;
				if(compof(scrn) != nil)
					refresh = Refbackup;
				switch(refresh){
				case Refbackup:
					break;
				case Refnone:
					reffn = memlnorefresh;
					break;
				case Refmesg:
					reffn = drawrefresh;
					break;
				default:
					error("unknown refresh method");
				}
				/*
				 * composed, a new window paints nothing on the
				 * screen: it is filled behind the cover, and
				 * shows when the screen is next composed, not
				 * while a hold keeps what the screen shows.  It
				 * is put there by relinking: the cover put back
				 * over it would read the screen under it into
				 * its backing store, slow from a framebuffer.
				 */
				cp = compof(scrn);
				l = memlalloc(scrn, r, reffn, 0, cp != nil? DNofill : value);
				if(l == 0)
					error(Edrawmem);
				if(cp != nil){
					compbehind(cp, &l, 1);
					if(value != DNofill)
						compfill(l, value);
					compdamage(cp, l->layer->screenr);
				}else
					addflush(l->layer->screenr);
				l->clipr = clipr;
				rectclip(&l->clipr, r);
				if(drawinstall(client, dstid, l, dscrn) == 0){
					memldelete(l);
					error(Edrawmem);
				}
				dscrn->ref++;
				if(reffn){
					refx = nil;
					if(reffn == drawrefresh){
						refx = malloc(sizeof(Refx));
						if(refx == 0){
							drawuninstall(client, dstid);
							error(Edrawmem);
						}
						if(waserror()){
							free(refx);
							nexterror();
						}
						refx->client = client;
						refx->dimage = drawlookup(client, dstid, 1);
						poperror();
					}
					memlsetrefresh(l, reffn, refx);
				}
				continue;
			}
			i = allocmemimage(r, chan);
			if(i == 0)
				error(Edrawmem);
			if(repl)
				i->flags |= Frepl;
			i->clipr = clipr;
			if(!repl)
				rectclip(&i->clipr, r);
			if(drawinstall(client, dstid, i, 0) == 0){
				freememimage(i);
				error(Edrawmem);
			}
			memfillcolor(i, value);
			continue;

		/* DEPRECATED in favor of 'w' */
		case 'a':
			error("deprecated draw command");

		/* allocate screen: 'A' id[4] imageid[4] fillid[4] public[1] */
		case 'A':
			printmesg(fmt="LLLb", a, 1);
			m = drawunpack(a, n, "_lllb", &dstid, &ci, &ni, &value);
			if(dstid == 0)
				error(Ebadarg);
			if(drawlookupdscreen(dstid))
				error(Escreenexists);
			ddst = drawlookup(client, ci, 1);
			dsrc = drawlookup(client, ni, 1);
			if(ddst==0 || dsrc==0)
				error(Enodrawimage);
			nobuf(ddst->image, dsrc->image);
			if(drawinstallscreen(client, 0, dstid, ddst, dsrc, value) == 0)
				error(Edrawmem);
			continue;

		/* set repl and clip: 'c' dstid[4] repl[1] clipR[4*4] */
		case 'c':
			printmesg(fmt="LbR", a, 0);
			m = drawunpack(a, n, "_lbR", &dstid, &repl, &clipr);
			ddst = drawlookup(client, dstid, 1);
			if(ddst == nil)
				error(Enodrawimage);
			if(ddst->name)
				error("cannot change repl/clipr of shared image");
			dst = ddst->image;
			if(repl)
				dst->flags |= Frepl;
			dst->clipr = clipr;
			continue;

		/* draw: 'd' dstid[4] srcid[4] maskid[4] R[4*4] P[2*4] P[2*4] */
		case 'd':
			printmesg(fmt="LLLRPP", a, 0);
			m = drawunpack(a, n, "_lllRPP", &dstid, &ci, &ni, &r, &p, &q);
			dst = drawimage(client, dstid);
			src = drawimage(client, ci);
			mask = drawimage(client, ni);
			op = drawclientop(client);
			if(isbuf(dst) || isbuf(src) || isbuf(mask)){
				/* only a raw copy (§2.1) */
				if(dst->chan != src->chan || op != S || isbuf(mask) || !isopaque(mask))
					error(Emisbuf);
				membufcopy(dst, r, src, p);
				continue;
			}
			memdraw(dst, r, src, p, mask, q, op);
			dstflush(dstid, dst, r);
			continue;

		/* toggle debugging: 'D' val[1] */
		case 'D':
			printmesg(fmt="b", a, 0);
			m = drawunpack(a, n, "_b", &value);
			continue;

		/* ellipse: 'e' dstid[4] srcid[4] center[2*4] a[4] b[4] thick[4] sp[2*4] alpha[4] phi[4]*/
		case 'e':
		case 'E':
			printmesg(fmt="LLPlllPll", a, 0);
			m = drawunpack(a, n, "_llPlllPll", &dstid, &ci, &p, &e0, &e1, &j, &sp, &ox, &oy);
			dst = drawimage(client, dstid);
			src = drawimage(client, ci);
			nobuf(dst, src);
			if(e0<0 || e1<0)
				error("invalid ellipse semidiameter");
			if(j < 0)
				error("negative ellipse thickness");
			c = j;
			if(*a == 'E')
				c = -1;
			op = drawclientop(client);
			/* high bit indicates arc angles are present */
			if(ox & (1<<31)){
				if((ox & (1<<30)) == 0)
					ox &= ~(1<<31);
				memarc(dst, p, e0, e1, c, src, sp, ox, oy, op);
			}else
				memellipse(dst, p, e0, e1, c, src, sp, op);
			dstflush(dstid, dst, Rect(p.x-e0-j, p.y-e1-j, p.x+e0+j+1, p.y+e1+j+1));
			continue;

		/* free: 'f' id[4] */
		case 'f':
			printmesg(fmt="L", a, 1);
			m = drawunpack(a, n, "_l", &dstid);
			ll = drawlookup(client, dstid, 0);
			if(ll && ll->dscreen && ll->dscreen->owner != client)
				ll->dscreen->owner->refreshme = 1;
			drawuninstall(client, dstid);
			continue;

		/* free screen: 'F' id[4] */
		case 'F':
			printmesg(fmt="L", a, 1);
			m = drawunpack(a, n, "_l", &scrnid);
			drawlookupscreen(client, scrnid, &cs);
			drawuninstallscreen(client, cs);
			continue;

		/* initialize font: 'i' fontid[4] nchars[4] ascent[1] */
		case 'i':
			printmesg(fmt="Llb", a, 1);
			m = drawunpack(a, n, "_llb", &dstid, &ni, &j);
			if(dstid == 0)
				error("cannot use display as font");
			font = drawlookup(client, dstid, 1);
			if(font == 0)
				error(Enodrawimage);
			if(font->image->layer)
				error("cannot use window as font");
			nobuf(font->image, nil);
			if(ni<=0 || ni>4096)
				error("bad font size (4096 chars max)");
			free(font->fchar);	/* should we complain if non-zero? */
			font->fchar = malloc(ni*sizeof(FChar));
			if(font->fchar == 0)
				error("no memory for font");
			memset(font->fchar, 0, ni*sizeof(FChar));
			font->nfchar = ni;
			font->ascent = j;
			/* a font in colour is smoothed by the stripes: an alpha for each */
			if((font->image->flags&(Fbytes|Fgrey|Fcmap|Falpha)) == Fbytes)
				font->image->flags |= Fcomp;
			continue;

		/* load character: 'l' fontid[4] srcid[4] index[2] R[4*4] P[2*4] left[1] width[1] */
		case 'l':
			printmesg(fmt="LLSRPbb", a, 0);
			m = drawunpack(a, n, "_llsRPbb", &dstid, &ni, &ci, &r, &p, &c, &j);
			font = drawlookup(client, dstid, 1);
			if(font == 0)
				error(Enodrawimage);
			if(font->nfchar == 0)
				error(Enotfont);
			src = drawimage(client, ni);
			nobuf(src, nil);
			if(ci >= font->nfchar)
				error(Eindex);
			memdraw(font->image, r, src, p, memopaque, p, S);
			fc = &font->fchar[ci];
			fc->minx = r.min.x;
			fc->maxx = r.max.x;
			fc->miny = r.min.y;
			fc->maxy = r.max.y;
			fc->left = c;
			fc->width = j;
			continue;

		/* draw line: 'L' dstid[4] p0[2*4] p1[2*4] end0[4] end1[4] radius[4] srcid[4] sp[2*4] */
		case 'L':
			printmesg(fmt="LPPlllLP", a, 0);
			m = drawunpack(a, n, "_lPPllllP", &dstid, &p, &q, &e0, &e1, &j, &ci, &sp);
			dst = drawimage(client, dstid);
			if(j < 0)
				error("negative line width");
			src = drawimage(client, ci);
			nobuf(dst, src);
			op = drawclientop(client);
			memline(dst, p, q, e0, e1, j, src, sp, op);
			/* avoid memlinebbox if possible */
			if(dstid==0 || dst->layer!=nil){
				/* BUG: this is terribly inefficient: update maximal containing rect*/
				r = memlinebbox(p, q, e0, e1, j);
				dstflush(dstid, dst, insetrect(r, -(1+1+j)));
			}
			continue;

		/* create image mask: 'm' newid[4] id[4] */
/*
 *
		case 'm':
			printmesg("LL", a, 0);
			m = drawunpack(a, n, "_ll", &dstid, &ci);
			break;
 *
 */

		/* attach to a named image: 'n' dstid[4] j[1] name[j] */
		case 'n':
			printmesg(fmt="Lz", a, 0);
			m = drawunpack(a, n, "_lz", &dstid, &j, &u);
			if(j == 0)	/* give me a non-empty name please */
				error(Eshortdraw);
			if(drawlookup(client, dstid, 0))
				error(Eimageexists);
			if(drawbuiltin(client, dstid, j, (char*)u)){
				client->infoid = dstid;
				continue;
			}
			dn = drawlookupname(j, (char*)u);
			if(dn == nil)
				error(Enoname);
			if(drawinstall(client, dstid, dn->dimage->image, 0) == 0)
				error(Edrawmem);
			di = drawlookup(client, dstid, 0);
			if(di == 0)
				error("draw: cannot happen");
			di->vers = dn->vers;
			di->name = smalloc(j+1);
			di->fromname = dn->dimage;
			di->fromname->ref++;
			memmove(di->name, u, j);
			di->name[j] = 0;
			client->infoid = dstid;
			continue;

		/* name an image: 'N' dstid[4] in[1] j[1] name[j] */
		case 'N':
			printmesg(fmt="Lbz", a, 0);
			m = drawunpack(a, n, "_lbz", &dstid, &c, &j, &u);
			if(j == 0)	/* give me a non-empty name please */
				error(Eshortdraw);
			di = drawlookup(client, dstid, 0);
			if(di == 0)
				error(Enodrawimage);
			if(di->name)
				error(Enamed);
			if(c){
				if(j >= 8 && strncmp((char*)u, "builtin/", 8) == 0)
					error("image name reserved");
				drawaddname(client, di, j, (char*)u);
			}else{
				dn = drawlookupname(j, (char*)u);
				if(dn == nil)
					error(Enoname);
				if(dn->dimage != di)
					error(Ewrongname);
				drawdelname(dn);
			}
			continue;

		/* position window: 'o' id[4] r.min [2*4] screenr.min [2*4] */
		case 'o':
			printmesg(fmt="LPP", a, 0);
			m = drawunpack(a, n, "_lPP", &dstid, &p, &q);
			dst = drawimage(client, dstid);
			if(dst->layer){
				r = dst->layer->screenr;
				if((cp = compof(dst->layer->screen)) != nil)
					compdamage(cp, extent(cp, dst));
				if(cp != nil){
					ni = comporigin(cp, dst, p, q);
					compdamage(cp, extent(cp, dst));
				}else
					ni = memlorigin(dst, p, q);
				if(ni < 0)
					error("image origin failed");
				if(ni > 0){
					addflush(r);
					addflush(dst->layer->screenr);
					ll = drawlookup(client, dstid, 1);
					drawrefreshscreen(ll, client);
				}
			}
			continue;

		/* set compositing operator for next draw operation: 'O' op */
		case 'O':
			printmesg(fmt="b", a, 0);
			m = drawunpack(a, n, "_b", &client->op);
			continue;

		/* filled polygon: 'P' dstid[4] n[2] wind[4] ignore[2*4] srcid[4] sp[2*4] p0[2*4] dp[2*2*n] */
		/* polygon: 'p' dstid[4] n[2] end0[4] end1[4] radius[4] srcid[4] sp[2*4] p0[2*4] dp[2*2*n] */
		case 'p':
		case 'P':
			printmesg(fmt="LslllLPP", a, 0);
			m = drawunpack(a, n, "_lsllllP", &dstid, &ni, &e0, &e1, &c, &ci, &sp);
			dst = drawimage(client, dstid);
			j = 0;
			if(*a == 'p' && (j = c) < 0)
				error("negative polygon line width");
			src = drawimage(client, ci);
			nobuf(dst, src);
			ni++;
			pp = malloc(ni*sizeof(Point));
			if(pp == nil)
				error(Enomem);
			if(waserror()){
				free(pp);
				nexterror();
			}
			doflush = 0;
			if(dstid==0 || (screenimage && dst->layer && dst->layer->screen->image->data == screenimage->data))
				doflush = 1;	/* simplify test in loop */
			ox = oy = 0;
			esize = 0;
			u = a+m;
			for(y=0; y<ni; y++){
				q = p;
				oesize = esize;
				u = drawcoord(u, a+n, ox, &p.x);
				u = drawcoord(u, a+n, oy, &p.y);
				ox = p.x;
				oy = p.y;
				if(doflush){
					esize = j;
					if(*a == 'p'){
						if(y == 0){
							c = memlineendsize(e0);
							if(c > esize)
								esize = c;
						}
						if(y == ni-1){
							c = memlineendsize(e1);
							if(c > esize)
								esize = c;
						}
					}
					if(*a=='P' && e0!=1 && e0 !=~0)
						r = dst->clipr;
					else if(y > 0){
						r = Rect(q.x-oesize, q.y-oesize, q.x+oesize+1, q.y+oesize+1);
						combinerect(&r, Rect(p.x-esize, p.y-esize, p.x+esize+1, p.y+esize+1));
					}
					if(rectclip(&r, dst->clipr))		/* should perhaps be an arg to dstflush */
						dstflush(dstid, dst, r);
				}
				pp[y] = p;
			}
			if(y == 1)
				dstflush(dstid, dst, Rect(p.x-esize, p.y-esize, p.x+esize+1, p.y+esize+1));
			op = drawclientop(client);
			if(*a == 'p')
				mempoly(dst, pp, ni, e0, e1, j, src, sp, op);
			else
				memfillpoly(dst, pp, ni, e0, src, sp, op);
			poperror();
			free(pp);
			m = u-a;
			continue;

		/* triangles: 'T' dstid[4] zid[4] srcid[4] sp[2*4] mode[4] n[2] n*vertex */
		case 'T':
			printmesg(fmt="LLLPLs", a, 0);
			m = drawunpack(a, n, "_lllPls", &dstid, &j, &ci, &sp, &mode, &ni);
			dst = drawimage(client, dstid);
			zb = nil;
			if(j != 0)
				zb = drawimage(client, j);
			src = drawimage(client, ci);
			if(ni%3 != 0)
				error("bad vertex count");
			if((mode&~Gmodemask) != 0 || (mode&Cullmask) == Cullmask)
				error("bad triangle mode");
			nobuf(dst, src);
			checkzbuf(zb);
			/* decode and check it all before drawing */
			vp = malloc((ni ? ni : 1)*sizeof(Vertex));
			if(vp == nil)
				error(Enomem);
			if(waserror()){
				free(vp);
				nexterror();
			}
			u = drawvertices(a+m, a+n, vp, ni);
			op = drawtriop(client);
			callwhy = -1;
			if(memtriarea(dst, vp, ni, &r)){
				checkdepth(dst, zb, r);
				memltriangles(dst, zb, src, sp, vp, ni, mode, op);
				dstflush(dstid, dst, r);
			}
			countcall(client, ST);
			poperror();
			free(vp);
			m = u-a;
			continue;

		/* triangles from buffers: 'G' dstid[4] zid[4] progid[4] mode[4] vid[4] iid[4] base[4] first[4] ni[4] ns[1] ns*(srcid[4] how[4]) */
		case 'G':
			printmesg(fmt="LLLLLLLLLb", a, 0);
			m = drawtrismesg(client, a, n);
			continue;

		/* read: 'r' id[4] R[4*4] */
		case 'r':
			printmesg(fmt="LR", a, 0);
			m = drawunpack(a, n, "_lR", &dstid, &r);
			i = drawimage(client, dstid);
			if(!rectinrect(r, i->r))
				error(Ereadoutside);
			c = bytesperline(r, i->depth);
			c *= Dy(r);
			free(client->readdata);
			client->readdata = nil;
			if(c > 0){
				client->readdata = mallocz(c, 0);
				if(client->readdata == nil)
					error("readimage malloc failed");
			}
			client->nreaddata = memunload(i, r, client->readdata, c);
			if(client->nreaddata < 0){
				free(client->readdata);
				client->readdata = nil;
				error("bad readimage call");
			}
			continue;

		/* string: 's' dstid[4] srcid[4] fontid[4] P[2*4] clipr[4*4] sp[2*4] ni[2] ni*(index[2]) */
		/* stringbg: 'x' dstid[4] srcid[4] fontid[4] P[2*4] clipr[4*4] sp[2*4] ni[2] bgid[4] bgpt[2*4] ni*(index[2]) */
		case 's':
			printmesg(fmt="LLLPRPs", a, 0);
			m = drawunpack(a, n, "_lllPRPs", &dstid, &ci, &c, &p, &r, &sp, &ni);
			if(0){
		case 'x':
			printmesg(fmt="LLLPRPsLP", a, 0);
			m = drawunpack(a, n, "_lllPRPslP", &dstid, &ci, &c, &p, &r, &sp, &ni, &j, &q);
			}
			if(ni == 0)
				continue;
			u = a+m;
			m += ni*2;
			if(n < m)
				error(Eshortdraw);
			dst = drawimage(client, dstid);
			src = drawimage(client, ci);
			font = drawlookup(client, c, 1);
			if(font == 0)
				error(Enodrawimage);
			if(font->nfchar == 0)
				error(Enotfont);
			nobuf(dst, src);
			clipr = dst->clipr;
			dst->clipr = r;
			if(waserror()){
				dst->clipr = clipr;
				nexterror();
			}
			op = drawclientop(client);
			bg = dst;
			if(*a == 'x'){
				/* paint background */
				bg = drawimage(client, j);
				nobuf(bg, nil);
				r.min.x = p.x;
				r.min.y = p.y-font->ascent;
				r.max.x = p.x;
				r.max.y = r.min.y+Dy(font->image->r);
				j = ni;
				while(--j >= 0){
					ci = BGSHORT(u);
					if(ci<0 || ci>=font->nfchar)
						error(Eindex);
					r.max.x += font->fchar[ci].width;
					u += 2;
				}
				memdraw(dst, r, bg, q, memopaque, ZP, op);
				u -= 2*ni;
			}
			q = p;
			while(--ni >= 0){
				ci = BGSHORT(u);
				if(ci<0 || ci>=font->nfchar)
					error(Eindex);
				q = drawchar(dst, bg, q, src, &sp, font, ci, op);
				u += 2;
			}
			/* no letter reaches farther out than the font is high */
			j = Dy(font->image->r);
			r = Rect(p.x-j, p.y-font->ascent, q.x+j, p.y-font->ascent+j);
			if(rectclip(&r, dst->clipr))
				dstflush(dstid, dst, r);
			dst->clipr = clipr;
			poperror();
			continue;

		/* use public screen: 'S' id[4] chan[4] */
		case 'S':
			printmesg(fmt="Ll", a, 0);
			m = drawunpack(a, n, "_ll", &dstid, &chan);
			if(dstid == 0)
				error(Ebadarg);
			dscrn = drawlookupdscreen(dstid);
			if(dscrn==0 || (dscrn->public==0 && dscrn->owner!=client))
				error(Enodrawscreen);
			if(dscrn->screen->image->chan != chan)
				error("inconsistent chan");
			if(drawinstallscreen(client, dscrn, 0, 0, 0, 0) == 0)
				error(Edrawmem);
			continue;

		/* top or bottom windows: 't' top[1] nw[2] n*id[4] */
		case 't':
			printmesg(fmt="bsL", a, 0);
			m = drawunpack(a, n, "_bs", &c, &nw);
			if(nw == 0)
				continue;
			u = a+m;
			m += nw*4;
			if(n < m)
				error(Eshortdraw);
			lp = malloc(nw*sizeof(Memimage*));
			if(lp == 0)
				error(Enomem);
			if(waserror()){
				free(lp);
				nexterror();
			}
			dstid = BGLONG(u);
			for(j=0; j<nw; j++, u+=4){
				lp[j] = drawimage(client, BGLONG(u));
				if(lp[j]->layer == 0)
					error("images are not windows");
				if(lp[j]->layer->screen != lp[0]->layer->screen)
					error("images not on same screen");
			}
			cp = compof(lp[0]->layer->screen);
			if(c && cp != nil)
				compbehind(cp, lp, nw);
			else if(c)
				memltofrontn(lp, nw);
			else
				memltorearn(lp, nw);
			if(cp != nil){
				for(j=0; j<nw; j++)
					compdamage(cp, extent(cp, lp[j]));
			}
			if(screenimage && lp[0]->layer->screen->image->data == screenimage->data)
				for(j=0; j<nw; j++)
					addflush(lp[j]->layer->screenr);
			ll = drawlookup(client, dstid, 1);
			drawrefreshscreen(ll, client);
			poperror();
			free(lp);
			continue;

		/* compose a screen: 'K' screenid[4] maskid[4] shadowid[4] topshadowid[4] barshadowid[4] */
		case 'K':
			printmesg(fmt="LLLLL", a, 0);
			m = drawunpack(a, n, "_lllll", &scrnid, &dstid, &ci, &ni, &y);
			dscrn = drawlookupscreen(client, scrnid, &cs);
			compset(client, dscrn, dstid, ci, ni, y);
			continue;

		/* how to compose a window: 'k' id[4] how[1] edgeid[4] */
		case 'k':
			printmesg(fmt="LbL", a, 0);
			m = drawunpack(a, n, "_lbl", &dstid, &c, &ni);
			dst = drawimage(client, dstid);
			if(dst->layer == nil)
				error("image is not a window");
			if(c < Plain || c > Fullscreen)
				error("bad window composition");
			if((cp = compof(dst->layer->screen)) != nil)
				compdeco(cp, dst, c, compimage(client, ni));
			continue;

		/*
		 * a composed screen into an image, or held: 'J' dstid[4] screenid[4] skipid[4] how[1]
		 * how: 1 leaves out the bars' shadows; 2 holds what the screen shows
		 * for at most a second, 4 lets it go, 8 lets it go too when a
		 * client but this one with window skipid flushes; dstid 0
		 * composes nothing
		 */
		case 'J':
			printmesg(fmt="LLLb", a, 0);
			m = drawunpack(a, n, "_lllb", &dstid, &scrnid, &ni, &c);
			dscrn = drawlookupscreen(client, scrnid, &cs);
			if((cp = compof(dscrn->screen)) == nil)
				error("screen not composed");
			if(c & 2){
				cp->hold = TK2MS(MACHP(0)->ticks) + 1000;
				if(cp->hold == 0)
					cp->hold = 1;
			}
			if(c & 8){
				cp->holdl = drawimage(client, ni);
				cp->holder = client;
			}
			if(c & 4){
				cp->hold = 0;
				cp->holdl = nil;
				compdamage(cp, dscrn->screen->image->r);
			}
			if(dstid == 0)
				continue;
			dst = drawimage(client, dstid);
			src = nil;
			if(ni != 0){
				src = drawimage(client, ni);
				if(src->layer == nil || src->layer->screen != dscrn->screen)
					error("image is not a window of the screen");
			}
			composeinto(cp, dst, dst->clipr, src, c&1);
			dstflush(dstid, dst, dst->clipr);
			continue;

		/* visible: 'v' */
		case 'v':
			printmesg(fmt="", a, 0);
			m = 1;
			for(cp=comps; cp!=nil; cp=cp->next)
				if(cp->hold != 0 && cp->holdl != nil && client != cp->holder
				&& drawhas(client, cp->holdl)){
					cp->hold = 0;
					cp->holdl = nil;
				}
			drawflush();
			client->nflush++;
			tframe = 0;
			continue;

		/* make a buffer a program: 'B' id[4] */
		case 'B':
			printmesg(fmt="L", a, 0);
			m = drawprogmesg(client, a, n);
			continue;

		/* a program's args: 'U' progid[4] first[4] n[4] n*(value[4]) */
		case 'U':
			printmesg(fmt="LLL", a, 0);
			m = drawargsmesg(client, a, n);
			continue;

		/* video: 'V' dstid[4] R[4*4] yid[4] uid[4] vid[4] SR[4*4] flags[4] */
		case 'V':
			printmesg(fmt="LRLLLRL", a, 0);
			m = drawunpack(a, n, "_lRlllRl", &dstid, &r, &ni, &ci, &j, &clipr, &mode);
			dst = drawimage(client, dstid);
			i = drawimage(client, ni);
			src = drawimage(client, ci);
			mask = drawimage(client, j);
			nobuf(dst, nil);
			if(!memyuvok(i, src, mask))
				error(Ebadplanes);
			if((mode&~Yflagmask) != 0)
				error("bad video flags");
			op = drawtriop(client);
			if(r.min.x >= r.max.x || r.min.y >= r.max.y)
				continue;
			if(clipr.min.x >= clipr.max.x || clipr.min.y >= clipr.max.y)
				error("bad video source");
			callwhy = -1;
			memlyuv(dst, r, i, src, mask, clipr, mode, op);
			countcall(client, SV);
			dstflush(dstid, dst, r);
			continue;

		/* apply affine transform: 'w' dstid[4] P[2*4] R[4*4] srcid[4] P[2*4] mskid[4] P[2*4] M[3*3*4] flags[1] */
		case 'w':
			printmesg(fmt="LPRLPLPMb", a, 0);
			m = drawunpack(a, n, "_lPRlPlPMb", &dstid, &p, &r, &ci, &sp, &ni, &q, &w, &value);
			dst = drawimage(client, dstid);
			src = drawimage(client, ci);
			mask = drawimage(client, ni);
			nobuf(dst, src);
			nobuf(mask, nil);
			w.flags = value >> 1;
			op = drawclientop(client);
			memlaffinewarp(dst, p, r, src, sp, mask, q, &w, value&1, op);
			dstflush(dstid, dst, r);
			continue;

		/* write: 'y' id[4] R[4*4] data[x*1] */
		/* write from compressed data: 'Y' id[4] R[4*4] data[x*1] */
		case 'y':
		case 'Y':
			printmesg(fmt="LR", a, 0);
			m = drawunpack(a, n, "_lR", &dstid, &r);
			dst = drawimage(client, dstid);
			if(!rectinrect(r, dst->r))
				error(Ewriteoutside);
			y = memload(dst, r, a+m, n-m, *a=='Y');
			if(y < 0)
				error("bad writeimage call");
			dstflush(dstid, dst, r);
			m += y;
			continue;
		}
	}
	poperror();
}

Dev drawdevtab = {
	'i',
	"draw",

	devreset,
	devinit,
	devshutdown,
	drawattach,
	drawwalk,
	drawstat,
	drawopen,
	devcreate,
	drawclose,
	drawread,
	devbread,
	drawwrite,
	devbwrite,
	devremove,
	devwstat,
};

/*
 * On 8 bit displays, load the default color map
 */
void
drawcmap(void)
{
	int r, g, b, cr, cg, cb, v;
	int num, den;
	int i, j;

	for(r=0,i=0; r!=4; r++)
	    for(v=0; v!=4; v++,i+=16){
		for(g=0,j=v-r; g!=4; g++)
		    for(b=0;b!=4;b++,j++){
			den = r;
			if(g > den)
				den = g;
			if(b > den)
				den = b;
			if(den == 0)	/* divide check -- pick grey shades */
				cr = cg = cb = v*17;
			else{
				num = 17*(4*den+v);
				cr = r*num/den;
				cg = g*num/den;
				cb = b*num/den;
			}
			setcolor(i+(j&15),
				cr*0x01010101, cg*0x01010101, cb*0x01010101);
		    }
	}
}
