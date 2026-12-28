/*
 * md: Markdown to troff or HTML.
 * parse() makes a tree of blocks and inlines; ms, man and HTML
 * writers walk it.  Equations and diagrams have trees of their own.
 */
typedef struct Str Str;
typedef struct Node Node;
typedef struct Math Math;
typedef struct Shape Shape;
typedef struct Pict Pict;
typedef struct Meta Meta;
typedef struct Diagram Diagram;
typedef struct Graph Graph;
typedef struct Gnode Gnode;
typedef struct Edge Edge;
typedef struct Cluster Cluster;

struct Str
{
	char	*s;
	int	n;
	int	max;
};

enum		/* Node.type: blocks */
{
	Doc,
	Quote,
	List,
	Item,
	Code,
	Html,
	Para,
	Head,
	Rule,
	Table,
	Row,
	Cell,
	Dlist,
	Dterm,
	Ddef,
	Note,		/* text of a footnote */
	Mathblock,

	/* inlines */
	Text,
	Softbreak,
	Hardbreak,
	Codespan,
	Emph,
	Strong,
	Strike,
	Link,
	Picture,
	Rawhtml,
	Mathspan,
	Noteref,
};

enum		/* Node.align of a Cell */
{
	Anone,
	Aleft,
	Acenter,
	Aright,
};

struct Node
{
	int	type;
	Node	*parent;
	Node	*child;
	Node	*last;
	Node	*next;
	Node	*prev;

	Str	text;		/* contents, or raw inlines until parsed */
	char	*info;		/* of a fence; destination of a link; label of a note */
	char	*title;

	int	level;		/* of a heading; number of a note */
	int	align;
	int	header;		/* of a Row */
	int	display;	/* of a Mathspan */
	int	task;		/* of an Item: 0, ' ' or 'x' */

	Pict	*pict;		/* of a Picture, once read */
	Diagram	*diagram;	/* of Code in Mermaid, once laid out */

	int	marker;		/* of a List and Item: - + * . ) */
	int	start;
	int	tight;

	/* for the parser */
	int	open;
	int	fence;		/* length of the fence, 0 if indented */
	int	fencec;
	int	indent;		/* of the contents of an item, or of a fence */
	int	htmltype;
	int	blank;		/* the last line was blank */
	int	line;
};

struct Meta		/* from the lines between --- at the start */
{
	char	*title;
	char	*author;
	char	*date;
	char	*section;
	char	*abstract;
};

enum		/* Math.type */
{
	Mrow,
	Mid,		/* letters, in italic */
	Mnum,
	Mop,		/* an operator or relation, with space around it */
	Msym,		/* any other symbol */
	Mbig,		/* sum, integral */
	Mfunc,		/* sin, lim */
	Mtext,
	Mspace,
	Mfrac,
	Mroot,
	Mscript,	/* kid[0], sub kid[1], sup kid[2] */
	Maccent,
	Mfence,		/* s kid[0] close */
	Mmatrix,	/* rows, each a list of cells, in s and close */
	Mfont,
};

struct Math
{
	int	type;
	char	*s;
	char	*close;
	char	*cols;		/* of a matrix: l, c or r each; the last goes on */
	Rune	mark;		/* of an accent */
	int	limits;		/* scripts go above and below */
	Math	*kid[3];
	Math	*list;		/* in a row; cells of a matrix row */
	Math	*next;
};

enum		/* Shape.type */
{
	Sbox,
	Sround,
	Scircle,
	Sdiamond,
	Scylinder,
	Sframe,		/* dashed box around others */
	Sline,
	Stext,		/* centred at x,y */
	Sleft,		/* starts at x,y */
};

struct Shape		/* in character cells; a line runs through their middles */
{
	int	type;
	int	x;
	int	y;
	int	w;
	int	h;
	char	*s;
	double	half;		/* of a cell, that text is left of x */
	Point	*pt;
	int	npt;
	int	dash;
	int	thick;
	int	arrow;
	Shape	*next;
};

struct Cluster		/* a subgraph */
{
	char	*id;
	char	*label;
	Cluster	*parent;
	int	depth;
	int	rank0;		/* the ranks it covers */
	int	rank1;
	double	pos;		/* mean of its vertices' */
	int	used;
	Cluster	*next;
};

struct Gnode
{
	char	*id;
	char	*label;
	int	shape;		/* of Shape.type; Stext has no outline */
	Cluster	*cluster;
	int	rank;
	int	csize;		/* size across the ranks */
	int	msize;		/* and along the way from one to the next */
	int	c;		/* its middle */
	int	m;		/* its first row, along */
	double	pos;		/* order in the rank, and then the place across */
	int	mark;
	int	both;		/* edges and turned ones on one side */
	int	off[2];		/* the turned ones' distance there, above and below */
	Gnode	*next;
};

struct Edge
{
	Gnode	*from;
	Gnode	*to;
	char	*label;
	int	dash;
	int	thick;
	int	arrow;		/* 1 at the end, 2 at the start */
	int	hidden;
	int	turned;		/* from and to were swapped, to have no cycles */
	int	inner;		/* a piece of a longer one */
	Edge	*next;
};

struct Graph
{
	Gnode	*vertex;
	Edge	*edge;
	Cluster	*cluster;
	int	across;		/* ranks are columns: LR and RL */
	int	flip;		/* BT and RL */
};

struct Pict
{
	char	*name;
	int	wid;		/* in 1/72 inch */
	int	ht;
	Str	eps;
};

extern Biobuf	*bout;
extern Meta	meta;
extern Node	**notes;	/* those referred to, in order */
extern int	nnotes;
extern char	*file;
extern int	numbered;
extern int	hasmath;

/* md.c */
void	*emalloc(ulong);
char	*estrdup(char*);
void	warn(char*, ...);
#pragma varargck argpos warn 1
void	sputc(Str*, int);
void	sputs(Str*, char*);
void	sputn(Str*, char*, int);
void	sprune(Str*, Rune);
char	*sstr(Str*);
void	strim(Str*);
int	utfwidth(char*);
char	*plaintext(Node*);
Node	*mknode(int);
void	addnode(Node*, Node*);
void	unlinknode(Node*);
void	insertafter(Node*, Node*);

/* block.c */
Node	*parse(Biobuf*);

/* inline.c */
void	inlines(Node*);
int	refdef(Str*);
Node	*findnote(char*);
void	addnote(char*, Node*);
char	*unescape(char*, int);
char	*htmltag(char*);

/* math.c */
Math	*parsemath(char*);
void	eqn(Str*, Math*, int);
void	plainmath(Str*, Math*);
void	mathml(Str*, Math*, int);

/* mermaid.c, seqdiag.c, layout.c */
struct Diagram
{
	int	w;
	int	h;
	Shape	*shape;
	Shape	**tail;
};
Diagram	*mermaid(char*);
char	*label(char*);
Diagram	*sequence(char**, int);
Diagram	*layout(Graph*);
void	addshape(Diagram*, int, int, int, int, int);
void	addtext(Diagram*, int, int, int, char*);
void	addline(Diagram*, Point*, int, Edge*);
int	textlines(char*);
int	textwidth(char*);

/* draw.c */
double	pic(Str*, Diagram*);
void	boxchars(Str*, Diagram*);
void	svg(Str*, Diagram*);

/* pict.c */
Pict	*picture(char*);

/* troff.c, html.c */
void	troff(Node*, int);
void	html(Node*, int);
void	esc(Str*, char*);
