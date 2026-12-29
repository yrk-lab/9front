/*
 * The window of top(1) and nettop(1): rows that open into lines,
 * with strips of history, sorted, narrowed, selected and pointed at.
 */
typedef struct Hist	Hist;
typedef struct Line	Line;

enum
{
	Nhist	= 60,		/* samples in a strip */
	Reportlen	= 2048,
	Pad	= 4,
};

/* a value in the last samples, the newest last */
struct Hist
{
	long	v[Nhist];
	vlong	sum;
};

struct Line
{
	void	*row;
	void	*sub;		/* or nil, for the row itself */
	int	*open;		/* the row's */
};

extern Line	*lines;
extern int	nline;

extern int	sleeptime;	/* ms between samples */
extern int	nsample;
extern int	order;		/* the heading sorted by */
extern int	verb;		/* waiting to be pointed at a line, or -1 */
extern char	filter[];
extern char	message[ERRMAX+32];

extern Image	*back;		/* drawn here, then shown at once */
extern Rectangle	headr;
extern Rectangle	listr;
extern int	stripw;		/* of a sample in the strip, or 0 */
extern int	stripx;

void*	emalloc(ulong);
void*	erealloc(void*, ulong);
char*	estrdup(char*);

void	addline(void*, void*, int*);
Image*	colour(int);
void	drawlabel(int, int, int, char*);
int	drawname(int, int, int, char*);
void	drawnum(int, int, Image*, int);
void	drawstrip(Hist*, Image*, int);
void	drawstriplabel(int, int);
void	remember(Hist*, long);
void	rowsmain(char*);
void	rtext(int, int, Image*, char*);
void	run(char*);
void	text(int, int, int, Image*, char*);

/*
 * what the program brings
 */
extern char	*verbs[];	/* the menu; the last one leaves */

void	reader(int);		/* a process: writes reports, and @time after each sample */
void	sample(char**, int, long);	/* take in the reports of the last so many ms */
void	arrange(void);		/* forget what is gone and sort the rest */
void	mklines(void);		/* addline for each */
void	setcolumns(void);
int	orderat(int);		/* the heading at x */
void	drawhead(int);
void	drawline(Line*, int);
int	stripheight(long, int);	/* of a value, when the strip is so high */
void	act(Line*);		/* do verb */
