/*
 * The window of dist(1): programs from outside.
 * It reads the descriptions itself and leaves the rest to the
 * dist commands, which a process of its own runs one at a time.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <thread.h>
#include <draw.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <plumb.h>

#define	Rec	"/dist/replica"
#define	Index	Rec "/index"
#define	Soft	"/n/soft"

typedef struct Prog	Prog;
typedef struct Job	Job;
typedef struct Exec	Exec;
typedef struct Part	Part;

enum
{
	Nsearch	= 64,
	Ncolour	= 8,
	Scrollwid	= 12,
	Detaillines	= 14,
	Nneed	= 8,		/* programs that one needs to be built */
	Npicture	= 4,		/* of one program, its video included */
	Overscale	= 3,		/* of the icon behind itself, against the box */
	Dblms	= 500,		/* between the clicks of a double click */
	Burst	= 200,		/* keys fewer ms apart are being held or typed */
	Pause	= 60,		/* ms after the last of those before the picture is read */
	Slide	= 60,		/* ms in which what scrolls goes most of the way */
	Stack	= 32*1024,
};

/* one program */
struct Prog
{
	char	*name;
	char	*title;		/* what people call it, if not name */
	char	*about;
	char	*text;		/* a few sentences more */
	char	*licence;
	char	*release;	/* in the index */
	char	*from;		/* where its source is */
	char	*home;		/* its home page */
	char	*video;		/* a film of it, a URL or a file */
	char	*bugs;		/* where to report them, a page or a mail address */
	char	*needs;		/* names of the programs a build needs */
	double	size;		/* bytes to fetch, or 0 if not known */
	double	work;		/* of a build, in billions of cycles, or 0 */
	int	build;		/* source only */
	int	soon;		/* cannot be had yet */
	int	inbin;		/* the machine has it, though not from dist */
	int	indexed;
	char	*here;		/* the installed release */
	char	*state;		/* as dist/ls says; "" when not installed */
	char	*doing;		/* what waits or runs for it, or nil */
	char	*said;		/* by the last command */
	Image	*face;		/* as it came, of any size */
	Image	*icon;		/* it, or a letter, in the size of the wall's */
	Rectangle	r;	/* on the wall, when shown */
	int	shown;
};

/* a dist command for the runner, and what came of it */
struct Job
{
	Prog	*p;		/* nil for ls */
	char	*verb;
	char	*text;
	char	*box;		/* where its video plays, if it is that */
	int	pid;		/* and the process, once there is one */
	int	stopped;
};

/* the details are parts one below the other, each in its own type */
enum
{
	Title,
	About,
	Text,		/* what commands said and the description; this part scrolls */
	Facts,		/* the values, right of their names */
	Nparts,
};

struct Part
{
	Frame	f;
	Rune	*text;		/* from the first rune shown */
};

/* for the process that becomes a command */
struct Exec
{
	Channel	*pid;
	int	in;		/* ends of the pipe it writes to */
	int	out;
	int	group;		/* it gets a note group of its own */
	char	**argv;
};

/* the words of the menu, always in this order */
enum
{
	Run,
	Pull,
	Build,
	Diff,
	Remove,
	Files,
	Home,
	Bugs,
	Nverb,
};

struct
{
	char	*word;
	char	*cmd;
	char	*doing;
} verbs[Nverb] = {
	[Run]		"run",		nil,	nil,
	[Pull]		"pull",		"pull",	"pulling",
	[Build]		"build",	"build",	"building",
	[Diff]		"diff",		"diff",	"comparing",
	[Remove]	"remove",	"rm",	"removing",
	[Files]		"files",	nil,	nil,
	[Home]		"website",	nil,	nil,
	[Bugs]		"bugs",		nil,	nil,
};

char *edits[] = {
	"snarf",
	"plumb",
	"look",
	nil
};
Menu editmenu = { edits };

/* and for what is typed */
char *queryedits[] = {
	"cut",
	"paste",
	"snarf",
	nil
};
Menu querymenu = { queryedits };

/* for the generated faces: each half one colour of the theme, half another */
int palette[Ncolour][2] = {
	{ DLink, DLink },
	{ DGood, DGood },
	{ DAlert, DAlert },
	{ DTextdim, DTextdim },
	{ DAlert, DLink },
	{ DGood, DLink },
	{ DAlert, DFocus },
	{ DGood, DFocus },
};

int	mainstacksize = Stack;	/* the default is little for opening fonts */

Prog	**progs;
int	nprog;
Prog	*current;
int	picked;			/* current is the user's choice */
Rune	search[Nsearch];	/* what is typed */
ulong	search0;		/* what is selected of it, or the tick */
ulong	search1;
char	*message;		/* what ls had to complain of */
int	loading;
int	hurried;		/* keys come fast: the picture can wait */
ulong	lastkey;		/* when the last one was, in ms */
int	ticking;		/* a tick is on its way */
ulong	lasttick;		/* when the last one was, or was asked for */
Channel	*wake;			/* asks for a tick */
Channel	*ticks;
ulong	seen;			/* stamp when the states were read */

Mousectl	*mctl;
Keyboardctl	*kctl;
Channel	*jobs;			/* Job*, to the runner */
Channel	*done;			/* Job*, from it */

Image	*facecol[Ncolour];
Image	*backdrop;		/* what is behind it all, a column of the window */
Image	*dimtext;
Image	*highlight;		/* behind selected text */
Image	*scrollback;		/* the scroll bar's part of it */
Image	*faded;			/* the mask for a face still to come */
Font	*bigfont;		/* for the letters of one without a face */
Font	*hugefont;		/* and twice as big */
Rectangle	barr;
Rectangle	scrollr;
Rectangle	wallr;
Rectangle	detailr;
Rectangle	picturer;		/* in detailr; empty if there is no room */
Image	*picture;		/* what is there */
Prog	*pictured;		/* the program it is of */
Rectangle	smallr;		/* the first of the small pictures below it */
Image	*small[Npicture];	/* all of the program's, if there are several */
int	nsmall;
int	large;			/* which of them is the picture */
int	still;			/* which stands for the video, or -1 */
Job	*playing;		/* the video, from the click until it is stopped */
Image	*smallring;		/* the outline of that one, a mask */
Image	*ring;			/* the outline of the current program, a mask */
int	pad;			/* these follow the dpi */
int	facesize;
int	ringrad;		/* the corners of the ring */
int	ringwid;
int	cellw;
int	cellh;
int	ncol;
int	nshown;
int	off;			/* first row shown */
int	wallat;			/* pixels of the wall above it, on the way to off; -1: be there */
Image	*wall;			/* where it is drawn first */

Frame	query;			/* for search */
Part	parts[Nparts];
Part	*selected;		/* has the selection */
char	*said;			/* the text of the last part */
int	textline;		/* the first of its lines shown */
int	textat;			/* pixels of it above, on the way to textline */
Font	*titlefont;
Font	*namefont;		/* on the wall */

void	drawface(Image*, Prog*, Rectangle, Image*);

void*
emalloc(ulong n)
{
	void *v;

	v = mallocz(n, 1);
	if(v == nil)
		sysfatal("malloc: %r");
	setmalloctag(v, getcallerpc(&n));
	return v;
}

char*
estrdup(char *s)
{
	s = strdup(s);
	if(s == nil)
		sysfatal("strdup: %r");
	return s;
}

void
setstr(char **p, char *s)
{
	s = estrdup(s);
	free(*p);
	*p = s;
}

Image*
colour(int role)
{
	return display->theme[role];
}

/*
 * programs and their descriptions
 */

Prog*
findprog(char *name)
{
	int i;

	for(i = 0; i < nprog; i++)
		if(strcmp(progs[i]->name, name) == 0)
			return progs[i];
	return nil;
}

Prog*
addprog(char *name)
{
	Prog *p;

	p = findprog(name);
	if(p != nil)
		return p;
	p = emalloc(sizeof *p);
	p->name = estrdup(name);
	p->title = estrdup("");
	p->about = estrdup("");
	p->text = estrdup("");
	p->licence = estrdup("");
	p->release = estrdup("");
	p->from = estrdup("");
	p->home = estrdup("");
	p->video = estrdup("");
	p->bugs = estrdup("");
	p->needs = estrdup("");
	p->here = estrdup("");
	p->state = estrdup("");
	p->said = estrdup("");
	progs = realloc(progs, (nprog+1)*sizeof progs[0]);
	if(progs == nil)
		sysfatal("realloc: %r");
	progs[nprog++] = p;
	return p;
}

/* what people call it */
char*
called(Prog *p)
{
	if(p->title[0] != 0)
		return p->title;
	return p->name;
}

/* the description: its lines are joined, but an empty one ends a paragraph */
void
readtext(Prog *p)
{
	char *file, *line;
	Biobuf *b;
	Fmt f;
	int inside;

	file = smprint(Index "/%s/description", p->name);
	b = Bopen(file, OREAD);
	free(file);
	if(b == nil)
		return;
	fmtstrinit(&f);
	inside = 0;
	while((line = Brdstr(b, '\n', 1)) != nil){
		if(line[0] != 0)
			fmtprint(&f, "%s%s", inside? " ": "", line);
		else if(inside)
			fmtprint(&f, "\n\n");
		inside = line[0] != 0;
		free(line);
	}
	Bterm(b);
	free(p->text);
	p->text = fmtstrflush(&f);
	if(p->text == nil)
		sysfatal("fmtstrflush: %r");
}

/* a line of a description's source is a keyword and its value */
void
readsource(Prog *p, char *dir)
{
	char *file, *line, *s, *f[2];
	Biobuf *b;
	int n;

	file = smprint("%s/%s/source", dir, p->name);
	b = Bopen(file, OREAD);
	free(file);
	if(b == nil)
		return;
	p->build = 0;
	p->soon = 0;
	while((line = Brdstr(b, '\n', 1)) != nil){
		n = getfields(line, f, 2, 1, " \t");
		if(n > 0 && strcmp(f[0], "build") == 0)
			p->build = 1;
		if(n > 0 && strcmp(f[0], "soon") == 0)
			p->soon = 1;
		if(n == 2){
			if(strcmp(f[0], "title") == 0)
				setstr(&p->title, f[1]);
			else if(strcmp(f[0], "about") == 0)
				setstr(&p->about, f[1]);
			else if(strcmp(f[0], "licence") == 0)
				setstr(&p->licence, f[1]);
			else if(strcmp(f[0], "release") == 0)
				setstr(&p->release, f[1]);
			else if(strcmp(f[0], "home") == 0)
				setstr(&p->home, f[1]);
			else if(strcmp(f[0], "video") == 0)
				setstr(&p->video, f[1]);
			else if(strcmp(f[0], "bugs") == 0)
				setstr(&p->bugs, f[1]);
			else if(strcmp(f[0], "needs") == 0)
				setstr(&p->needs, f[1]);
			else if(strcmp(f[0], "size") == 0)
				p->size = atof(f[1]);
			else if(strcmp(f[0], "work") == 0)
				p->work = atof(f[1]);
			else if(strcmp(f[0], "tgz") == 0 || strcmp(f[0], "git") == 0){
				/* without the hash */
				s = strpbrk(f[1], " \t");
				if(s != nil)
					*s = 0;
				setstr(&p->from, f[1]);
			}
		}
		free(line);
	}
	Bterm(b);
}

/* the image called what in its description, or nil */
Image*
readpicture(char *name, char *what)
{
	char *file;
	Image *i;
	int fd;

	file = smprint(Index "/%s/%s", name, what);
	fd = open(file, OREAD);
	free(file);
	if(fd < 0)
		return nil;
	i = readimage(display, fd, 0);
	close(fd);
	return i;
}

/* is the theme's background a dark one? */
int
isdark(void)
{
	uchar c[3];

	if(unloadimage(colour(DBack), Rect(0, 0, 1, 1), c, sizeof c) != sizeof c)
		return 0;
	return c[0]+c[1]+c[2] < 3*128;
}

/* the rgb of a theme colour */
void
themergb(int role, uchar *rgb)
{
	uchar c[3];

	memset(c, 0, sizeof c);
	unloadimage(colour(role), Rect(0, 0, 1, 1), c, sizeof c);
	rgb[0] = c[2];
	rgb[1] = c[1];
	rgb[2] = c[0];
}

/* the colour part of the way from one of the theme's to another */
Image*
between(int from, int to, double part)
{
	Image *i;
	uchar a[3], b[3], c[3];
	int k;

	i = allocimage(display, Rect(0, 0, 1, 1), RGB24, 1, DNofill);
	if(i == nil)
		sysfatal("allocimage: %r");
	themergb(from, a);
	themergb(to, b);
	for(k = 0; k < 3; k++)
		c[2-k] = a[k]*(1-part) + b[k]*part + 0.5;
	loadimage(i, i->r, c, sizeof c);
	return i;
}

/*
 * The background goes from the theme's at the top part of the way to another
 * of its colours at the bottom, slowest at both ends.  It is a column of the
 * window's height, repeated, with the screen's coordinates.
 */
void
makeback(void)
{
	Rectangle r;
	uchar top[3], low[3], c[3];
	double t, most;
	int i, y, h;

	freeimage(backdrop);
	freeimage(scrollback);
	h = Dy(screen->r);
	r = Rect(0, screen->r.min.y, 1, screen->r.max.y);
	backdrop = allocimage(display, r, RGB24, 1, DNofill);
	scrollback = allocimage(display, Rect(0, 0, 1, h), RGB24, 1, DNofill);
	if(backdrop == nil || scrollback == nil)
		sysfatal("allocimage: %r");
	themergb(DBack, top);
	most = 0.67;
	themergb(DOutline, low);
	if(isdark()){
		most = 0.57;
		themergb(DSelect, low);
	}
	for(y = 0; y < h; y++){
		t = (double)y/h;
		t = most*t*t*(3 - 2*t);
		for(i = 0; i < 3; i++)
			c[2-i] = top[i]*(1-t) + low[i]*t + 0.5;
		r = Rect(0, backdrop->r.min.y + y, 1, backdrop->r.min.y + y + 1);
		loadimage(backdrop, r, c, sizeof c);
	}
	/* the theme's own would be too faint on it */
	freeimage(dimtext);
	dimtext = between(DTextdim, DText, 0.5);
	freeimage(highlight);
	highlight = between(DSelect, DText, 0.2);

	/* the scroll bar takes its background from the image's 0,0 */
	draw(scrollback, scrollback->r, backdrop, nil, scrollr.min);
}

/* nothing but the background in r */
void
clear(Rectangle r)
{
	draw(screen, r, backdrop, nil, r.min);
}

/* they are made again as they are drawn */
void
freeicons(void)
{
	int i;

	for(i = 0; i < nprog; i++){
		freeimage(progs[i]->icon);
		progs[i]->icon = nil;
	}
}

/* the faces for the theme, or the one for both */
void
readfaces(void)
{
	Prog *p;
	char *what;
	int i;

	what = isdark()? "face.dark": "face.light";
	for(i = 0; i < nprog; i++){
		p = progs[i];
		freeimage(p->face);
		p->face = readpicture(p->name, what);
		if(p->face == nil)
			p->face = readpicture(p->name, "face");
	}
	freeicons();
}

void
readdescriptions(void)
{
	Dir *d;
	Prog *p;
	int fd, i, n;

	fd = open(Index, OREAD);
	if(fd < 0)
		return;
	n = dirreadall(fd, &d);
	close(fd);
	for(i = 0; i < n; i++){
		if((d[i].mode & DMDIR) == 0)
			continue;
		p = addprog(d[i].name);
		p->indexed = 1;
		readsource(p, Index);
		readtext(p);
	}
	if(n > 0)
		free(d);
}

/* which are installed, until dist/ls says more about them */
void
readinstalled(void)
{
	Dir *d;
	Prog *p;
	char *file;
	int fd, i, n;

	fd = open(Rec, OREAD);
	if(fd < 0)
		return;
	n = dirreadall(fd, &d);
	close(fd);
	for(i = 0; i < n; i++){
		file = smprint(Rec "/%s/db", d[i].name);
		if(access(file, AEXIST) == 0){
			p = addprog(d[i].name);
			if(!p->indexed)
				readsource(p, Rec);
			setstr(&p->state, "here");
		}
		free(file);
	}
	if(n > 0)
		free(d);
}

int
installed(Prog *p)
{
	return p->state[0] != 0;
}

int
available(Prog *p)
{
	return installed(p) || p->inbin;
}

/* the programs to install before p can be built, at most n */
int
lacking(Prog *p, Prog **need, int n)
{
	char *names, *f[Nneed];
	Prog *q;
	int i, nf, nneed;

	names = estrdup(p->needs);
	nf = tokenize(names, f, nelem(f));
	nneed = 0;
	for(i = 0; i < nf && nneed < n; i++){
		q = findprog(f[i]);
		if(q != nil && !installed(q))
			need[nneed++] = q;
	}
	free(names);
	return nneed;
}

int
newer(Prog *p)
{
	return strcmp(p->state, "newer") == 0;
}

/* the ones that can be run first, then by name; those to come last */
int
progcmp(void *a, void *b)
{
	Prog *p, *q;

	p = *(Prog**)a;
	q = *(Prog**)b;
	if(available(p) != available(q))
		return available(q) - available(p);
	if(p->soon != q->soon)
		return p->soon - q->soon;
	return cistrcmp(called(p), called(q));
}

/* which have a command of their name in /bin from elsewhere? */
void
lookinbin(void)
{
	char *file;
	int i;

	for(i = 0; i < nprog; i++){
		file = smprint("/bin/%s", progs[i]->name);
		progs[i]->inbin = !installed(progs[i]) && access(file, AEXEC) == 0;
		free(file);
	}
}

/* does it have every word of the search in its names or in what it is? */
int
matches(Prog *p)
{
	char buf[Nsearch*UTFmax], *f[16];
	int i, n;

	snprint(buf, sizeof buf, "%S", search);
	n = tokenize(buf, f, nelem(f));
	for(i = 0; i < n; i++)
		if(cistrstr(p->name, f[i]) == nil && cistrstr(p->title, f[i]) == nil
		&& cistrstr(p->about, f[i]) == nil && cistrstr(p->text, f[i]) == nil)
			return 0;
	return 1;
}

/* changes when a program is installed or removed, here or elsewhere */
ulong
stamp(void)
{
	char *file;
	ulong t;
	Dir *d;
	int i;

	t = 0;
	d = dirstat(Rec);
	if(d != nil)
		t = d->mtime;
	free(d);
	for(i = 0; i < nprog; i++){
		file = smprint(Rec "/%s", progs[i]->name);
		d = dirstat(file);
		if(d != nil)
			t += d->mtime;
		free(d);
		free(file);
		file = smprint("/bin/%s", progs[i]->name);
		if(access(file, AEXEC) == 0)
			t++;
		free(file);
	}
	return t;
}

/* choose what is shown; keep the program the user picked if it still is */
void
choose(void)
{
	Prog *first;
	int i;

	first = nil;
	nshown = 0;
	for(i = 0; i < nprog; i++){
		progs[i]->shown = matches(progs[i]);
		if(!progs[i]->shown)
			continue;
		if(first == nil)
			first = progs[i];
		nshown++;
	}
	if(!picked || current == nil || !current->shown){
		current = first;
		picked = 0;
	}
}

/* the lines of dist/ls: name, state, releases, what it is */
void
takestates(char *text)
{
	char *line, *next, *f[4], *s;
	Prog *p;
	int i;

	for(i = 0; i < nprog; i++)
		setstr(&progs[i]->state, "");
	free(message);
	message = nil;
	for(line = text; line != nil && *line != 0; line = next){
		next = strchr(line, '\n');
		if(next != nil)
			*next++ = 0;
		if(getfields(line, f, 4, 0, "\t") != 4){
			if(message == nil)
				message = estrdup(line);
			continue;
		}
		p = addprog(f[0]);
		if(!p->indexed)
			readsource(p, Rec);
		setstr(&p->state, f[1]);
		s = strchr(f[2], ' ');
		if(s != nil)
			*s = 0;
		setstr(&p->here, f[2]);
	}
	lookinbin();
}

/*
 * The commands that p installed: names of files in the
 * directories bound to /bin.  Returns the one to run.
 */
char*
commands(Prog *p, char *all, int nall)
{
	char *file, *line, *f[2], *s, *bin, *e, *best;
	Biobuf *b;

	all[0] = 0;
	if(p->inbin)
		return estrdup(p->name);
	e = all;
	best = nil;
	file = smprint(Rec "/%s/db", p->name);
	b = Bopen(file, OREAD);
	free(file);
	if(b == nil)
		return nil;
	bin = smprint("%s/bin/", getenv("cputype"));
	while((line = Brdstr(b, '\n', 1)) != nil){
		if(getfields(line, f, 2, 1, " \t") == 2){
			s = nil;
			if(strncmp(f[0], bin, strlen(bin)) == 0)
				s = f[0] + strlen(bin);
			else if(strncmp(f[0], "rc/bin/", 7) == 0)
				s = f[0] + 7;
			if(s != nil && *s != 0){
				e = seprint(e, all+nall, " %s", s);
				if(best == nil || strcmp(s, p->name) == 0){
					free(best);
					best = estrdup(s);
				}
			}
		}
		free(line);
	}
	free(bin);
	Bterm(b);
	return best;
}

/*
 * running commands
 */

void
execproc(void *v)
{
	Exec *e;

	e = v;
	rfork(e->group? RFFDG|RFNOTEG: RFFDG);
	close(0);
	open("/dev/null", OREAD);
	dup(e->out, 1);
	dup(e->out, 2);
	close(e->out);
	close(e->in);
	procexec(e->pid, e->argv[0], e->argv);
	threadexits("exec");
}

/* what a command prints; if pid is not nil its note group's goes there */
char*
capture(char **argv, int *pid)
{
	char *s;
	Exec e;
	int p[2], n, len;

	if(pipe(p) < 0)
		return smprint("pipe: %r\n");
	e.in = p[0];
	e.out = p[1];
	e.group = pid != nil;
	e.argv = argv;
	e.pid = chancreate(sizeof(ulong), 0);
	proccreate(execproc, &e, Stack);
	n = recvul(e.pid);
	if(pid != nil)
		*pid = n;
	chanfree(e.pid);
	close(p[1]);

	s = nil;
	len = 0;
	do{
		s = realloc(s, len+1024+1);
		if(s == nil)
			sysfatal("realloc: %r");
		n = read(p[0], s+len, 1024);
		if(n > 0)
			len += n;
	}while(n > 0);
	s[len] = 0;
	close(p[0]);
	return s;
}

void
runner(void*)
{
	char *argv[3];
	Job *j;

	threadsetname("runner");
	for(;;){
		j = recvp(jobs);
		argv[0] = smprint("/bin/dist/%s", j->verb);
		argv[1] = nil;
		if(j->p != nil)
			argv[1] = j->p->name;
		argv[2] = nil;
		j->text = capture(argv, nil);
		free(argv[0]);
		sendp(done, j);
	}
}

void
videoproc(void *v)
{
	char *argv[4];
	Job *j;

	j = v;
	argv[0] = "/bin/dist/video";
	argv[1] = j->p->video;
	argv[2] = j->box;
	argv[3] = nil;
	j->text = capture(argv, &j->pid);
	sendp(done, j);
}

/* fetch the current program's video and play it in r */
void
playvideo(Rectangle r)
{
	Job *j;

	j = emalloc(sizeof *j);
	j->p = current;
	j->box = smprint("%d %d %d %d", r.min.x, r.min.y, r.max.x, r.max.y);
	setstr(&current->said, "");
	playing = j;
	proccreate(videoproc, j, Stack);
}

void
stopvideo(void)
{
	if(playing == nil)
		return;
	playing->stopped = 1;
	if(playing->pid > 0)
		postnote(PNGROUP, playing->pid, "interrupt");
	playing = nil;
}

/* the video is not in the window's note group */
int
onnote(void*, char*)
{
	if(playing != nil && playing->pid > 0)
		postnote(PNGROUP, playing->pid, "interrupt");
	return 0;
}

void
ask(Prog *p, int verb)
{
	Job *j;

	j = emalloc(sizeof *j);
	j->p = p;
	j->verb = "ls";
	if(p != nil)
		j->verb = verbs[verb].cmd;
	if(nbsendp(jobs, j) == 0){
		free(j);
		return;
	}
	if(p == nil)
		loading++;
	else{
		p->doing = verbs[verb].doing;
		setstr(&p->said, "");
	}
}

/* the pointer is back after a while: read the states again if they changed */
void
lookagain(ulong msec)
{
	static ulong last;
	ulong idle;
	int i;

	idle = msec - last;
	last = msec;
	if(idle < 1000 || loading)
		return;
	for(i = 0; i < nprog; i++)
		if(progs[i]->doing != nil)
			return;
	if(stamp() != seen)
		ask(nil, 0);
}

/* is the draw device's name in the program? */
int
isgraphical(char *cmd)
{
	static char want[] = "/draw/new";
	char *file;
	Biobuf *b;
	int c, n, yes;

	file = smprint("/bin/%s", cmd);
	b = Bopen(file, OREAD);
	free(file);
	if(b == nil)
		return 0;
	yes = 0;
	n = 0;
	while(!yes && (c = Bgetc(b)) >= 0){
		if(c != want[n])
			n = 0;
		if(c == want[n])
			n++;
		yes = want[n] == 0;
	}
	Bterm(b);
	return yes;
}

/* the file with its face for this theme, or an empty name */
char*
facefile(Prog *p)
{
	char *file;

	file = smprint(Index "/%s/face.%s", p->name, isdark()? "dark": "light");
	if(access(file, AREAD) == 0)
		return file;
	free(file);
	file = smprint(Index "/%s/face", p->name);
	if(access(file, AREAD) < 0)
		*file = 0;
	return file;
}

/*
 * Run it in a new window.  A program that draws has the window
 * to itself, unless it fails: then there is a shell under what
 * it said.  For any other there is a shell to type its arguments in.
 * The window scrolls, or a program that says much would wait for
 * its text to be read.  Riva shows the icon that the window is
 * given; rio knows of none and refuses.
 */
void
runprog(Prog *p)
{
	char all[1024], *cmd, *home, *face;
	int fd;

	cmd = commands(p, all, sizeof all);
	if(cmd == nil)
		return;
	fd = open("/dev/wctl", OWRITE);
	if(fd < 0){
		free(p->said);
		p->said = smprint("no new window: %r\n");
		free(cmd);
		return;
	}
	home = getenv("home");
	face = facefile(p);
	if(isgraphical(cmd))
		fprint(fd, "new -scroll -cd %s echo -n %s >/dev/label; "
			"echo icon %s >/dev/wctl >[2]/dev/null; %s || exec rc -i",
			home, cmd, face, cmd);
	else
		fprint(fd, "new -scroll -cd %s echo -n %s >/dev/label; "
			"echo icon %s >/dev/wctl >[2]/dev/null; echo %s: %q; exec rc -i",
			home, cmd, face, cmd, p->about);
	free(face);
	free(home);
	free(cmd);
	close(fd);
}

void
plumb(char *dst, char *text, int n)
{
	Plumbmsg m;
	int fd;

	fd = plumbopen("send", OWRITE);
	if(fd < 0)
		return;
	memset(&m, 0, sizeof m);
	m.src = "dist";
	m.dst = dst;
	m.wdir = Rec;
	m.type = "text";
	m.data = text;
	m.ndata = n;
	plumbsend(fd, &m);
	close(fd);
}

/* the description, in the editor */
void
showfiles(Prog *p)
{
	char *dir, *file;

	dir = Index;
	if(!p->indexed)
		dir = Rec;
	file = smprint("%s/%s/source", dir, p->name);
	plumb("edit", file, strlen(file));
	free(file);
}

/* does the system itself have a command of p's name?  dist won't replace that */
int
taken(Prog *p)
{
	char *file;
	int has;

	file = smprint("/%s/bin/%s", getenv("cputype"), p->name);
	has = access(file, AEXIST) == 0;
	free(file);
	return has;
}

/* what can be done with p now */
int
can(Prog *p, int verb)
{
	char all[1024], *cmd;
	int may;

	may = p->doing == nil && seen != 0 && access(Soft "/rc", AEXIST) == 0;
	switch(verb){
	case Run:
		if(!available(p))
			return 0;
		cmd = commands(p, all, sizeof all);
		free(cmd);
		return cmd != nil;
	case Pull:
	case Build:
		if(!may || p->soon || p->inbin && taken(p) || p->build != (verb == Build))
			return 0;
		return p->indexed && strcmp(p->state, "here") != 0 && strcmp(p->state, "edited") != 0;
	case Diff:
		if(!may)
			return 0;
		return newer(p) || strcmp(p->state, "edited") == 0;
	case Remove:
		return may && installed(p);
	case Home:
		return p->home[0] != 0;
	case Bugs:
		return p->bugs[0] != 0;
	}
	return 1;
}

void
act(Prog *p, int verb)
{
	Prog *need[Nneed];
	int i, n;

	switch(verb){
	case Run:
		runprog(p);
		break;
	case Files:
		showfiles(p);
		break;
	case Home:
		plumb(nil, p->home, strlen(p->home));
		break;
	case Bugs:
		plumb(nil, p->bugs, strlen(p->bugs));
		break;
	default:
		if(verb == Build){
			n = lacking(p, need, nelem(need));
			for(i = 0; i < n; i++)
				if(can(need[i], Pull))
					ask(need[i], Pull);
				else if(can(need[i], Build))
					ask(need[i], Build);
		}
		ask(p, verb);
	}
}

/*
 * the details
 */

/* where the text of the details starts */
int
detailx(void)
{
	return picturer.max.x + 4*pad;
}

/* text with line breaks between words, so that no line is wider than wid */
char*
wrapped(char *text, int wid, Font *f)
{
	char *s, *line, *space;

	text = estrdup(text);
	line = text;
	space = nil;
	for(s = text; *s != 0; s++){
		if(*s == '\n'){
			line = s+1;
			space = nil;
		}
		if(*s != ' ')
			continue;
		if(space != nil && stringnwidth(f, line, utfnlen(line, s-line)) > wid){
			*space = '\n';
			line = space+1;
		}
		space = s;
	}
	if(space != nil && stringwidth(f, line) > wid)
		*space = '\n';
	return text;
}

int
nlines(char *s)
{
	int n;

	n = 1;
	while((s = strchr(s, '\n')) != nil){
		s++;
		n++;
	}
	return n;
}

ulong
now(void)
{
	return nsec()/1000000;
}

/* each message to wake is answered by one to ticks, at the monitor's next picture */
void
ticker(void*)
{
	Vblank v;

	for(;;){
		recvul(wake);
		if(waitvblank(display, &v) < 0)
			sleep(15);
		sendul(ticks, 0);
	}
}

/* have tick called soon */
void
asktick(void)
{
	if(ticking)
		return;
	ticking = 1;
	lasttick = now();
	sendul(wake, 0);
}

/* at, moved towards goal by what is due after ms: fast at first */
int
nearer(int at, int goal, int ms)
{
	int d;

	d = (goal-at)*(1 - exp(-(double)ms/Slide));
	if(d == 0)
		d = goal > at? 1: -1;
	return at + d;
}

/* put text in a part at r and say where it ends */
int
showpart(Image *dst, Part *a, Rectangle r, Font *f, Image *col, char *text)
{
	Image *cols[NCOL];

	cols[BACK] = backdrop;
	cols[HIGH] = highlight;
	cols[BORD] = colour(DBorder);
	cols[TEXT] = col;
	cols[HTEXT] = colour(DText);
	/* a frame starts its text a margin further right */
	r.min.x -= frmargin(f);
	if(Dy(r) < f->height)
		r.max.y = r.min.y;
	frclear(&a->f, 0);
	frinit(&a->f, r, f, dst, cols);
	free(a->text);
	a->text = runesmprint("%s", text);
	if(a->text == nil)
		sysfatal("runesmprint: %r");
	if(Dy(r) > 0 && text[0] != 0)
		frinsert(&a->f, a->text, a->text+runestrlen(a->text), 0);
	frtick(&a->f, frptofchar(&a->f, a->f.p0), 0);
	if(text[0] == 0)
		return r.min.y;
	return r.min.y + a->f.nlines*f->height;
}

/* the text again, from another line */
/* line n of said, from 0, or its end */
char*
lineat(int n)
{
	char *s;

	for(s = said; n > 0 && *s != 0; s++)
		if(*s == '\n')
			n--;
	return s;
}

/* the text on its way to textline: the first of its lines can be cut */
void
slidetext(void)
{
	static Part a;
	Rectangle r;
	Image *i;
	int h;

	h = font->height;
	r = parts[Text].f.r;
	i = allocimage(display, r, screen->chan, 0, DNofill);
	if(i == nil)
		sysfatal("allocimage: %r");
	draw(i, r, backdrop, nil, r.min);
	r.min.x = detailx();
	r.min.y -= textat%h;
	r.max.y += h;
	showpart(i, &a, r, font, colour(DText), lineat(textat/h));
	draw(screen, i->r, i, nil, i->r.min);
	freeimage(i);
}

void
showtext(void)
{
	Rectangle r;

	textat = textline*font->height;
	r = parts[Text].f.entire;
	clear(r);
	r.min.x = detailx();
	showpart(screen, &parts[Text], r, font, colour(DText), lineat(textline));
}

/* only the machine a program comes from: files shows the whole address */
void
fromwhere(Fmt *f, Prog *p)
{
	char *s;
	int n;

	s = strstr(p->from, "://");
	if(s != nil){
		s += 3;
		n = strcspn(s, "/:");
	}else if((s = strchr(p->from, '@')) != nil){
		s++;
		n = strcspn(s, ":");
	}else{
		s = p->from;
		n = strlen(s);
	}
	fmtprint(f, "%.*s%s", n, s, p->build? ", built here": "");
}

void
version(Fmt *f, Prog *p)
{
	if(!installed(p)){
		fmtprint(f, "%s", p->soon? "coming soon": p->release);
		return;
	}
	fmtprint(f, "%s", p->here);
	if(!newer(p))
		return;
	if(strcmp(p->here, p->release) == 0)
		fmtprint(f, ", the description has changed");
	else
		fmtprint(f, ", newer: %s", p->release);
}

/* a line of the facts: its name is drawn here, its value goes to f */
void
fact(Fmt *f, char *name, Point *pt)
{
	if(pt->y >= detailr.min.y && pt->y + font->height <= detailr.max.y - pad)
		string(screen, *pt, dimtext, ZP, font, name);
	if(f->nfmt > 0)
		fmtprint(f, "\n");
	pt->y += font->height;
}

/* what a line of a file says after a word, or 0 */
double
number(char *file, char *word)
{
	Biobuf *b;
	char *line, *f[2];
	double v;

	b = Bopen(file, OREAD);
	if(b == nil)
		return 0;
	v = 0;
	while((line = Brdstr(b, '\n', 1)) != nil){
		if(getfields(line, f, 2, 1, " ") == 2 && strcmp(f[0], word) == 0)
			v = atof(f[1]);
		free(line);
	}
	Bterm(b);
	return v;
}

/* billions of cycles a second of all processors together */
double
speed(void)
{
	char buf[8192], *s;
	int fd, n, ncpu;
	double mhz;

	ncpu = 0;
	fd = open("/dev/sysstat", OREAD);
	if(fd >= 0){
		n = readn(fd, buf, sizeof buf);
		while(n > 0)
			if(buf[--n] == '\n')
				ncpu++;
		close(fd);
	}
	mhz = 0;
	fd = open("#P/cputype", OREAD);
	if(fd >= 0){
		n = read(fd, buf, sizeof buf-1);
		if(n > 0){
			buf[n] = 0;
			s = strrchr(buf, ' ');
			if(s != nil)
				mhz = atof(s+1);
		}
		close(fd);
	}
	if(ncpu < 1)
		ncpu = 1;
	if(mhz < 1)
		mhz = 1000;
	return ncpu*mhz/1000;
}

/*
 * The seconds that a billion cycles of a build last here.  Once
 * programs were built here, how long those took tells; before that
 * it is a guess from the processors, which are never all busy.
 */
double
pace(void)
{
	char *file;
	double t, time, work;
	int i;

	time = 0;
	work = 0;
	for(i = 0; i < nprog; i++){
		file = smprint(Rec "/%s/cost", progs[i]->name);
		t = number(file, "time");
		if(t > 0 && progs[i]->work > 0){
			time += t;
			work += progs[i]->work;
		}
		free(file);
	}
	if(work > 0)
		return time/work;
	return 1.7/speed();
}

void
howmuch(Fmt *f, double bytes)
{
	if(bytes < 1e6)
		fmtprint(f, "%.0f KB", bytes/1e3);
	else
		fmtprint(f, "%.0f MB", bytes/1e6);
}

void
howlong(Fmt *f, double sec)
{
	int min;

	min = sec/60 + 0.5;
	if(min >= 90)
		fmtprint(f, "about %d hours here", (min+30)/60);
	else if(min >= 10)
		fmtprint(f, "about %d minutes here", (min+2)/5*5);
	else if(min > 1)
		fmtprint(f, "about %d minutes here", min);
	else if(sec > 40)
		fmtprint(f, "about a minute here");
	else
		fmtprint(f, "less than a minute here");
}

/*
 * The facts below the text, which starts at y and gets what they leave;
 * returns where they start.  The commands are last since they may take several lines.
 */
int
showfacts(Prog *p, int y)
{
	Fmt f;
	Point pt;
	char all[1024], *best, *cmds, *values;
	int i, n, x, maxy, fetch, build, needs;
	Prog *need[Nneed];

	x = detailx() + stringwidth(font, "commands") + 4*pad;
	best = commands(p, all, sizeof all);
	cmds = nil;
	if(best != nil && all[0] != 0 && strcmp(all+1, p->name) != 0)
		cmds = wrapped(all+1, detailr.max.x - x - pad, font);
	free(best);
	fetch = p->size > 0 && (!installed(p) || newer(p));
	build = p->build && p->work > 0 && (!installed(p) || newer(p));
	needs = p->build && p->needs[0] != 0 && (!installed(p) || newer(p));
	n = 3 + fetch + build + needs;
	if(p->from[0] != 0)
		n++;
	if(cmds != nil)
		n += nlines(cmds);
	maxy = detailr.max.y - 2*pad - n*font->height;
	if(said[0] != 0 && y < maxy){
		y += nlines(said)*font->height + 2*pad;
		if(y > maxy)
			y = maxy;
	}

	fmtstrinit(&f);
	pt = Pt(detailx(), y);
	fact(&f, "name", &pt);
	fmtprint(&f, "%s", p->name);
	fact(&f, "version", &pt);
	version(&f, p);
	fact(&f, "licence", &pt);
	fmtprint(&f, "%s", p->licence);
	if(p->from[0] != 0){
		fact(&f, "from", &pt);
		fromwhere(&f, p);
	}
	if(fetch){
		fact(&f, "download", &pt);
		howmuch(&f, p->size);
	}
	if(needs){
		fact(&f, "needs", &pt);
		fmtprint(&f, "%s", p->needs);
		n = lacking(p, need, nelem(need));
		for(i = 0; i < n; i++)
			if(need[i]->size > 0){
				fmtprint(&f, "%s", i == 0? ", a download of ": " and ");
				howmuch(&f, need[i]->size);
			}
	}
	if(build){
		fact(&f, "build", &pt);
		howlong(&f, p->work*pace());
	}
	if(cmds != nil){
		fact(&f, "commands", &pt);
		fmtprint(&f, "%s", cmds);
	}
	free(cmds);
	values = fmtstrflush(&f);
	if(values == nil)
		sysfatal("fmtstrflush: %r");
	showpart(screen, &parts[Facts], Rect(x, y, detailr.max.x, detailr.max.y - pad), font, colour(DText), values);
	free(values);
	return y;
}

void
setsaid(void)
{
	Fmt f;
	char *s;

	fmtstrinit(&f);
	if(nprog == 0)
		fmtprint(&f, "There are no descriptions in " Index ".\n");
	else if(current == nil)
		fmtprint(&f, "Nothing has these words.\n");
	else{
		if(access(Soft "/rc", AEXIST) < 0)
			fmtprint(&f, "There is no place for programs yet, see dist/init in dist(1).\n");
		fmtprint(&f, "%s", current->said);
	}
	if(message != nil)
		fmtprint(&f, "%s\n", message);
	if(current != nil && current->text[0] != 0)
		fmtprint(&f, "%s%s", f.nfmt > 0? "\n": "", current->text);
	s = fmtstrflush(&f);
	if(s == nil)
		sysfatal("fmtstrflush: %r");
	free(said);
	said = wrapped(s, detailr.max.x - detailx() - 2*pad, font);
	free(s);
	textline = 0;
	textat = 0;
}

void
showdetail(void)
{
	Rectangle r;
	Prog *p;
	Rectangle ir;
	char *s;
	int i;

	r = detailr;
	r.min.x = picturer.max.x;
	clear(r);
	r = Rect(detailx(), detailr.min.y + 2*pad, detailr.max.x, detailr.max.y - pad);
	setsaid();
	p = current;
	if(p == nil){
		for(i = 0; i < Nparts; i++)
			showpart(screen, &parts[i], r, font, colour(DText), "");
	}else{
		ir.min = Pt(r.max.x - facesize - 2*pad, r.min.y);
		ir.max = addpt(ir.min, Pt(facesize, facesize));
		drawface(screen, p, ir, nil);
		r.max.x = ir.min.x - pad;
		s = wrapped(called(p), Dx(r) - pad, titlefont);
		r.min.y = showpart(screen, &parts[Title], r, titlefont, colour(DText), s);
		free(s);
		s = wrapped(p->about, Dx(r) - pad, font);
		r.min.y = showpart(screen, &parts[About], r, font, dimtext, s) + 2*pad;
		free(s);
		if(r.min.y < ir.max.y + pad)
			r.min.y = ir.max.y + pad;
		r.max.x = detailr.max.x;
		r.max.y = showfacts(p, r.min.y) - 2*pad;
	}
	showpart(screen, &parts[Text], r, font, colour(DText), lineat(textline));
	selected = &parts[Text];
}

void
scrolldetail(int lines)
{
	char *s;
	int n;

	n = 0;
	for(s = said; *s != 0; s = lineat(n))
		n++;
	n -= parts[Text].f.maxlines;
	textline += lines;
	if(textline > n)
		textline = n;
	if(textline < 0)
		textline = 0;
	if(textat != textline*font->height)
		asktick();
}

/* the text selected in the details, as a string */
char*
selection(void)
{
	Frame *f;

	f = &selected->f;
	return smprint("%.*S", (int)(f->p1-f->p0), selected->text+f->p0);
}

/* select from p0 to p1 instead of what was */
void
reselect(Frame *f, ulong p0, ulong p1)
{
	frdrawsel(f, frptofchar(f, f->p0), f->p0, f->p1, 0);
	f->p0 = p0;
	f->p1 = p1;
	if(p0 != p1)
		frdrawsel(f, frptofchar(f, p0), p0, p1, 1);
}

void
selectword(Frame *f, Rune *s)
{
	ulong p0, p1;

	p0 = p1 = f->p0;
	while(p0 > 0 && !isspacerune(s[p0-1]))
		p0--;
	while(p1 < f->nchars && !isspacerune(s[p1]))
		p1++;
	reselect(f, p0, p1);
}

/* how much of the pixel at x, y is inside a rounded rectangle at 0, 0 */
double
inside(int x, int y, int dx, int dy, double rad)
{
	double u, v;

	/* from the middle, how far past where the corners start */
	u = fabs(x + 0.5 - dx/2.0) - (dx/2.0 - rad);
	v = fabs(y + 0.5 - dy/2.0) - (dy/2.0 - rad);
	if(u < 0)
		u = 0;
	if(v < 0)
		v = 0;
	u = rad + 0.5 - hypot(u, v);
	if(u < 0)
		return 0;
	if(u > 1)
		return 1;
	return u;
}

/* a mask of a rectangle with round corners */
Image*
roundmask(int dx, int dy, double rad)
{
	Image *i;
	uchar *buf;
	int x, y;

	i = allocimage(display, Rect(0, 0, dx, dy), GREY8, 0, DNofill);
	if(i == nil)
		sysfatal("allocimage: %r");
	buf = emalloc(dx*dy);
	for(y = 0; y < dy; y++)
		for(x = 0; x < dx; x++)
			buf[y*dx + x] = 255*inside(x, y, dx, dy, rad);
	loadimage(i, i->r, buf, dx*dy);
	free(buf);
	return i;
}

/* a mask of the outline of a rectangle with round corners */
Image*
makering(int dx, int dy, int rad)
{
	Image *i, *hole;

	i = roundmask(dx, dy, rad);
	hole = roundmask(dx-2*ringwid, dy-2*ringwid, rad-ringwid);
	draw(i, insetrect(i->r, ringwid), display->black, hole, ZP);
	freeimage(hole);
	return i;
}

/* the pictures are read again as they are drawn */
void
freepictures(void)
{
	int i;

	freeimage(picture);
	picture = nil;
	for(i = 0; i < nsmall; i++)
		freeimage(small[i]);
	nsmall = 0;
}

void
makepalette(void)
{
	Image *half;
	int i;

	half = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x808080FF);
	if(half == nil)
		sysfatal("allocimage: %r");
	for(i = 0; i < Ncolour; i++){
		if(facecol[i] == nil)
			facecol[i] = allocimage(display, Rect(0, 0, 1, 1), RGB24, 1, DNofill);
		if(facecol[i] == nil)
			sysfatal("allocimage: %r");
		draw(facecol[i], facecol[i]->r, colour(palette[i][0]), nil, ZP);
		draw(facecol[i], facecol[i]->r, colour(palette[i][1]), half, ZP);
	}
	freeimage(half);
}

/*
 * drawing
 */

Font*
boldfont(char *name, char *other)
{
	Font *f;

	f = openfont(display, name);
	if(f == nil)
		f = openfont(display, other);
	if(f == nil)
		f = font;
	return f;
}

/* the width that the details' text needs: any title beside the face */
int
textwidth(void)
{
	int i, w, max;

	max = 30*stringwidth(font, "0");
	for(i = 0; i < nprog; i++){
		w = stringwidth(titlefont, called(progs[i]));
		if(w > max)
			max = w;
	}
	return max + facesize + 8*pad;
}

void
layout(void)
{
	Rectangle r;
	int i, w, h, lineht;

	pad = scalesize(display, 4);
	ringrad = scalesize(display, 8);
	ringwid = scalesize(display, 2);
	i = scalesize(display, 48);
	if(i != facesize){
		facesize = i;
		freeicons();
	}
	if(bigfont == nil)
		bigfont = boldfont("/mnt/font/GoBold/24a/font", "/lib/font/bit/lucidasans/boldunicode.13.font");
	if(titlefont == nil)
		titlefont = boldfont("/mnt/font/GoBold/18a/font", "/lib/font/bit/lucidasans/boldunicode.13.font");
	if(namefont == nil)
		namefont = boldfont("/mnt/font/GoBold/14a/font", "/lib/font/bit/lucidasans/boldunicode.8.font");
	if(hugefont == nil)
		hugefont = boldfont("/mnt/font/GoBold/48a/font", "/lib/font/bit/lucidasans/boldunicode.13.font");
	if(faded == nil)
		faded = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x707070FF);
	makepalette();

	r = screen->r;
	lineht = font->height + 2*pad;
	barr = r;
	barr.max.y = barr.min.y + lineht;
	detailr = r;
	detailr.min.y = r.max.y - Detaillines*font->height - 2*pad;
	if(detailr.min.y < r.min.y + Dy(r)/2)
		detailr.min.y = r.min.y + Dy(r)/2;
	/*
	 * The large picture is 16 by 10, and smaller where the text
	 * needs the width.  A row of small ones fits below it.
	 */
	picturer = insetrect(detailr, pad);
	picturer.min.y++;
	h = Dy(picturer);
	w = (h-pad)*4/5*16/10;
	if(w > Dx(detailr)/2)
		w = Dx(detailr)/2;
	if(w > Dx(picturer) - textwidth())
		w = Dx(picturer) - textwidth();
	if(w < 2*facesize)
		w = 0;
	picturer.max.x = picturer.min.x + w;
	smallr.min = Pt(picturer.min.x, picturer.min.y + w*10/16 + pad);
	i = (w-(Npicture-1)*pad)/Npicture;
	smallr.max = addpt(smallr.min, Pt(i, i*10/16));
	freepictures();
	freeimage(smallring);
	smallring = nil;
	if(w > 0)
		smallring = makering(Dx(smallr), Dy(smallr), ringrad/2);

	scrollr = r;
	scrollr.min.y = barr.max.y;
	scrollr.max.y = detailr.min.y;
	scrollr.max.x = r.min.x + Scrollwid;
	wallr = scrollr;
	wallr.min.x = scrollr.max.x;
	wallr.max.x = r.max.x;
	makeback();
	freeimage(wall);
	wall = nil;
	wallat = -1;

	/* the columns share the width */
	cellw = facesize + 26*stringwidth(font, "0") + 8*pad;
	ncol = Dx(wallr)/cellw;
	if(ncol < 1)
		ncol = 1;
	cellw = Dx(wallr)/ncol;
	cellh = namefont->height + font->height;
	if(cellh < facesize)
		cellh = facesize;
	cellh += 6*pad;
	freeimage(ring);
	ring = makering(cellw-pad, cellh-pad, ringrad);
}

int
wallrows(void)
{
	int n;

	n = Dy(wallr)/cellh;
	if(n < 1)
		n = 1;
	return n;
}

void
centre(Image *dst, Rectangle r, int y, Font *f, Image *col, char *s)
{
	int w;

	w = stringwidth(f, s);
	string(dst, Pt(r.min.x + (Dx(r)-w)/2, y), col, ZP, f, s);
}

/* s on dst from p up to maxx */
void
clipped(Image *dst, Point p, int maxx, Font *f, Image *col, char *s)
{
	int n;

	n = utflen(s);
	while(n > 0 && stringnwidth(f, s, n) > maxx - p.x)
		n--;
	stringn(dst, p, col, ZP, f, s, n);
}

/*
 * icons and pictures
 */

/*
 * Scale the rows of src, sw by sh pixels of 4 bytes, to dw pixels;
 * the rows become the columns of dst, so doing it twice does both.
 * A pixel is the average of those near it, the nearest counting
 * most; how near is a source pixel, or one of dst's if larger,
 * times blur.
 */
void
scalerows(uchar *dst, int dw, uchar *src, int sw, int sh, double blur)
{
	double at, near, sum;
	int x, y, i, n, first, left, *weight, *from;
	ulong v0, v1, v2, v3;
	uchar *p, *row;

	near = blur;
	if(sw > dw)
		near = blur*sw/dw;
	n = 2*near + 2;
	weight = emalloc(n*sizeof *weight);
	from = emalloc(n*sizeof *from);
	for(x = 0; x < dw; x++){
		at = (x+0.5)*sw/dw - 0.5;
		first = ceil(at-near);
		sum = 0;
		for(n = 0; first+n <= at+near; n++)
			sum += near - fabs(first+n-at);
		/* as parts of 65536 */
		left = 65536;
		for(i = 0; i < n; i++){
			weight[i] = (near - fabs(first+i-at))/sum*65536;
			left -= weight[i];
			from[i] = first+i;
			if(from[i] < 0)
				from[i] = 0;
			if(from[i] >= sw)
				from[i] = sw-1;
			from[i] *= 4;
		}
		weight[n/2] += left;
		row = src;
		for(y = 0; y < sh; y++){
			v0 = v1 = v2 = v3 = 32768;
			for(i = 0; i < n; i++){
				p = row + from[i];
				v0 += weight[i]*p[0];
				v1 += weight[i]*p[1];
				v2 += weight[i]*p[2];
				v3 += weight[i]*p[3];
			}
			dst[0] = v0>>16;
			dst[1] = v1>>16;
			dst[2] = v2>>16;
			dst[3] = v3>>16;
			dst += 4;
			row += 4*sw;
		}
	}
	free(weight);
	free(from);
}

/* a copy of i in another size */
Image*
scaled(Image *i, int dx, int dy, double blur)
{
	uchar *src, *half, *dst;
	Image *t;
	Rectangle r;
	int w, h;

	w = Dx(i->r);
	h = Dy(i->r);
	if(w < 1 || h < 1 || dx < 1 || dy < 1)
		return nil;
	r = Rect(0, 0, w, h);
	t = allocimage(display, r, RGBA32, 0, DTransparent);
	if(t == nil)
		return nil;
	draw(t, r, i, nil, i->r.min);
	src = emalloc(4*w*h);
	unloadimage(t, r, src, 4*w*h);
	freeimage(t);

	half = emalloc(4*dx*h);
	scalerows(half, dx, src, w, h, blur);
	free(src);
	dst = emalloc(4*dx*dy);
	scalerows(dst, dy, half, h, dx, blur);
	free(half);

	r = Rect(0, 0, dx, dy);
	t = allocimage(display, r, RGBA32, 0, DNofill);
	if(t != nil)
		loadimage(t, r, dst, 4*dx*dy);
	free(dst);
	return t;
}

/* i as large as fits in dx by dy */
Image*
fitted(Image *i, int dx, int dy)
{
	int w, h;

	w = Dx(i->r);
	h = Dy(i->r);
	if(w*dy > h*dx)
		dy = h*dx/w;
	else
		dx = w*dy/h;
	return scaled(i, dx, dy, 1);
}

/* the capital initials of the first two words of a name, or of the only one */
void
initials(char *name, char *letters)
{
	Rune c;

	chartorune(&c, name);
	c = toupperrune(c);
	letters += runetochar(letters, &c);
	name = strpbrk(name, "-_.+");
	if(name != nil && name[1] != 0){
		chartorune(&c, name+1);
		c = toupperrune(c);
		letters += runetochar(letters, &c);
	}
	*letters = 0;
}

/* a face for a program that comes without: letters cut out of a rounded box */
Image*
letterface(Prog *p, int size)
{
	char letters[2*UTFmax+1], *s;
	Image *i, *m;
	Font *f;
	ulong hash;

	i = allocimage(display, Rect(0, 0, size, size), RGBA32, 0, DTransparent);
	if(i == nil)
		return nil;
	m = roundmask(size, size, size/6);
	initials(p->name, letters);
	f = size > facesize? hugefont: bigfont;
	centre(m, m->r, (size-f->height)/2, f, display->black, letters);

	hash = 0;
	for(s = p->name; *s != 0; s++)
		hash = hash*31 + (uchar)*s;
	draw(i, i->r, facecol[hash%Ncolour], m, ZP);
	freeimage(m);
	return i;
}

Image*
sizedface(Prog *p, int size)
{
	if(p->face == nil)
		return letterface(p, size);
	return fitted(p->face, size, size);
}

/* p's face in the middle of r and as large, through mask */
void
drawface(Image *dst, Prog *p, Rectangle r, Image *mask)
{
	Image *i;
	Point q;

	if(Dx(r) != facesize)
		i = sizedface(p, Dx(r));
	else{
		if(p->icon == nil)
			p->icon = sizedface(p, facesize);
		i = p->icon;
	}
	if(i == nil)
		return;
	q = Pt((Dx(r)-Dx(i->r))/2, (Dy(r)-Dy(i->r))/2);
	draw(dst, rectaddpt(i->r, addpt(r.min, q)), i, mask, ZP);
	if(i != p->icon)
		freeimage(i);
}

/*
 * A soft shadow on dst of p's face at r, a little below it.  There is
 * none under the face itself, which may let it through,
 * nor in the letters of a generated one, to keep them clear.
 */
void
dropshadow(Image *dst, Prog *p, Rectangle r)
{
	Image *face, *under, *shape, *soft, *half, *clear;
	Rectangle fr;
	int blur;

	blur = Dx(r)/8;
	face = sizedface(p, Dx(r));
	under = allocimage(display, r, dst->chan, 0, DNofill);
	/* the face in black, with room round it for the blur */
	shape = allocimage(display, insetrect(r, -2*blur), RGBA32, 0, DTransparent);
	half = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x808080FF);
	if(face == nil || under == nil || shape == nil || half == nil)
		sysfatal("allocimage: %r");
	fr = rectaddpt(face->r, addpt(r.min, Pt((Dx(r)-Dx(face->r))/2, (Dy(r)-Dy(face->r))/2)));
	draw(under, r, dst, nil, r.min);
	draw(shape, fr, display->black, face, ZP);
	soft = scaled(shape, Dx(shape->r), Dy(shape->r), blur);
	if(soft == nil)
		sysfatal("allocimage: %r");
	draw(dst, rectaddpt(shape->r, Pt(0, blur/2)), soft, half, ZP);
	clear = face;
	if(p->face == nil)
		clear = roundmask(Dx(r), Dy(r), Dx(r)/6);
	gendraw(dst, fr, under, fr.min, clear, ZP);
	if(clear != face)
		freeimage(clear);
	freeimage(soft);
	freeimage(half);
	freeimage(shape);
	freeimage(under);
	freeimage(face);
}

/* in place of a picture: the icon, twice as big, on a blurred part of itself */
Image*
iconpicture(Prog *p, int dx, int dy)
{
	Image *icon, *part, *back, *tint;
	Rectangle r;
	int w, h;

	r = Rect(0, 0, facesize, facesize);
	icon = allocimage(display, r, XRGB32, 0, DNofill);
	if(icon == nil)
		return nil;
	draw(icon, r, colour(DBack), nil, ZP);
	drawface(icon, p, r, nil);

	/* the middle of it, in the shape of the box */
	w = facesize*2/Overscale;
	h = w*dy/dx;
	part = allocimage(display, Rect(0, 0, w, h), XRGB32, 0, DNofill);
	if(part == nil){
		freeimage(icon);
		return nil;
	}
	draw(part, part->r, icon, nil, Pt((facesize-w)/2, (facesize-h)/2));
	freeimage(icon);
	back = scaled(part, dx, dy, w/5.0);
	freeimage(part);
	if(back == nil)
		return nil;

	tint = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x808080FF);
	if(tint != nil)
		draw(back, back->r, colour(DBack), tint, ZP);
	freeimage(tint);
	w = 2*facesize;
	if(w > dy*3/4)
		w = dy*3/4;
	r.min = Pt((dx-w)/2, (dy-w)/2);
	r.max = addpt(r.min, Pt(w, w));
	dropshadow(back, p, r);
	drawface(back, p, r, nil);
	return back;
}

/* the program's picture number i, from 0, or nil */
Image*
numbered(Prog *p, int i)
{
	char what[32];

	if(i == 0)
		return readpicture(p->name, "picture");
	snprint(what, sizeof what, "picture.%d", i+1);
	return readpicture(p->name, what);
}

/* where the small picture i goes */
Rectangle
smallat(int i)
{
	return rectaddpt(smallr, Pt(i*(Dx(smallr)+pad), 0));
}

/* a mark for a video on i, which it can start: a triangle on a dark disc */
void
playmark(Image *i)
{
	Image *big, *mark, *dark;
	Point c, t[3];
	int n;

	if(i == nil)
		return;
	/* drawn four times as large, to be smooth */
	n = Dy(i->r)/3;
	big = allocimage(display, Rect(0, 0, 4*n, 4*n), RGBA32, 0, DTransparent);
	dark = allocimage(display, Rect(0, 0, 1, 1), RGBA32, 1, setalpha(DBlack, 0xA0));
	if(big == nil || dark == nil)
		sysfatal("allocimage: %r");
	c = Pt(2*n, 2*n);
	fillellipse(big, c, 2*n-4, 2*n-4, dark, ZP);
	t[0] = addpt(c, Pt(-n/2-n/8, -n+n/8));
	t[1] = addpt(c, Pt(-n/2-n/8, n-n/8));
	t[2] = addpt(c, Pt(n, 0));
	fillpoly(big, t, 3, ~0, display->white, ZP);
	mark = scaled(big, n, n, 1);
	if(mark != nil){
		c = Pt((Dx(i->r)-n)/2, (Dy(i->r)-n)/2);
		draw(i, rectaddpt(mark->r, addpt(i->r.min, c)), mark, nil, ZP);
	}
	freeimage(mark);
	freeimage(dark);
	freeimage(big);
}

/* the program's picture number i to fit in dx by dy, or nil */
Image*
sizedpicture(Prog *p, int i, int dx, int dy)
{
	Image *whole, *pic;

	if(i == still){
		whole = readpicture(p->name, "still");
		if(whole == nil)
			whole = numbered(p, 0);
		if(whole == nil)
			return iconpicture(p, dx, dy);
	}else
		whole = numbered(p, i);
	if(whole == nil)
		return nil;
	pic = fitted(whole, dx, dy);
	freeimage(whole);
	return pic;
}

/* read what is shown of the current program, now that it or large has changed */
void
readpictures(void)
{
	Image *i;
	int n, dx, dy;

	if(pictured != current){
		pictured = current;
		large = 0;
	}
	if(picture != nil)
		return;

	if(nsmall == 0){
		dx = Dx(smallr) - 3*ringwid;
		dy = Dy(smallr) - 3*ringwid;
		n = Npicture;
		if(current->video[0] != 0)
			n--;
		still = -1;
		while(nsmall < n && (i = sizedpicture(current, nsmall, dx, dy)) != nil)
			small[nsmall++] = i;
		if(current->video[0] != 0){
			still = nsmall;
			small[nsmall] = sizedpicture(current, still, dx, dy);
			playmark(small[nsmall++]);
		}
	}
	dy = Dy(picturer);
	if(nsmall > 1)
		dy = smallr.min.y - pad - picturer.min.y;
	if(nsmall > 0)
		picture = sizedpicture(current, large, Dx(picturer), dy);
	else
		picture = iconpicture(current, Dx(picturer), dy);
	if(large == still)
		playmark(picture);
}

/* i in the middle of r */
void
drawmiddle(Image *i, Rectangle r)
{
	Point p;

	if(i == nil)
		return;
	p = Pt((Dx(r)-Dx(i->r))/2, (Dy(r)-Dy(i->r))/2);
	draw(screen, rectaddpt(i->r, addpt(r.min, p)), i, nil, ZP);
}

/* where the large picture goes */
Rectangle
largeat(void)
{
	Rectangle r;

	r = picturer;
	if(nsmall > 1)
		r.max.y = smallr.min.y - pad;
	return r;
}

void
drawpicture(void)
{
	Rectangle r;
	Point p;
	int i;

	r = detailr;
	r.min.y++;
	r.max.x = picturer.max.x;
	clear(r);
	if(current == nil || Dx(picturer) == 0)
		return;
	if(pictured != current){
		stopvideo();
		freepictures();
		pictured = nil;
		if(hurried)
			return;
		flushimage(display, 1);
	}
	readpictures();
	if(nsmall > 1){
		for(i = 0; i < nsmall; i++)
			drawmiddle(small[i], smallat(i));
		draw(screen, smallat(large), colour(DFocus), smallring, ZP);
	}
	r = largeat();
	drawmiddle(picture, r);
	if(playing != nil){
		/* until its first frame */
		p = Pt(stringwidth(font, "loading"), font->height);
		r.min = addpt(r.min, Pt((Dx(r)-p.x)/2, Dy(r) - 2*p.y));
		r.max = addpt(r.min, p);
		draw(screen, insetrect(r, -pad), display->black, nil, ZP);
		string(screen, r.min, display->white, ZP, font, "loading");
	}
}

void
drawprog(Image *dst, Prog *p)
{
	Rectangle r;
	char *word;
	Image *col;
	Point pt;
	int maxx, w;

	if(p == current)
		draw(dst, insetrect(p->r, pad/2), colour(DFocus), ring, ZP);
	r.min = addpt(p->r.min, Pt(3*pad, (Dy(p->r)-facesize)/2));
	r.max = addpt(r.min, Pt(facesize, facesize));
	drawface(dst, p, r, p->soon && !available(p)? faded: nil);

	word = p->state;
	col = dimtext;
	if(p->doing != nil){
		word = p->doing;
		col = colour(DText);
	}else if(p->inbin)
		word = "in /bin";
	else if(!installed(p) && p->soon)
		word = "soon";
	else if(!installed(p) && p->build)
		word = "source";

	/* the name, with the state at the right on the same base line */
	maxx = p->r.max.x - 3*pad;
	pt.x = r.max.x + 3*pad;
	pt.y = p->r.min.y + (Dy(p->r) - namefont->height - font->height)/2;
	w = stringwidth(font, word);
	string(dst, Pt(maxx-w, pt.y + namefont->ascent - font->ascent), col, ZP, font, word);
	clipped(dst, pt, maxx - w - pad, namefont, colour(DText), called(p));
	pt.y += namefont->height;
	clipped(dst, pt, maxx, font, dimtext, p->about);
}

void
drawwall(void)
{
	Rectangle r, t;
	Prog *p;
	int i, n, nrow, vis;

	vis = wallrows();
	nrow = (nshown+ncol-1)/ncol;
	if(off > nrow-vis)
		off = nrow-vis;
	if(off < 0)
		off = 0;
	if(wallat < 0)
		wallat = off*cellh;
	if(wallat != off*cellh)
		asktick();

	if(wall == nil){
		r = wallr;
		r.max.y = r.min.y + vis*cellh;
		if(!rectclip(&r, wallr))
			return;
		wall = allocimage(display, r, screen->chan, 0, DNofill);
		if(wall == nil)
			sysfatal("allocimage: %r");
	}
	draw(wall, wall->r, backdrop, nil, wall->r.min);
	n = 0;
	for(i = 0; i < nprog; i++){
		p = progs[i];
		p->r = Rect(0, 0, 0, 0);
		if(!p->shown)
			continue;
		r.min = addpt(wallr.min, Pt(n%ncol*cellw, n/ncol*cellh - wallat));
		r.max = addpt(r.min, Pt(cellw, cellh));
		if(rectXrect(r, wall->r)){
			p->r = r;
			drawprog(wall, p);
		}
		n++;
	}

	draw(screen, wall->r, wall, nil, wall->r.min);
	clear(Rect(wallr.min.x, wall->r.max.y, wallr.max.x, wallr.max.y));

	t = scrollr;
	if(nrow > vis){
		t.min.y = scrollr.min.y + Dy(scrollr)*wallat/(nrow*cellh);
		t.max.y = t.min.y + Dy(scrollr)*vis/nrow;
	}
	drawscroll(screen, scrollr, t, scrollback, Lit);
}

/* what is typed, in a frame for its tick */
void
drawquery(Rectangle r)
{
	Image *cols[NCOL];
	ulong n;

	cols[BACK] = backdrop;
	cols[HIGH] = highlight;
	cols[BORD] = colour(DBorder);
	cols[TEXT] = colour(DText);
	cols[HTEXT] = colour(DText);
	frclear(&query, 0);
	frinit(&query, r, font, screen, cols);
	n = runestrlen(search);
	frinsert(&query, search, search+n, 0);
	if(n == 0)
		string(screen, addpt(query.r.min, Pt(pad, 0)), dimtext, ZP, font, "type to search");
	frtick(&query, frptofchar(&query, query.p0), 0);
	query.p0 = search0;
	query.p1 = search1;
	frdrawsel(&query, frptofchar(&query, query.p0), query.p0, query.p1, 1);
}

void
drawbar(void)
{
	Rectangle r;
	Point p;

	clear(barr);
	p = Pt(barr.max.x - pad, barr.min.y + pad);
	if(loading){
		p.x -= stringwidth(font, "looking");
		string(screen, p, dimtext, ZP, font, "looking");
	}

	r.min = Pt(wallr.min.x, p.y);
	r.max = Pt(p.x - pad, p.y + font->height);
	drawquery(r);
	draw(screen, Rect(barr.min.x, barr.max.y-1, barr.max.x, barr.max.y), colour(DBorder), nil, ZP);
}

void
redraw(void)
{
	drawbar();
	drawwall();
	showdetail();
	draw(screen, Rect(detailr.min.x, detailr.min.y, detailr.max.x, detailr.min.y+1),
		colour(DBorder), nil, ZP);
	/* last, since it can take a while */
	drawpicture();
	flushimage(display, 1);
}

/*
 * mouse and keys
 */

Prog*
progat(Point p)
{
	int i;

	if(!ptinrect(p, wallr))
		return nil;
	for(i = 0; i < nprog; i++)
		if(progs[i]->shown && ptinrect(p, progs[i]->r))
			return progs[i];
	return nil;
}

/* the menu's word for a build, which says what is installed first */
char*
buildword(Prog *p)
{
	Prog *need[Nneed];
	Fmt f;
	char *s;
	int i, n;

	n = lacking(p, need, nelem(need));
	fmtstrinit(&f);
	for(i = 0; i < n; i++)
		fmtprint(&f, "%s%s", i == 0? "get ": ", ", need[i]->name);
	fmtprint(&f, "%sbuild", n > 0? " and ": "");
	s = fmtstrflush(&f);
	if(s == nil)
		sysfatal("fmtstrflush: %r");
	return s;
}

void
progmenu(void)
{
	char *words[Nverb+1], *build;
	int which[Nverb];
	Menu m;
	int i, n;

	build = buildword(current);
	n = 0;
	for(i = 0; i < Nverb; i++)
		if(can(current, i)){
			words[n] = verbs[i].word;
			if(i == Build)
				words[n] = build;
			which[n++] = i;
		}
	words[n] = nil;
	memset(&m, 0, sizeof m);
	m.item = words;
	i = menuhit(3, mctl, &m, nil);
	free(build);
	if(i >= 0)
		act(current, which[i]);
}

/* s in place of what is selected in the search, as far as there is room */
void
replace(char *s)
{
	Rune new[Nsearch];
	int i, n, room;

	room = Nsearch - runestrlen(search) + (search1-search0);
	runesnprint(new, room, "%s", s);
	n = runestrlen(new);
	for(i = 0; i < n; i++)
		if(new[i] < ' ')
			new[i] = ' ';
	runestrcpy(new+n, search+search1);
	runestrcpy(search+search0, new);
	search0 += n;
	search1 = search0;
}

void
look(char *s)
{
	search0 = 0;
	search1 = runestrlen(search);
	replace(s);
	choose();
}

void
putsnarf(char *s)
{
	int fd;

	fd = open("/dev/snarf", OWRITE|OTRUNC);
	if(fd < 0)
		return;
	write(fd, s, strlen(s));
	close(fd);
}

/* the selection in the search, to the snarf buffer */
void
snarfsearch(void)
{
	char *s;

	if(search0 == search1)
		return;
	s = smprint("%.*S", (int)(search1-search0), search+search0);
	if(s == nil)
		return;
	putsnarf(s);
	free(s);
}

void
cut(void)
{
	snarfsearch();
	replace("");
}

void
paste(void)
{
	char buf[Nsearch*UTFmax];
	int fd, n;

	fd = open("/dev/snarf", OREAD);
	if(fd < 0)
		return;
	n = readn(fd, buf, sizeof buf - 1);
	close(fd);
	if(n <= 0)
		return;
	buf[n] = 0;
	replace(buf);
}

void
textmenu(void)
{
	char *s;

	if(selected->f.p0 == selected->f.p1)
		return;
	s = selection();
	switch(menuhit(2, mctl, &editmenu, nil)){
	case 0:
		putsnarf(s);
		break;
	case 1:
		plumb(nil, s, strlen(s));
		break;
	case 2:
		look(s);
		redraw();
		break;
	}
	free(s);
}

/* is this click the second of two in one place? */
int
isdouble(void)
{
	static Point lastp;
	static ulong lastms;
	Point p;
	ulong ms;
	int yes;

	p = mctl->xy;
	ms = mctl->msec;
	yes = ms-lastms < Dblms && abs(p.x-lastp.x) <= 3 && abs(p.y-lastp.y) <= 3;
	lastp = p;
	lastms = ms;
	if(yes)
		lastms = 0;
	return yes;
}

void
clickdetail(void)
{
	Part *a;
	int twice;

	if(mctl->buttons != 1)
		return;
	twice = isdouble();
	for(a = parts; a < parts+Nparts-1 && mctl->xy.y >= a[1].f.entire.min.y; a++)
		;
	if(a != selected)
		reselect(&selected->f, 0, 0);
	selected = a;
	frselect(&a->f, mctl);
	if(twice && a->f.p0 == a->f.p1)
		selectword(&a->f, a->text);
	flushimage(display, 1);
}

/* the search changed */
void
research(void)
{
	choose();
	redraw();
}

void
searchmenu(void)
{
	switch(menuhit(2, mctl, &querymenu, nil)){
	case 0:
		cut();
		break;
	case 1:
		paste();
		break;
	case 2:
		snarfsearch();
		break;
	}
	research();
}

/* select in the search; with button 1 still down, 2 cuts and 3 pastes */
void
clicksearch(void)
{
	int b, twice;

	twice = isdouble();
	frselect(&query, mctl);
	if(twice && query.p0 == query.p1)
		selectword(&query, search);
	search0 = query.p0;
	search1 = query.p1;
	flushimage(display, 1);
	while(mctl->buttons != 0){
		b = mctl->buttons;
		if(b == (1|2)){
			cut();
			research();
		}else if(b == (1|4)){
			paste();
			research();
		}
		while(mctl->buttons == b)
			readmouse(mctl);
	}
}

/*
 * Make the small picture under the mouse the large one; on the
 * large one, the next.  The video starts at a click on either, and
 * stops at the next.
 */
void
clickpicture(void)
{
	int i, was;

	if(nsmall == 0)
		return;
	was = playing != nil;
	stopvideo();
	i = large;
	if(nsmall > 1 && mctl->xy.y >= smallr.min.y){
		for(i = 0; i < nsmall && !ptinrect(mctl->xy, smallat(i)); i++)
			;
		if(i == nsmall)
			i = large;
	}else if(large != still)
		i = (large+1)%nsmall;
	if(i != large){
		large = i;
		freeimage(picture);
		picture = nil;
	}
	if(i == still && !was)
		playvideo(largeat());
	drawpicture();
	flushimage(display, 1);
}

void
clickwall(void)
{
	Prog *p;
	int twice;

	p = progat(mctl->xy);
	if(p != nil)
		picked = 1;
	if(p != nil && p != current){
		current = p;
		redraw();
	}
	if(mctl->buttons == 1 && p != nil){
		twice = isdouble();
		if(twice && can(p, Run))
			act(p, Run);
	}
}

void
clickscroll(void)
{
	int n;

	n = (mctl->xy.y-scrollr.min.y)/cellh;
	if(n < 1)
		n = 1;
	if(mctl->buttons == 1)
		off -= n;
	else if(mctl->buttons == 4)
		off += n;
	else
		off = (nshown+ncol-1)/ncol*(mctl->xy.y-scrollr.min.y)/Dy(scrollr);
	drawwall();
	flushimage(display, 1);
}

void
domouse(void)
{
	static int was;
	int b, dir;

	b = mctl->buttons;
	if(b & (8|16)){
		dir = 1;
		if(b & 8)
			dir = -1;
		if(ptinrect(mctl->xy, detailr))
			scrolldetail(dir);
		else{
			off += dir;
			drawwall();
			flushimage(display, 1);
		}
	}else if(b != 0 && was == 0){
		if(textat != textline*font->height)
			showtext();
		if(b == 1 && ptinrect(mctl->xy, barr))
			clicksearch();
		else if(b == 2 && ptinrect(mctl->xy, barr))
			searchmenu();
		else if(b == 2)
			textmenu();
		else if(ptinrect(mctl->xy, scrollr))
			clickscroll();
		else if(ptinrect(mctl->xy, picturer) && b == 1)
			clickpicture();
		else if(ptinrect(mctl->xy, detailr) && b == 1)
			clickdetail();
		else{
			clickwall();
			if(b == 4 && current != nil){
				progmenu();
				redraw();
			}
		}
	}
	was = mctl->buttons;
}

/* make the program n places further on the current one, if there is one, and show it */
int
move(int n)
{
	int i, at, want;

	at = 0;
	for(i = 0; i < nprog && progs[i] != current; i++)
		at += progs[i]->shown;
	want = at + n;
	if(want < 0 || want >= nshown)
		return 0;
	for(i = 0; i < nprog; i++){
		if(!progs[i]->shown)
			continue;
		if(want-- == 0)
			current = progs[i];
	}
	picked = 1;
	want = (at+n)/ncol;
	if(want < off)
		off = want;
	if(want >= off+wallrows())
		off = want - wallrows() + 1;
	return 1;
}

/* a key that changes the search or moves in it; is it one? */
int
edit(Rune k)
{
	char buf[UTFmax+1];
	int n;

	n = runestrlen(search);
	switch(k){
	case Kesc:
		search0 = 0;
		search1 = n;
		replace("");
		break;
	case Knack:
		search0 = 0;
		replace("");
		break;
	case Kbs:
		if(search0 == search1 && search0 > 0)
			search0--;
		replace("");
		break;
	case Ketb:
		if(search0 == search1){
			while(search0 > 0 && isspacerune(search[search0-1]))
				search0--;
			while(search0 > 0 && !isspacerune(search[search0-1]))
				search0--;
		}
		replace("");
		break;
	case Ksoh:
	case Khome:
		search0 = search1 = 0;
		break;
	case Kenq:
	case Kend:
		search0 = search1 = n;
		break;
	case Kleft:
		if(n == 0)
			return 0;
		if(search0 == search1 && search0 > 0)
			search0--;
		search1 = search0;
		break;
	case Kright:
		if(n == 0)
			return 0;
		if(search0 == search1 && search1 < n)
			search1++;
		search0 = search1;
		break;
	default:
		if(k < ' ' || k == Kdel || (k&~0xFFF) == KF)
			return 0;
		snprint(buf, sizeof buf, "%C", k);
		replace(buf);
		break;
	}
	return 1;
}

/* the picture comes at once for a single key, after the last one when they come fast */
void
hurry(void)
{
	ulong t;

	t = now();
	hurried = t - lastkey < Burst;
	lastkey = t;
	if(hurried)
		asktick();
}

/* go on with what scrolls, and see whether it is time for the picture */
void
tick(void)
{
	int ms, goal;

	ticking = 0;
	ms = now() - lasttick;
	goal = textline*font->height;
	if(textat != goal){
		textat = nearer(textat, goal, ms);
		if(textat == goal)
			showtext();
		else{
			slidetext();
			asktick();
		}
	}
	goal = off*cellh;
	if(wallat != goal){
		wallat = nearer(wallat, goal, ms);
		drawwall();
	}else if(hurried && now() - lastkey >= Pause){
		hurried = 0;
		drawpicture();
	}
	if(hurried)
		asktick();
	flushimage(display, 1);
}

void
type(Rune k)
{
	hurry();
	if(edit(k)){
		wallat = -1;
		research();
		return;
	}
	switch(k){
	case Kdel:
		stopvideo();
		threadexitsall(nil);
	case '\n':
		if(current != nil && can(current, Run))
			act(current, Run);
		break;
	case Kleft:
		move(-1);
		break;
	case Kright:
		move(1);
		break;
	case Kup:
		if(!move(-ncol))
			move(-1);
		break;
	case Kdown:
		if(!move(ncol))
			move(1);
		break;
	case Kpgup:
		off -= wallrows();
		break;
	case Kpgdown:
		off += wallrows();
		break;
	}
	research();
}

void
finish(Job *j)
{
	if(j->box != nil){
		if(playing == j)
			playing = nil;
		if(!j->stopped)
			setstr(&j->p->said, j->text);
		free(j->box);
	}else if(j->p == nil){
		loading--;
		takestates(j->text);
		seen = stamp();
		choose();
	}else{
		j->p->doing = nil;
		setstr(&j->p->said, j->text);
		ask(nil, 0);
	}
	free(j->text);
	free(j);
	redraw();
}

void
usage(void)
{
	fprint(2, "usage: dist/pick [name]\n");
	threadexitsall("usage");
}

void
threadmain(int argc, char *argv[])
{
	Mouse m;
	Rune k;
	Job *j;
	int dark;
	Alt a[] = {
		{nil, &m, CHANRCV},
		{nil, nil, CHANRCV},
		{nil, &k, CHANRCV},
		{nil, &j, CHANRCV},
		{nil, nil, CHANRCV},
		{nil, nil, CHANEND},
	};

	ARGBEGIN{
	default:
		usage();
	}ARGEND
	if(argc > 1)
		usage();

	quotefmtinstall();
	if(initdraw(nil, nil, "dist") < 0)
		sysfatal("initdraw: %r");
	mctl = initmouse(nil, screen);
	if(mctl == nil)
		sysfatal("initmouse: %r");
	kctl = initkeyboard(nil);
	if(kctl == nil)
		sysfatal("initkeyboard: %r");
	jobs = chancreate(sizeof(Job*), 64);
	done = chancreate(sizeof(Job*), 0);
	threadnotify(onnote, 1);
	proccreate(runner, nil, Stack);
	wake = chancreate(sizeof(ulong), 1);
	ticks = chancreate(sizeof(ulong), 0);
	proccreate(ticker, nil, Stack);

	readdescriptions();
	readinstalled();
	lookinbin();
	/* only now, so that none changes its place later */
	qsort(progs, nprog, sizeof progs[0], progcmp);
	dark = isdark();
	readfaces();
	if(argc == 1){
		current = findprog(argv[0]);
		picked = current != nil;
	}
	choose();
	ask(nil, 0);
	layout();
	redraw();

	a[0].c = mctl->c;
	a[1].c = mctl->resizec;
	a[2].c = kctl->c;
	a[3].c = done;
	a[4].c = ticks;
	for(;;){
		switch(alt(a)){
		case 0:
			mctl->Mouse = m;
			lookagain(m.msec);
			domouse();
			break;
		case 1:
			if(getwindow(display, Refnone) < 0)
				sysfatal("getwindow: %r");
			if(isdark() != dark){
				dark = !dark;
				readfaces();
			}
			stopvideo();
			layout();
			redraw();
			break;
		case 2:
			type(k);
			break;
		case 3:
			finish(j);
			break;
		case 4:
			tick();
			break;
		}
	}
}
