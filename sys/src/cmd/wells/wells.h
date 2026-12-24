/*
 * graphs drawn in wells, as stats(8) and ip/gping(8) draw them: each
 * in a frame round as the window system's chips, in the theme's
 * colours, the value a line with a fill under it fading down; the
 * oldest part of the graph fades into the well
 */
typedef struct Well	Well;

enum
{
	Ncolor		= 6,
	Labspace	= 2,	/* room around a label */
	Dot		= 2,	/* height of the value's line */

	/* the looks, by the graphs' size: frame, outline and wide gaps; a line round; a line under */
	Lwell		= 0,
	Lthin,
	Lplain,
	Nlook,
};

struct Well
{
	int		colindex;
	Rectangle	r;		/* the graph */
	Rectangle	well;		/* its frame round r, or r */
	Rectangle	lab;		/* its name and value left of it, or empty */
	Image		*fade;		/* the fill, a column of r's height */
	int		fadeht;		/* the height fade was made for */
	int		fadegen;	/* and the theme */
	Image		*age;		/* how much shows of r's columns, the old ones faint */
	int		agew;		/* the width age was made for */
	int		ir;		/* r's corners' radius */
	int		*inset;		/* rows cut off a corner's columns, ir of them */
	int		mark;		/* its name a watermark in r */
	int		band;		/* lab a band over r in the well, not a column */
};

extern	int	decor[Nlook][3];
extern	int	look;
extern	Image	*cols[Ncolor][3];

void	colinit(void);
void	looks(void);
void	picklook(int, int);
Image*	wellsbegin(void);
void	wellsend(Image*);
Rectangle	split(Rectangle, int, int, int);
void	wellset(Well*, Rectangle, int, int);
void	labcell(Well*, int, Rectangle);
void	wellframe(Well*);
void	wellclear(Well*);
void	wellshift(Well*);
int	wellnext(Well*, int);
void	clearcol(Well*, int);
void	drawcol(Well*, int, int, int);
void	drawline(Well*, int, int, int, int);
void	drawlab(Well*, char*, char*);
