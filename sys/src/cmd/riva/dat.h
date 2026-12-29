enum
{
	Qdir,			/* /dev for this window */
	Qscreen,
	Qsnarf,
	Qwctl,
	Qtap,
	Qwsys,		/* directory of window directories */
	Qwsysdir,		/* window directory, child of wsys */
	Qbar,		/* wsys/bar: the bar's items */
	Qbaritem,		/* an item's directory; its number in the qid */
	Qbarctl,		/* its ctl file */
	Qwsysctl,		/* wsys/ctl: riva's own: desktops, kernel prints */

	Qcons,
	Qconsctl,
	Qcursor,
	Qwdir,
	Qwinid,
	Qwinname,
	Qlabel,
	Qkbd,
	Qmouse,
	Qtext,
	Qwindow,

	QMAX,
	Qglobal = Qcons,	/* anything >= must have non nil window */
};

#define	STACK	8192
#define	MAXSNARF	100*1024

typedef	struct	Consreadmesg Consreadmesg;
typedef	struct	Conswritemesg Conswritemesg;
typedef struct	Kbdreadmesg Kbdreadmesg;
typedef	struct	Stringpair Stringpair;
typedef	struct	Dirtab Dirtab;
typedef	struct	Fid Fid;
typedef	struct	Filsys Filsys;
typedef	struct	Mouseinfo	Mouseinfo;
typedef	struct	Mousemesg Mousemesg;
typedef	struct	Mousereadmesg Mousereadmesg;
typedef	struct	Mousestate	Mousestate;
typedef	struct	Ref Ref;
typedef	struct	Timer Timer;
typedef	struct	Wctlmesg Wctlmesg;
typedef	struct	Window Window;
typedef	struct	Xfid Xfid;
typedef struct	Tapmesg Tapmesg;

enum
{
	Selborder		= 4,		/* border of every window */
	Grabout		= 2,		/* the border taken by the mouse outside it too */
	Scrollwid 		= 12,		/* width of scroll bar */
	Scrollin		= 4,		/* its ends clear of the round corners */
	BIG			= 3,		/* factor by which window dimension can exceed screen */
	TRUE		= 1,
	FALSE		= 0,
};

#define	QID(w,q)	((w<<8)|(q))
#define	WIN(q)	((((ulong)(q).path)>>8) & 0xFFFFFF)
#define	FILE(q)	(((ulong)(q).path) & 0xFF)

enum	/* control messages */
{
	Wakeup,
	Reshaped,
	Topped,
	Repaint,
	Refresh,
	Movemouse,
	Rawon,
	Rawoff,
	Holdon,
	Holdoff,
	Truncate,
	Deleted,
	Exited,
	Relit,		/* draw the border again: the focus animation */
	Parked,		/* a fullscreen window moved off the screen and back, its image kept */
	Rethemed,	/* the theme changed: drawn anew in its image, its program told as of a resize */
};

struct Wctlmesg
{
	int		type;
	Rectangle	r;
	void		*p;
};

struct Conswritemesg
{
	Channel	*cw;		/* chan(Stringpair) */
};

struct Consreadmesg
{
	Channel	*c1;		/* chan(tuple(char*, int) == Stringpair) */
	Channel	*c2;		/* chan(tuple(char*, int) == Stringpair) */
};

struct Mousereadmesg
{
	Channel	*cm;		/* chan(Mousemesg) */
};

struct Mousemesg	/* what a read of mouse gives */
{
	Mouse;
	Gesture	g;		/* it instead, if it has a phase */
};

struct Stringpair	/* rune and nrune or byte and nbyte */
{
	void		*s;
	int		ns;
};

struct Mousestate
{
	Mouse;
	ulong	counter;	/* serial no. of mouse event */
};

struct Mouseinfo
{
	Mousestate	queue[16];
	int	ri;	/* read index into queue */
	int	wi;	/* write index */
	ulong	counter;	/* serial no. of last mouse event we received */
	ulong	lastcounter;	/* serial no. of last mouse event sent to client */
	int	lastb;	/* last button state we received */
	uchar	qfull;	/* filled the queue; no more recording until client comes back */	
	uchar	gestures;	/* the client takes two fingers' gestures */
	Gesture	gq[16];	/* those not yet read */
	uint	gri;
	uint	gwi;
};

struct Window
{
	Ref;
	QLock;
	Frame;
	Image		*i;		/* window image, nil when deleted */
	Mousectl	mc;
	Mouseinfo	mouse;
	Channel		*gestc;	/* chan(int)[1]: scrolly or mouse.gq has something new */
	int		scrolly;	/* fingers' travel the text is yet to scroll by, pixels */
	Channel		*ck;		/* chan(char*) */
	Channel		*cctl;		/* chan(Wctlmesg)[4] */
	Channel		*conswrite;	/* chan(Conswritemesg) */
	Channel		*consread;	/* chan(Consreadmesg) */
	Channel		*mouseread;	/* chan(Mousereadmesg) */
	Channel		*wctlread;	/* chan(Consreadmesg) */
	Channel		*kbdread;	/* chan(Consreadmesg) */
	Channel		*complete;	/* chan(Completion*) */
	Channel		*gone;		/* chan(char*) */
	uint			nr;			/* number of runes in window */
	uint			maxr;		/* number of runes allocated in r */
	Rune			*r;
	uint			nraw;
	Rune			*raw;
	uint			org;
	uint			q0;
	uint			q1;
	uint			qh;
	int			id;
	char			name[32];
	uint			namecount;
	Rectangle		scrollr;
	/*
	 * Rio once used originwindow, so screenr could be different from i->r.
	 * Now they're always the same but the code doesn't assume so.
	*/
	Rectangle		screenr;	/* screen coordinates of window */
	int			resized;
	int			wctlready;
	Rectangle		lastsr;
	int			topped;
	int			notefd;
	uchar		scrolling;
	Cursor		cursor;
	Cursor		*cursorp;
	uchar		holding;
	Image		*holdback;	/* the back colour, "hold" faint across it */
	int		holdth;		/* the theme it was made in */
	uint		holdorg;	/* org and nchars when last drawn whole */
	uint		holdn;
	uchar		rawing;
	uchar		ctlopen;
	uchar		wctlopen;
	uchar		deleted;
	uchar		mouseopen;
	uchar		kbdopen;
	uchar		conskbd;	/* kbdon: cons reads as kbd */
	uchar		keyup;
	uchar		winnameread;
	uchar		drawsown;	/* its program read winname since it opened mouse: it draws itself */
	char			*label;
	char			*dir;
	int			mon;		/* the monitor it is on */
	Rectangle		keepr;		/* a drag left it here, */
	int			keepmon;	/* sized for this monitor */
	int			home;		/* + 1: the monitor it was moved off, unplugged; 0 none */
	Rectangle		homer;		/* its place there, from the monitor's corner, normal size */
	int			homedesk;	/* its desktop there, counting desktops, not spaces */
	uchar		homefull;	/* fullscreen there */
	uchar		homeshown;	/* its fullscreen space the one shown there */
	uchar		homecur;	/* the current window when its monitor went */
	int			desk;		/* the desktop it is on, of its monitor's */
	uchar		deskaway;	/* hidden because its desktop is not shown */
	uchar		noliveresize;	/* resized by an outline, not live (wctl) */
	uchar		soloed;		/* hidden to leave the current window alone */
	uchar		fullscreen;
	uchar		parked;		/* away off the screen, its image kept: not redrawn */
	Rectangle		parkr;		/* where it was, parked */
	Rectangle		normr;		/* where it was before fullscreen */
	int			lit;		/* focus animation: frame, 0 when none */
	int			litt;		/* when it was lit, ms */
	uchar		sizing;		/* being resized: dimmed, no marks */
	uchar		panel;		/* a launcher's: hides when another is current (wctl) */
	Image		*icon;		/* its program's face, in Overview and on the bar (wctl) */
};

void		winctl(void*);
void		winshell(void*);
Window*	wlookid(int);
Window*	wmk(Image*, Mousectl*, Channel*, Channel*, int);
Window*	wpointto(Point);
Window*	wtop(Point);
void		wtopme(Window*);
void		wbottomme(Window*);
char*	wcontents(Window*, int*);
int		wclose(Window*);
uint		wbacknl(Window*, uint, uint);
void		wcurrent(Window*);
void		wuncurrent(Window*);
void		wcut(Window*);
void		wpaste(Window*);
void		wplumb(Window*);
void		wlook(Window*);
void		wscrdraw(Window*);
void		wscroll(Window*, int);
void		wsend(Window*);
void		wsendctlmesg(Window*, int, Rectangle, void*);
void		wsetcursor(Window*, int);
void		wsetname(Window*);
void		wsetorigin(Window*, uint, int);
void		wsetpid(Window*, int, int);
void		wshow(Window*, uint);
void		wsnarf(Window*);
void 		wscrsleep(Window*, uint);

struct Dirtab
{
	char		*name;
	uchar	type;
	uint		qid;
	uint		perm;
};

struct Fid
{
	int		fid;
	int		busy;
	int		open;
	int		mode;
	Qid		qid;
	Window	*w;
	Dirtab	*dir;
	Fid		*next;
	int		nrpart;
	uchar	rpart[UTFmax];
};

struct Xfid
{
		Ref;
		Xfid		*next;
		Xfid		*free;
		Fcall;
		Channel	*c;	/* chan(void(*)(Xfid*)) */
		Fid		*f;
		uchar	*buf;
		Filsys	*fs;
		int		flushtag;	/* our tag, so flush can find us */
		Channel	*flushc;	/* channel(int) to notify us we're being flushed */
};

Channel*	xfidinit(void);
void		xfidctl(void*);
void		xfidflush(Xfid*);
void		xfidattach(Xfid*);
void		xfidopen(Xfid*);
void		xfidclose(Xfid*);
void		xfidread(Xfid*);
void		xfidwrite(Xfid*);

enum
{
	Nhash	= 16,
};

struct Filsys
{
		int		cfd;
		int		sfd;
		int		pid;
		char		*user;
		Channel	*cxfidalloc;	/* chan(Xfid*) */
		Channel	*csyncflush;	/* chan(int) */
		Fid		*fids[Nhash];
};

Filsys*	filsysinit(Channel*);
int		filsysmount(Filsys*, int);
Xfid*		filsysrespond(Filsys*, Xfid*, Fcall*, char*);
void		filsyscancel(Xfid*);

void		deletetimeoutproc(void*);

struct Timer
{
	int		dt;
	int		cancel;
	Channel	*c;	/* chan(int) */
	Timer	*next;
};

Font		*font;
Mousectl	*mousectl;
Mouse	*mouse;
Display	*display;
Image	*view;
Screen	*wscreen;
Cursor	boxcursor;
Cursor	crosscursor;
Cursor	newcursor;
Cursor	sizecursor;
Cursor	copycursor;
Cursor	maxcursor;
Cursor	deskcursor;
Cursor	fullszcursor;
Cursor	unfullcursor;
Cursor	sightcursor;
Cursor	whitearrow;
Cursor	query;
Cursor	*corners[9];
Cursor	confirmcursor;
Cursor	confirm1cursor;

enum	/* colour roles: the theme's (draw.h), then riva's own */
{
	DBar	= Nthemerole,
	NROLE,
};

enum	/* border gradients */
{
	Gcur,		/* the current window */
	Gother,		/* the others */
	Ghold,		/* hold mode */
	NGRAD,

	Nband	= 8,	/* bands in a gradient */
	Focuslen	= 24,	/* focus mark along the bottom: round the corner, then 16 */
	Focusup	= 9,	/* and up the side, to the end of the corner */
	Focuswid	= 3,
};

Image	*background;
Image	*cols[NCOL];
Image	*role[NROLE];
Image	*grad[NGRAD][Nband];
Image	*sizecol;
int	theme;
char	*themes[];

enum	/* the bar's items as files */
{
	Bbattery,
	Bbrightness,
	Bclock,
	Bdisplays,
	Blayout,
	Bload,
	Btheme,
	Bvolume,
	Bwifi,
	Nbaritem,
};
char	*baritems[];

enum
{
	Maxdesk	= 8,	/* fullscreen spaces included */
	Maxmon	= 4,	/* monitors */
	Maxwin	= 100,	/* as hidden[] */

	/* commands for the mouse thread, on cmdc */
	Coverview	= 1,
	Cprev,
	Cnext,
	Cnewdesk,
	Cfull,
	Ccycle,		/* Super-Tab */
	Ccycleback,	/* Super-Shift-Tab */
	Cspaces,	/* drop fullscreen spaces left empty */
	Cbarsink,	/* the floating bar may go up */
	Ckprint,	/* the kernel's prints into the kprint window */
	Cnokprint,	/* the kernel's prints to the screen */
	Credraw,	/* everything drawn again, as at a theme switch */
	Cbar,		/* the bar in its strip */
	Cnobar,		/* the bar away, the strip the windows' */
	Chalt,		/* the logo back to the boot screen's, and riva gone (fshalt) */
	Cbardel,	/* Delete on the bar: the graph, desktop or space under the pointer goes */
	Cdisplays,	/* Super-P: the displays panel */
	Cvolshow,	/* the level under the volume item, after a change */
	Clightshow,	/* the panel's light there, after a change */
	Cvolhide,	/* that gone */
	Cvolpanel,	/* the volume panel */
	Cinput,	/* the current window went: another */
	Clauncher,	/* Super-Space, the bar's launcher: the panel shown or away */
	Cpanelaway,	/* another window current: a panel shown goes */
	Cdesk	= 32,	/* + n: go to desktop n */
	Cdeldesk	= 40,	/* + n: desktop n goes */
};

/*
 * A monitor: its part of the screen (all of it with one), with a
 * status bar and desktops of its own.  The monitor worked on
 * is the one under the mouse, curmon; the names below are its.
 */

/* one desktop sliding to another, held where the fingers are */
typedef struct Slide Slide;
struct Slide
{
	Image	*a;	/* the old desktop's picture */
	Image	*b;	/* the new one's */
	Image	*f;	/* a frame */
	Image	*o;	/* the window it shows in */
	Rectangle	r;
	int	full;	/* all the screen slides */
	int	dir;	/* 1: the new one comes in from the right */
	int	from;
	int	to;
	int	dx;	/* where it is held */
	Window	*c;	/* the new one's current window */
};

typedef struct Mon Mon;
struct Mon
{
	Rectangle	r;		/* its part of the screen */
	int	dpi;		/* its dpi from vgactl; 0: not known (the screen's) */
	int	sdpi;		/* the dpi it is drawn for: display->dpi, or as dpi is to the first's */
	int	sub;		/* the order of its stripes, as display->subpix */
	Font	*mfont;		/* the font at that dpi, for those stripes */
	int	mbarheight;	/* the status bar's, from the font */
	int	mchipht;	/* its items', the font's and 4, even */
	Rectangle	mdeskr;	/* r less the status bar: where windows go */
	Image	*mbar;		/* the status bar, a window kept on top */
	Rectangle	mtilesr;		/* the tiles on the bar */
	Rectangle	mminir[Maxdesk];	/* the desktops on the bar */
	Rectangle	mplusr;		/* the new desktop's + */
	Rectangle	mlaunchr;	/* the launcher's mark */
	Rectangle	mlabelr;		/* the current window's label */
	Rectangle	mpiller;		/* the theme switch */
	int	mndesk;		/* desktops */
	int	mcurdesk;	/* the one shown */
	Window	*mdeskcur[Maxdesk];	/* each one's current window, while not shown */
	int	mdeskfrom[Maxdesk];	/* a fullscreen space's desktop, plus one; 0 if not a space */
	uchar	mguest[Maxdesk];	/* a desktop of a monitor unplugged, kept here */
};
Mon	mon[Maxmon];
int	nmon;
Mon	*curmon;
#define	deskr	(curmon->mdeskr)
#define	bar	(curmon->mbar)
#define	barheight	(curmon->mbarheight)
#define	chipht	(curmon->mchipht)
#define	tilesr	(curmon->mtilesr)
#define	ndesk	(curmon->mndesk)
#define	curdesk	(curmon->mcurdesk)
#define	deskcur	(curmon->mdeskcur)
#define	deskfrom	(curmon->mdeskfrom)
#define	deskguest	(curmon->mguest)
#define	minir	(curmon->mminir)
#define	plusr	(curmon->mplusr)
#define	launchr	(curmon->mlaunchr)
#define	labelr	(curmon->mlabelr)
#define	piller	(curmon->mpiller)
Channel	*cmdc;		/* chan(ulong) */
Channel	*gestc;		/* chan(Gesture): but for two fingers' */
int	mousefree;	/* mousethread is waiting, not in a menu or a drag */
Channel	*kbdgrab;	/* chan(char*): keys for riva itself, when not nil */

enum	/* how devdraw composes a window ('k') */
{
	Kplain,		/* square, no shadow */
	Kshadow,	/* rounded, with a shadow */
	Ktop,		/* rounded, with the current window's shadow */
	Kbar,		/* square, a short shadow below it on the backdrop: the bar */
	Kfloat,		/* as Kbar, its shadow over windows: the bar over a fullscreen one */
	Kfull,		/* square, no shadow, its border never shown: a fullscreen window */
};
int	composing;	/* devdraw took 'K'; 2 if 'J' and Kfloat too */
int	compfull;	/* devdraw takes Kfull */

enum	/* moves and resizes */
{
	Auto,		/* live if the screen is up to it */
	Live,
	Outline,
};
int	livemode;

Window	**window;
Window	*wkeyboard;	/* window of simulated keyboard */
Window	*wkprint;	/* hidden window of the kernel's prints */
int	kprintnew;	/* it has had some since it was last shown */
int		nwindow;
int		snarffd;
int		gotscreen;
int		servekbd;

Channel *opentap;	/* open fromtap or totap */
Channel *closetap;	/* close fromtap or totap */
Channel	*fromtap;	/* keyboard output from the tap program */
Channel *totap;		/* our keyboard input to tap program */

Window	*input;
QLock	all;			/* BUG */
Filsys	*filsys;
Window	*hidden[100];
int		nhidden;
int		nobar;		/* the bar away, as over a fullscreen window */
int		overviewing;	/* the overview up */
int		barheld;	/* the bar not drawn: the theme changing */
int		quiet;		/* nothing drawn on riva's own timers: wsys/ctl quiet */
int		clockshort;	/* the bar's clock the time only */
int		nsnarf;
Rune*	snarf;
int		scrolling;
int		maxtab;
Channel*	winclosechan;
char		*startdir;
int		sweeping;
char		srvpipe[];
char		srvwctl[];
int		errorshouldabort;
int		menuing;		/* menu action is pending; waiting for window to be indicated */
int		snarfversion;	/* updated each time it is written */
int		messagesize;		/* negotiated in 9P version setup */
int		shiftdown;
int		superdown;
int		debug;
