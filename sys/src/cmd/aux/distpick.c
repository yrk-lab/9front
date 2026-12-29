/*
 * The window of dist(1): programs from outside as a wall of faces.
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
	Detaillines	= 11,
	Overscale	= 3,		/* of the icon behind itself, against the box */
	Dblms	= 500,		/* between the clicks of a double click */
	Stack	= 32*1024,
};

/* one program */
struct Prog
{
	char	*name;
	char	*title;		/* what people call it, if not name */
	char	*about;
	char	*licence;
	char	*release;	/* in the index */
	char	*from;		/* where its source is */
	char	*home;		/* its home page */
	char	*bugs;		/* where to report them, a page or a mail address */
	int	build;		/* source only */
	int	soon;		/* cannot be had yet */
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
};

/* the details are parts one below the other, each in its own type */
enum
{
	Title,
	About,
	Facts,		/* the values, right of their names */
	Said,		/* by commands; this part scrolls */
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
	char	*argv[3];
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
	[Home]		"home",		nil,	nil,
	[Bugs]		"bugs",		nil,	nil,
};

char *edits[] = {
	"snarf",
	"plumb",
	"look",
	nil
};
Menu editmenu = { edits };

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
char	search[Nsearch];
char	*message;		/* what ls had to complain of */
int	loading;

Mousectl	*mctl;
Keyboardctl	*kctl;
Channel	*jobs;			/* Job*, to the runner */
Channel	*done;			/* Job*, from it */

Image	*facecol[Ncolour];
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

Frame	query;			/* what is typed */
Part	parts[Nparts];
Part	*selected;		/* has the selection */
char	*said;			/* the text of the last part */
char	*origin;		/* the first line of it shown */
Font	*titlefont;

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
	p->licence = estrdup("");
	p->release = estrdup("");
	p->from = estrdup("");
	p->home = estrdup("");
	p->bugs = estrdup("");
	p->here = estrdup("");
	p->state = estrdup("");
	p->said = estrdup("");
	progs = realloc(progs, (nprog+1)*sizeof progs[0]);
	if(progs == nil)
		sysfatal("realloc: %r");
	progs[nprog++] = p;
	return p;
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
			else if(strcmp(f[0], "bugs") == 0)
				setstr(&p->bugs, f[1]);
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
newer(Prog *p)
{
	return strcmp(p->state, "newer") == 0;
}

/* installed ones first, of those the ones with a newer release, then by name; those to come last */
int
progcmp(void *a, void *b)
{
	Prog *p, *q;

	p = *(Prog**)a;
	q = *(Prog**)b;
	if(installed(p) != installed(q))
		return installed(q) - installed(p);
	if(newer(p) != newer(q))
		return newer(q) - newer(p);
	if(p->soon != q->soon)
		return p->soon - q->soon;
	return strcmp(p->name, q->name);
}

/* does it have every word of the search in its name or in what it is? */
int
matches(Prog *p)
{
	char buf[Nsearch], *f[16];
	int i, n;

	strecpy(buf, buf+sizeof buf, search);
	n = tokenize(buf, f, nelem(f));
	for(i = 0; i < n; i++)
		if(cistrstr(p->name, f[i]) == nil && cistrstr(p->title, f[i]) == nil && cistrstr(p->about, f[i]) == nil)
			return 0;
	return 1;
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
	qsort(progs, nprog, sizeof progs[0], progcmp);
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
	rfork(RFFDG);
	close(0);
	open("/dev/null", OREAD);
	dup(e->out, 1);
	dup(e->out, 2);
	close(e->out);
	close(e->in);
	procexec(e->pid, e->argv[0], e->argv);
	threadexits("exec");
}

/* what dist/cmd prints */
char*
capture(char *cmd, char *name)
{
	char *s, *path;
	Exec e;
	int p[2], n, len;

	if(pipe(p) < 0)
		return smprint("pipe: %r\n");
	path = smprint("/bin/dist/%s", cmd);
	e.in = p[0];
	e.out = p[1];
	e.argv[0] = path;
	e.argv[1] = name;
	e.argv[2] = nil;
	e.pid = chancreate(sizeof(ulong), 0);
	proccreate(execproc, &e, Stack);
	recvul(e.pid);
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
	free(path);
	return s;
}

void
runner(void*)
{
	Job *j;

	threadsetname("runner");
	for(;;){
		j = recvp(jobs);
		if(j->p == nil)
			j->text = capture("ls", nil);
		else
			j->text = capture(j->verb, j->p->name);
		sendp(done, j);
	}
}

void
ask(Prog *p, int verb)
{
	Job *j;

	j = emalloc(sizeof *j);
	j->p = p;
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

/*
 * Run it in a new window.  A program that draws has the window
 * to itself, unless it fails: then there is a shell under what
 * it said.  For any other there is a shell to type its arguments in.
 */
void
runprog(Prog *p)
{
	char all[1024], *cmd, *home;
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
	if(isgraphical(cmd))
		fprint(fd, "new -cd %s echo -n %s >/dev/label; %s || exec rc -i", home, cmd, cmd);
	else
		fprint(fd, "new -scroll -cd %s echo -n %s >/dev/label; echo %s: %q; exec rc -i",
			home, cmd, cmd, p->about);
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

/* what can be done with p now */
int
can(Prog *p, int verb)
{
	char all[1024], *cmd;
	int may;

	may = p->doing == nil && !loading && access(Soft "/rc", AWRITE) == 0;
	switch(verb){
	case Run:
		if(!installed(p))
			return 0;
		cmd = commands(p, all, sizeof all);
		free(cmd);
		return cmd != nil;
	case Pull:
	case Build:
		if(!may || p->soon || p->build != (verb == Build))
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

/* put text in a part whose top left is x, y and say where it ends */
int
showpart(Part *a, int x, int y, Font *f, Image *col, char *text)
{
	Rectangle r;
	Image *cols[NCOL];

	cols[BACK] = colour(DBack);
	cols[HIGH] = colour(DSelect);
	cols[BORD] = colour(DBorder);
	cols[TEXT] = col;
	cols[HTEXT] = colour(DText);
	/* a frame starts its text a margin further right */
	r = Rect(x - frmargin(f), y, detailr.max.x, detailr.max.y - pad);
	if(Dy(r) < f->height)
		r.max.y = y;
	frclear(&a->f, 0);
	frinit(&a->f, r, f, screen, cols);
	free(a->text);
	a->text = runesmprint("%s", text);
	if(a->text == nil)
		sysfatal("runesmprint: %r");
	if(Dy(r) > 0 && text[0] != 0)
		frinsert(&a->f, a->text, a->text+runestrlen(a->text), 0);
	frtick(&a->f, frptofchar(&a->f, a->f.p0), 0);
	if(text[0] == 0)
		return y;
	return y + a->f.nlines*f->height;
}

/* the last part has what the others leave */
void
showsaid(void)
{
	Rectangle r;

	r = parts[Said].f.entire;
	r.max.y = detailr.max.y;
	draw(screen, r, colour(DBack), nil, ZP);
	showpart(&parts[Said], detailx(), r.min.y, font, colour(DText), origin);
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
	if(pt->y + font->height <= detailr.max.y - pad)
		string(screen, *pt, colour(DTextdim), ZP, font, name);
	if(f->nfmt > 0)
		fmtprint(f, "\n");
	pt->y += font->height;
}

/* the facts below y; the commands are last since they may take several lines */
int
showfacts(Prog *p, int y)
{
	Fmt f;
	Point pt;
	char all[1024], *best, *values;

	fmtstrinit(&f);
	pt = Pt(detailx(), y);
	fact(&f, "version", &pt);
	version(&f, p);
	fact(&f, "licence", &pt);
	fmtprint(&f, "%s", p->licence);
	if(p->from[0] != 0){
		fact(&f, "from", &pt);
		fromwhere(&f, p);
	}
	best = commands(p, all, sizeof all);
	if(best != nil && strcmp(all+1, p->name) != 0){
		fact(&f, "commands", &pt);
		fmtprint(&f, "%s", all+1);
	}
	free(best);
	values = fmtstrflush(&f);
	if(values == nil)
		sysfatal("fmtstrflush: %r");
	y = showpart(&parts[Facts], pt.x + stringwidth(font, "commands") + 4*pad, y, font, colour(DText), values);
	free(values);
	return y;
}

void
setsaid(void)
{
	Fmt f;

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
	free(said);
	said = fmtstrflush(&f);
	if(said == nil)
		sysfatal("fmtstrflush: %r");
	origin = said;
}

void
showdetail(void)
{
	Rectangle r;
	Prog *p;
	int i, x, y;

	r = detailr;
	r.min.x = picturer.max.x;
	draw(screen, r, colour(DBack), nil, ZP);
	x = detailx();
	y = detailr.min.y + 2*pad;
	p = current;
	if(p == nil){
		for(i = 0; i < Said; i++)
			showpart(&parts[i], x, y, font, colour(DText), "");
	}else{
		y = showpart(&parts[Title], x, y, titlefont, colour(DText), p->title[0] != 0? p->title: p->name);
		y = showpart(&parts[About], x, y, font, colour(DTextdim), p->about);
		y = showfacts(p, y + 2*pad) + 2*pad;
	}
	setsaid();
	showpart(&parts[Said], x, y, font, colour(DText), origin);
	selected = &parts[Said];
}

void
scrolldetail(int lines)
{
	Part *a;
	char *s;

	a = &parts[Said];
	s = origin;
	for(; lines > 0 && a->f.nchars < runestrlen(a->text) && strchr(s, '\n') != nil; lines--)
		s = strchr(s, '\n') + 1;
	for(; lines < 0 && s > said; lines++){
		s--;
		while(s > said && s[-1] != '\n')
			s--;
	}
	if(s == origin)
		return;
	origin = s;
	showsaid();
	flushimage(display, 1);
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
selectword(void)
{
	Rune *s;
	Frame *f;
	ulong p0, p1;

	s = selected->text;
	f = &selected->f;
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

/* the mask of the outline, a little smaller than a program's place on the wall */
void
makering(void)
{
	Image *hole;
	int dx, dy;

	dx = cellw - pad;
	dy = cellh - pad;
	freeimage(ring);
	ring = roundmask(dx, dy, ringrad);
	hole = roundmask(dx-2*ringwid, dy-2*ringwid, ringrad-ringwid);
	draw(ring, insetrect(ring->r, ringwid), display->black, hole, ZP);
	freeimage(hole);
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

void
layout(void)
{
	Rectangle r;
	int i, w, lineht;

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
	/* 16 by 10, and no more than half of the width */
	picturer = insetrect(detailr, pad);
	picturer.min.y++;
	w = Dy(picturer)*16/10;
	if(w > Dx(detailr)/2)
		w = Dx(detailr)/2;
	if(w < 2*facesize)
		w = 0;
	picturer.max.x = picturer.min.x + w;
	picturer.max.y = picturer.min.y + w*10/16;
	freeimage(picture);
	picture = nil;

	scrollr = r;
	scrollr.min.y = barr.max.y;
	scrollr.max.y = detailr.min.y;
	scrollr.max.x = r.min.x + Scrollwid;
	wallr = scrollr;
	wallr.min.x = scrollr.max.x;
	wallr.max.x = r.max.x;

	cellw = 12*stringwidth(font, "0") + 2*pad;
	if(cellw < facesize + 2*pad)
		cellw = facesize + 2*pad;
	cellh = facesize + 2*font->height + 5*pad;
	ncol = Dx(wallr)/cellw;
	if(ncol < 1)
		ncol = 1;
	makering();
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
	if(w > Dx(r))
		w = Dx(r);
	replclipr(dst, 0, r);
	string(dst, Pt(r.min.x + (Dx(r)-w)/2, y), col, ZP, f, s);
	replclipr(dst, 0, dst->r);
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
	double at, near, weight, sum, v[4];
	int x, y, i, j, c;
	uchar *p;

	near = blur;
	if(sw > dw)
		near = blur*sw/dw;
	for(x = 0; x < dw; x++){
		at = (x+0.5)*sw/dw - 0.5;
		for(y = 0; y < sh; y++){
			memset(v, 0, sizeof v);
			sum = 0;
			for(i = ceil(at-near); i <= at+near; i++){
				weight = near - fabs(i-at);
				j = i;
				if(j < 0)
					j = 0;
				if(j >= sw)
					j = sw-1;
				p = src + 4*(y*sw + j);
				for(c = 0; c < 4; c++)
					v[c] += weight*p[c];
				sum += weight;
			}
			for(c = 0; c < 4; c++)
				*dst++ = v[c]/sum + 0.5;
		}
	}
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

void
drawpicture(void)
{
	Rectangle r;
	Image *i;
	Point p;

	r = detailr;
	r.max.x = picturer.max.x;
	draw(screen, r, colour(DBack), nil, ZP);
	if(current == nil || Dx(picturer) == 0)
		return;

	if(picture == nil || pictured != current){
		freeimage(picture);
		pictured = current;
		i = readpicture(current->name, "picture");
		if(i != nil)
			picture = fitted(i, Dx(picturer), Dy(picturer));
		else
			picture = iconpicture(current, Dx(picturer), Dy(picturer));
		freeimage(i);
	}
	if(picture == nil)
		return;
	p = Pt((Dx(picturer)-Dx(picture->r))/2, (Dy(picturer)-Dy(picture->r))/2);
	draw(screen, rectaddpt(picture->r, addpt(picturer.min, p)), picture, nil, ZP);
}

void
drawprog(Prog *p)
{
	Rectangle r;
	char *word;
	Image *col;
	int y;

	draw(screen, p->r, colour(DBack), nil, ZP);
	if(p == current)
		draw(screen, insetrect(p->r, pad/2), colour(DFocus), ring, ZP);
	r.min.x = p->r.min.x + (Dx(p->r)-facesize)/2;
	r.min.y = p->r.min.y + 2*pad;
	r.max = addpt(r.min, Pt(facesize, facesize));
	drawface(screen, p, r, p->soon? faded: nil);
	y = r.max.y + pad;
	centre(screen, p->r, y, font, colour(DText), p->name);

	word = p->state;
	col = colour(DTextdim);
	if(p->doing != nil){
		word = p->doing;
		col = colour(DText);
	}else if(!installed(p) && p->soon)
		word = "soon";
	else if(!installed(p) && p->build)
		word = "source";
	centre(screen, p->r, y+font->height, font, col, word);
}

void
drawwall(void)
{
	Rectangle t;
	Prog *p;
	int i, n, row, nrow, vis;

	vis = wallrows();
	nrow = (nshown+ncol-1)/ncol;
	if(off > nrow-vis)
		off = nrow-vis;
	if(off < 0)
		off = 0;

	draw(screen, wallr, colour(DBack), nil, ZP);
	n = 0;
	for(i = 0; i < nprog; i++){
		p = progs[i];
		p->r = Rect(0, 0, 0, 0);
		if(!p->shown)
			continue;
		row = n/ncol - off;
		if(row >= 0 && row < vis){
			p->r.min = addpt(wallr.min, Pt(n%ncol*cellw, row*cellh));
			p->r.max = addpt(p->r.min, Pt(cellw, cellh));
			drawprog(p);
		}
		n++;
	}

	t = scrollr;
	if(nrow > vis){
		t.min.y = scrollr.min.y + Dy(scrollr)*off/nrow;
		t.max.y = scrollr.min.y + Dy(scrollr)*(off+vis)/nrow;
	}
	drawscroll(screen, scrollr, t, colour(DBack), Lit);
}

/* what is typed, in a frame for its tick */
void
drawquery(Rectangle r)
{
	Image *cols[NCOL];
	Rune *s;

	cols[BACK] = colour(DBackalt);
	cols[HIGH] = colour(DSelect);
	cols[BORD] = colour(DBorder);
	cols[TEXT] = colour(DText);
	cols[HTEXT] = colour(DText);
	frclear(&query, 0);
	frinit(&query, r, font, screen, cols);
	s = runesmprint("%s", search);
	if(s == nil)
		sysfatal("runesmprint: %r");
	frinsert(&query, s, s+runestrlen(s), 0);
	free(s);
	if(search[0] == 0)
		string(screen, addpt(query.r.min, Pt(pad, 0)), colour(DTextdim), ZP, font, "type to search");
	frtick(&query, frptofchar(&query, query.p0), 0);
	query.p0 = query.nchars;
	query.p1 = query.p0;
	frtick(&query, frptofchar(&query, query.p0), 1);
}

void
drawbar(void)
{
	Rectangle r;
	Point p;

	draw(screen, barr, colour(DBackalt), nil, ZP);
	p = Pt(barr.max.x - pad, barr.min.y + pad);
	if(loading){
		p.x -= stringwidth(font, "looking");
		string(screen, p, colour(DTextdim), ZP, font, "looking");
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
	drawpicture();
	showdetail();
	draw(screen, Rect(detailr.min.x, detailr.min.y, detailr.max.x, detailr.min.y+1),
		colour(DBorder), nil, ZP);
	flushimage(display, 1);
}

/*
 * mouse and keys
 */

Prog*
progat(Point p)
{
	int i;

	for(i = 0; i < nprog; i++)
		if(progs[i]->shown && ptinrect(p, progs[i]->r))
			return progs[i];
	return nil;
}

void
progmenu(void)
{
	char *words[Nverb+1];
	int which[Nverb];
	Menu m;
	int i, n;

	n = 0;
	for(i = 0; i < Nverb; i++)
		if(can(current, i)){
			words[n] = verbs[i].word;
			which[n++] = i;
		}
	words[n] = nil;
	memset(&m, 0, sizeof m);
	m.item = words;
	i = menuhit(3, mctl, &m, nil);
	if(i >= 0)
		act(current, which[i]);
}

void
look(char *s)
{
	char *e;

	for(e = s; *e != 0; e++)
		if(*e == '\n' || *e == '\t')
			*e = ' ';
	strecpy(search, search+sizeof search, s);
	choose();
}

void
textmenu(void)
{
	char *s;
	int fd;

	if(selected->f.p0 == selected->f.p1)
		return;
	s = selection();
	switch(menuhit(2, mctl, &editmenu, nil)){
	case 0:
		fd = open("/dev/snarf", OWRITE|OTRUNC);
		if(fd >= 0){
			write(fd, s, strlen(s));
			close(fd);
		}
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
		selectword();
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
		if(b == 2)
			textmenu();
		else if(ptinrect(mctl->xy, scrollr))
			clickscroll();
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

/* make the program n places further on the current one, and show it */
void
move(int n)
{
	int i, at, want;

	at = 0;
	for(i = 0; i < nprog && progs[i] != current; i++)
		at += progs[i]->shown;
	want = at + n;
	if(want < 0 || want >= nshown)
		return;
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
}

void
type(Rune k)
{
	int n;

	n = strlen(search);
	switch(k){
	case Kdel:
		threadexitsall(nil);
	case '\n':
		if(current != nil && can(current, Run))
			act(current, Run);
		break;
	case Kesc:
	case Knack:
		search[0] = 0;
		break;
	case Kbs:
		while(n > 0 && (search[n-1]&0xC0) == 0x80)
			n--;
		if(n > 0)
			n--;
		search[n] = 0;
		break;
	case Kleft:
		move(-1);
		break;
	case Kright:
		move(1);
		break;
	case Kup:
		move(-ncol);
		break;
	case Kdown:
		move(ncol);
		break;
	case Kpgup:
		off -= wallrows();
		break;
	case Kpgdown:
		off += wallrows();
		break;
	default:
		if(k >= ' ' && (k&~0xFFF) != KF && n < Nsearch-UTFmax)
			snprint(search+n, Nsearch-n, "%C", k);
		break;
	}
	choose();
	redraw();
}

void
finish(Job *j)
{
	if(j->p == nil){
		loading--;
		takestates(j->text);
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
	proccreate(runner, nil, Stack);

	readdescriptions();
	dark = isdark();
	readfaces();
	qsort(progs, nprog, sizeof progs[0], progcmp);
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
	for(;;){
		switch(alt(a)){
		case 0:
			mctl->Mouse = m;
			domouse();
			break;
		case 1:
			if(getwindow(display, Refnone) < 0)
				sysfatal("getwindow: %r");
			if(isdark() != dark){
				dark = !dark;
				readfaces();
			}
			layout();
			redraw();
			break;
		case 2:
			type(k);
			break;
		case 3:
			finish(j);
			break;
		}
	}
}
