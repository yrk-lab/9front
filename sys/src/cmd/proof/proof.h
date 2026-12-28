#define	NPAGES	500
#define NFONT	33
#define NSIZE	40
#define MINSIZE 4
#define	DEFMAG	1.0
#define	MINMAG	0.1
#define	MAXMAG	10
#define MAXVIEW 40

#define	ONES	~0

extern	char	devname[];
extern	double	mag;
extern	int	nview;
extern	Rectangle	view[];
extern	int	hpos, vpos, curfont, cursize;
extern	double	DIV;		/* troff units in a pixel */
extern	double	ppi;		/* pixels in an inch of paper */
extern	int	res;
extern	int	Mode;

extern	Point	offset;		/* of the view */
extern	Point	xyoffset;	/* for explicit x,y move */
extern	int	npages;
extern	int	current;

extern	char	libfont[];

void	mapscreen(void);
void	interact(void);

void	readmapfile(char *);
void	dochar(Rune*);
void	loadfontname(int, char *);
void	allfree(void);
int	isspace(int);

long	inlinepicture(char*, char*, long);
void	picture(char*);
void	freepictures(void);

void	readinput(int);
void	redraw(void);
void	showpage(int);
void	gotopage(int);
char*	pagename(int);
Point	papersize(void);
Point	viewsize(void);
void	setmag(double, Point);
void	movepage(Point);
Point	scale(Point);

#define	dprint	if (dbg) fprint

extern	int	dbg;
