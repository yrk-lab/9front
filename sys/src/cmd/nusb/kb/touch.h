/*
 * Fingers on a touch screen or pad, as nusb/kb and aux/synpad see them
 */
typedef struct Fingers Fingers;
typedef struct Fling Fling;
typedef struct Slot Slot;
typedef struct Slots Slots;
typedef struct Tap Tap;
typedef struct Touch Touch;
typedef struct Travel Travel;

struct Fingers
{
	int	minfd;		/* mousein, -1 until it is needed */
	int	pad;		/* they move the pointer relatively */
	int	still;		/* a pad's: travel before a landed finger moves, 0 for the usual */
	Touch	*touch;		/* what they are doing */
	Fling	*fling;		/* scrolling on after they left */
	Tap	*tap;		/* a pad's tap, that may become a drag */
};

/*
 * Two fingers flicked: flingproc goes on with their gesture, slower
 * and slower, till it is as good as still or a finger lands.
 */
struct Fling
{
	QLock;
	Rendez	r;
	int	fd;		/* its own mousein */
	int	on;
	int	die;
	int	pad;
	vlong	t0;		/* when the fingers left, ns */
	double	x0;		/* their travel till then */
	double	y0;
	double	vx;		/* and speed, a ms */
	double	vy;
	double	min;		/* the speed to stop at */
	vlong	x;		/* the travel last sent */
	vlong	y;
};

/*
 * Fingers tapped a pad: their button stays down till tapproc lets go
 * of it, unless a finger lands before that, to drag.
 */
struct Tap
{
	QLock;
	Rendez	r;
	int	fd;		/* the mousein that pressed it: another can't let go */
	int	on;		/* the button */
	int	die;
	vlong	t0;		/* when the fingers left, ns */
};

struct Travel
{
	vlong	t;	/* ms */
	vlong	x;
	vlong	y;
};

struct Touch
{
	int	down;	/* fingers on the screen since the first came */
	int	most;	/* the most fingers at once */
	int	b;	/* buttons pressed by touching */
	int	x;	/* where one finger points */
	int	y;
	int	at;	/* x, y are set */
	int	g;	/* fingers of the gesture going on, 0 if none */
	int	gx;	/* its fingers' mean position when it began */
	int	gy;
	int	gdx;	/* their travel since */
	int	gdy;
	int	two;	/* t2 is set */
	vlong	t2;	/* when the second finger came, ms */
	int	scrolling;	/* two fingers' gesture is going on */
	int	scrolled;	/* there was one since the first finger came */
	int	axis;	/* it goes along: 1 x, 2 y, 3 either */
	int	caught;	/* the first finger stopped a fling: it is no click */
	vlong	sx;	/* two fingers' mean travel */
	vlong	sy;
	Travel	past[8];	/* the last of it, for the speed when they leave */
	uint	npast;
	vlong	t0;	/* when the first finger came, ms */

	/* pads, and the screen's ly, on for scrolling */
	int	lx[16];	/* each finger's last position, by contact id */
	int	ly[16];
	int	on;	/* contact ids in the last report */
	int	click;	/* the pad's own button is down */
	int	travel;	/* pointer travel since the first finger came */
	vlong	rx;	/* pointer motion not yet sent, pad units * Padpx */
	vlong	ry;
	int	pdx;	/* travel held back, to smooth the next */
	int	pdy;
	vlong	tc;	/* when the click last went down or up, ms */
	int	fid;	/* the finger dragging while clicked, -1 if none yet */
	int	acc[16];	/* each finger's travel since the click */
	int	hx;	/* where it is, less its wobble */
	int	hy;
};

struct Slot
{
	int	valid;
	int	usage;
	int	id;
	int	oor;

	int	abs;	/* for xyz */

	int	x;
	int	y;
	int	z;

	int	b;
	int	m;

	int	w;
	int	h;
};

/* one report */
struct Slots
{
	int	ns;
	Slot	s[16];
};

extern int	debug;

void*	emallocz(ulong, int);
int	openmousein(Fingers*);
void	touchend(Fingers*);
void	touchfatal(Fingers*, char*);	/* the program's own */
void	touchreport(Fingers*, Slots*);
