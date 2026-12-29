/*
 * top: which programs are using the machine now.
 * A row is a note group; see top(1).
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <cursor.h>
#include <event.h>
#include <keyboard.h>

typedef struct Source	Source;
typedef struct Hist	Hist;
typedef struct Proc	Proc;
typedef struct Row	Row;
typedef struct Line	Line;
typedef struct Item	Item;
typedef struct Pos	Pos;

enum
{
	Nhist	= 60,		/* samples in a strip */
	Holdms	= 5000,		/* rows stay put this long after the mouse moved */
	Dblms	= 500,		/* between the clicks of a double click */
	Reportlen	= 2048,
	Scrollwid	= 12,
	Pad	= 4,
};

/* what the reader of /proc knows of a process */
struct Source
{
	int	pid;
	int	ppid;
	int	note;
	int	fd;		/* its status file */
	int	age;		/* samples */
	int	seen;		/* in this sample */
	char	name[28];
	char	*args;
};

/* cpu in the last samples, the newest last */
struct Hist
{
	int	cpu[Nhist];
	int	sum;
};

struct Proc
{
	int	pid;
	int	ppid;
	int	note;		/* its note group */
	int	seen;		/* in this sample */
	int	gone;
	int	user;		/* has had memory, so not the kernel's */
	char	name[28];
	char	state[28];
	char	*cmd;
	ulong	own;		/* ms of its own */
	ulong	kids;		/* ms of the children it waited for */
	long	used;		/* ms of its own in the last interval */
	long	reaped;		/* ms of children that came and went in it */
	int	cpu;		/* percent */
	Hist	hist;
	ulong	size;		/* K */
	Row	*row;
};

struct Row
{
	int	note;		/* note group, 0 for the kernel's processes */
	int	broken;		/* pid of the broken process it is for */
	int	open;
	Proc	*first;		/* the process it is named after */
	int	nproc;		/* 0 when they are all gone */
	long	used;
	int	cpu;
	Hist	hist;
	ulong	size;
};

struct Line
{
	Row	*row;
	Proc	*proc;		/* or nil, for the row itself */
};

/* a string on the screen, for selecting */
struct Item
{
	Rectangle	r;
	char	*s;
};

/* a place in the text: byte n of items[i] */
struct Pos
{
	int	i;
	int	n;
};

enum
{
	Bycpu,
	Bysize,
	Byname,
	Bycount,
};

enum
{
	Interrupt,
	Kill,
	Slay,
	Files,
	Acid,
	Exit,
};

char *verbs[] = {
	[Interrupt]	"interrupt",
	[Kill]		"kill",
	[Slay]		"slay",
	[Files]		"files",
	[Acid]		"acid",
	[Exit]		"exit",
	nil
};
Menu menu = { verbs };

char *edits[] = {
	"snarf",
	nil
};
Menu editmenu = { edits };

Cursor sight = {
	{-7, -7},
	{0x1F, 0xF8, 0x3F, 0xFC, 0x7F, 0xFE, 0xFB, 0xDF,
	 0xF3, 0xCF, 0xE3, 0xC7, 0xFF, 0xFF, 0xFF, 0xFF,
	 0xFF, 0xFF, 0xFF, 0xFF, 0xE3, 0xC7, 0xF3, 0xCF,
	 0x7B, 0xDF, 0x7F, 0xFE, 0x3F, 0xFC, 0x1F, 0xF8, },
	{0x00, 0x00, 0x0F, 0xF0, 0x31, 0x8C, 0x21, 0x84,
	 0x41, 0x82, 0x41, 0x82, 0x41, 0x82, 0x7F, 0xFE,
	 0x7F, 0xFE, 0x41, 0x82, 0x41, 0x82, 0x41, 0x82,
	 0x21, 0x84, 0x31, 0x8C, 0x0F, 0xF0, 0x00, 0x00, }
};

char	**reports;		/* the next sample, as it comes in */
int	nreport;
Proc	**procs;
int	nproc;
Row	**rows;
int	nrow;
Line	*lines;
int	nline;
Item	*items;
int	nitem;

int	sleeptime = 1000;
vlong	sampled;		/* when, in ns */
int	nsample;
int	nmissed;		/* while text was selected */
vlong	moved;			/* the mouse, over the list */
Mouse	mouse;
int	order = Bycpu;
int	verb = -1;		/* waiting to be pointed at a line */
int	off;			/* first line shown */
int	selected;		/* text, from sel0 to sel1; all is still meanwhile */
Pos	sel0;
Pos	sel1;
char	filter[64];
char	message[ERRMAX+32];

Image	*back;			/* drawn here, then shown at once */
Rectangle	headr;
Rectangle	scrollr;
Rectangle	listr;
int	lineht;
int	stripw;			/* of a sample in the strip */
int	cpux;			/* right edges of these three */
int	sizex;
int	countx;
int	stripx;			/* left edges of these two */
int	namex;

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

void*
erealloc(void *v, ulong n)
{
	v = realloc(v, n);
	if(v == nil)
		sysfatal("realloc: %r");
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

/*
 * reading /proc
 */

int
readproc(int pid, char *file, char *buf, int nbuf)
{
	char name[64];
	int fd, n;

	snprint(name, sizeof name, "/proc/%d/%s", pid, file);
	fd = open(name, OREAD);
	if(fd < 0)
		return -1;
	n = read(fd, buf, nbuf-1);
	close(fd);
	if(n < 0)
		return -1;
	buf[n] = 0;
	return n;
}

Source*
newsource(int pid)
{
	char buf[64];
	Source *p;

	p = emalloc(sizeof *p);
	p->pid = pid;
	if(readproc(pid, "ppid", buf, sizeof buf) > 0)
		p->ppid = atoi(buf);
	snprint(buf, sizeof buf, "/proc/%d/status", pid);
	p->fd = open(buf, OREAD);
	p->args = estrdup("");
	return p;
}

void
readargs(Source *p)
{
	char buf[1024], *s;

	if(readproc(p->pid, "args", buf, sizeof buf) <= 0)
		strecpy(buf, buf+sizeof buf, p->name);
	for(s = buf; *s != 0; s++)
		if(*s == '\n' || *s == '\t')
			*s = ' ';
	free(p->args);
	p->args = estrdup(buf);

	if(readproc(p->pid, "noteid", buf, sizeof buf) > 0)
		p->note = atoi(buf);
	if(p->note == 0)
		p->note = p->pid;	/* gone, or not for us to see */
}

/*
 * Report on p, one field to a line, as report() takes them.
 * Status has its fields in proc(3).  It is kept open: when
 * /proc is another machine's, a sample then costs one trip
 * there for each process.
 */
int
readstatus(Source *p, int out)
{
	char buf[512], msg[Reportlen], *f[16];
	ulong own, kids;
	int n;

	n = pread(p->fd, buf, sizeof buf-1, 0);
	if(n <= 0)
		return -1;
	buf[n] = 0;
	if(tokenize(buf, f, nelem(f)) < 12)
		return -1;

	/* a new process execs, or names itself, a moment later */
	if(p->age < 2 || strcmp(p->name, f[0]) != 0){
		strecpy(p->name, p->name+sizeof p->name, f[0]);
		readargs(p);
		p->age++;
	}

	own = strtoul(f[3], nil, 10) + strtoul(f[4], nil, 10);
	kids = strtoul(f[6], nil, 10) + strtoul(f[7], nil, 10);
	n = snprint(msg, sizeof msg, "%d\n%d\n%d\n%lud\n%lud\n%s\n%s\n%s\n%s",
		p->pid, p->ppid, p->note, own, kids, f[9], f[2], p->name, p->args);
	if(write(out, msg, n) != n)
		exits(nil);
	return 0;
}

/*
 * The reader is a process of its own, so that the window stays
 * quick when /proc is slow.  After the reports of a sample comes
 * its time, or else what went wrong.
 */
void
reader(int out)
{
	Source **src, *p;
	Dir *d;
	vlong start;
	long ms;
	int fd, i, j, n, nsrc, pid, first;

	src = nil;
	nsrc = 0;
	for(first = 1;; first = 0){
		start = nsec();
		fd = open("/proc", OREAD);
		n = -1;
		if(fd >= 0){
			n = dirreadall(fd, &d);
			close(fd);
		}
		if(n < 0){
			fprint(out, "!can't read /proc: %r");
			exits("proc");
		}

		for(i = 0; i < nsrc; i++)
			src[i]->seen = 0;
		for(i = 0; i < n; i++){
			pid = atoi(d[i].name);
			if(pid == 0)
				continue;
			for(j = 0; j < nsrc; j++)
				if(src[j]->pid == pid)
					break;
			if(j == nsrc){
				src = erealloc(src, (nsrc+1)*sizeof src[0]);
				src[nsrc++] = newsource(pid);
				if(first)
					src[j]->age = 1;	/* it isn't new */
			}
			if(readstatus(src[j], out) == 0)
				src[j]->seen = 1;
		}
		free(d);
		fprint(out, "@%lld", nsec());

		n = 0;
		for(i = 0; i < nsrc; i++){
			p = src[i];
			if(p->seen){
				src[n++] = p;
				continue;
			}
			close(p->fd);
			free(p->args);
			free(p);
		}
		nsrc = n;

		ms = sleeptime - (nsec()-start)/1000000;
		if(ms < 0)
			ms = 0;
		sleep(ms);
	}
}

/* start the reader, and return the file its reports come from */
int
startreader(void)
{
	int p[2];

	if(pipe(p) < 0)
		sysfatal("pipe: %r");
	switch(rfork(RFPROC|RFFDG|RFNOWAIT)){
	case -1:
		sysfatal("rfork: %r");
	case 0:
		close(p[0]);
		close(2);
		open("/dev/null", OWRITE);	/* for the kernel's warning of many files */
		reader(p[1]);
	}
	close(p[1]);
	return p[0];
}

/*
 * taking in a sample
 */

Proc*
findproc(int pid)
{
	int i;

	for(i = 0; i < nproc; i++)
		if(procs[i]->pid == pid && !procs[i]->gone)
			return procs[i];
	return nil;
}

Proc*
addproc(int pid)
{
	Proc *p;

	p = emalloc(sizeof *p);
	p->pid = pid;
	p->cmd = estrdup("");
	procs = erealloc(procs, (nproc+1)*sizeof procs[0]);
	procs[nproc++] = p;
	return p;
}

void
report(char *s)
{
	char *f[9];
	Proc *p;
	ulong own, kids;
	int pid;

	if(getfields(s, f, nelem(f), 0, "\n") != nelem(f))
		return;
	pid = atoi(f[0]);
	p = findproc(pid);
	if(p == nil)
		p = addproc(pid);
	p->seen = 1;
	p->ppid = atoi(f[1]);
	p->note = atoi(f[2]);

	own = strtoul(f[3], nil, 10);
	kids = strtoul(f[4], nil, 10);
	p->used = own - p->own;
	p->reaped = kids - p->kids;
	p->own = own;
	p->kids = kids;

	p->size = strtoul(f[5], nil, 10);
	if(p->size > 0)
		p->user = 1;
	strecpy(p->state, p->state+sizeof p->state, f[6]);
	strecpy(p->name, p->name+sizeof p->name, f[7]);
	if(strcmp(p->cmd, f[8]) != 0){
		free(p->cmd);
		p->cmd = estrdup(f[8]);
	}
}

/*
 * A process that exits leaves its time with its parent, as
 * children's time.  What was shown of it already is taken off
 * there; the rest is what it did since the last sample.  If the
 * parent is gone as well, the time went on to its parent.
 */
void
chargeparent(Proc *p)
{
	Proc *q;
	int i;

	q = findproc(p->ppid);
	while(q != nil && !q->seen)
		q = findproc(q->ppid);
	if(q == nil)
		return;
	q->reaped -= p->own + p->kids;

	/* its strip too, so those left add up to the row's */
	if(q->row != p->row)
		return;
	for(i = 0; i < Nhist; i++)
		q->hist.cpu[i] += p->hist.cpu[i];
	q->hist.sum += p->hist.sum;
}

void
takereports(void)
{
	Proc *p;
	int i;

	for(i = 0; i < nproc; i++)
		procs[i]->seen = 0;
	for(i = 0; i < nreport; i++)
		report(reports[i]);

	for(i = 0; i < nproc; i++)
		if(!procs[i]->seen && !procs[i]->gone)
			chargeparent(procs[i]);
	for(i = 0; i < nproc; i++){
		p = procs[i];
		if(p->seen)
			continue;
		p->gone = 1;
		p->cpu = 0;
	}
}

/*
 * rows
 */

/* an rc that takes commands from its window, not from a script */
int
isshell(Proc *p)
{
	char buf[128], *f[16];
	int i, n;

	if(strcmp(p->name, "rc") != 0)
		return 0;
	strecpy(buf, buf+sizeof buf, p->cmd);
	n = tokenize(buf, f, nelem(f));
	for(i = 1; i < n; i++)
		if(f[i][0] != '-' || strchr(f[i], 'c') != nil)
			return 0;
	return 1;
}

/* is p, rather than q, what a row is named after? */
int
leads(Proc *p, Proc *q)
{
	if(q == nil)
		return 1;
	if(isshell(p) != isshell(q))
		return isshell(q);
	return p->pid < q->pid;
}

Row*
findrow(int note, int broken)
{
	Row *r;
	int i;

	for(i = 0; i < nrow; i++)
		if(rows[i]->note == note && rows[i]->broken == broken)
			return rows[i];
	r = emalloc(sizeof *r);
	r->note = note;
	r->broken = broken;
	rows = erealloc(rows, (nrow+1)*sizeof rows[0]);
	rows[nrow++] = r;
	return r;
}

Row*
procrow(Proc *p)
{
	if(!p->user)
		return findrow(0, 0);
	if(strcmp(p->state, "Broken") == 0)
		return findrow(0, p->pid);
	return findrow(p->note, 0);
}

void
addtorow(Row *r, Proc *p)
{
	if(r->nproc == 0)
		r->first = nil;
	if(leads(p, r->first))
		r->first = p;
	r->nproc++;
	r->used += p->used;
	if(p->size > r->size)
		r->size = p->size;
}

int
percent(long used, long ms)
{
	return (used*100 + ms/2) / ms;
}

/* one sample, and one for each missed */
void
remember(Hist *h, int cpu)
{
	int i;

	for(i = 0; i <= nmissed; i++){
		h->sum += cpu - h->cpu[0];
		memmove(h->cpu, h->cpu+1, sizeof h->cpu - sizeof h->cpu[0]);
		h->cpu[Nhist-1] = cpu;
	}
}

void
sample(vlong now)
{
	Proc *p;
	Row *r;
	long ms;
	int i;

	ms = (now - sampled) / 1000000;
	if(ms <= 0)
		ms = 1;
	sampled = now;
	takereports();

	for(i = 0; i < nrow; i++){
		r = rows[i];
		r->nproc = 0;
		r->used = 0;
		r->size = 0;
	}
	for(i = 0; i < nproc; i++){
		p = procs[i];
		if(p->gone)
			continue;
		if(p->reaped > 0)
			p->used += p->reaped;
		if(nsample == 0)
			p->used = 0;
		p->cpu = percent(p->used, ms);
		remember(&p->hist, p->cpu);
		p->row = procrow(p);
		addtorow(p->row, p);
	}
	for(i = 0; i < nrow; i++){
		r = rows[i];
		r->cpu = percent(r->used, ms);
		remember(&r->hist, r->cpu);
	}
	nmissed = 0;
	nsample++;
}

int
sizecmp(ulong a, ulong b)
{
	if(a == b)
		return 0;
	return a > b? -1: 1;
}

char*
rowname(Row *r)
{
	if(r->note == 0 && r->broken == 0)
		return "kernel";
	return r->first->cmd;
}

int
rowcmp(void *va, void *vb)
{
	Row *a, *b;
	int c;

	a = *(Row**)va;
	b = *(Row**)vb;
	if((a->broken != 0) != (b->broken != 0))
		return a->broken? -1: 1;

	c = 0;
	switch(order){
	case Bysize:
		c = sizecmp(a->size, b->size);
		break;
	case Byname:
		c = cistrcmp(rowname(a), rowname(b));
		break;
	case Bycount:
		c = b->nproc - a->nproc;
		break;
	}
	if(c == 0)
		c = b->cpu - a->cpu;
	if(c == 0)
		c = b->hist.sum - a->hist.sum;
	if(c == 0)
		c = sizecmp(a->size, b->size);
	if(c == 0)
		c = a->first->pid - b->first->pid;
	return c;
}

int
proccmp(void *va, void *vb)
{
	Proc *a, *b;
	int c;

	a = *(Proc**)va;
	b = *(Proc**)vb;
	c = 0;
	switch(order){
	case Bycpu:
		c = b->cpu - a->cpu;
		if(c == 0)
			c = b->hist.sum - a->hist.sum;
		break;
	case Bysize:
		c = sizecmp(a->size, b->size);
		break;
	case Byname:
		c = cistrcmp(a->cmd, b->cmd);
		break;
	}
	if(c == 0)
		c = a->pid - b->pid;
	return c;
}

/* forget what is gone and sort the rest */
void
arrange(void)
{
	int i, n;

	n = 0;
	for(i = 0; i < nrow; i++){
		if(rows[i]->nproc == 0)
			free(rows[i]);
		else
			rows[n++] = rows[i];
	}
	nrow = n;

	n = 0;
	for(i = 0; i < nproc; i++){
		if(procs[i]->gone){
			free(procs[i]->cmd);
			free(procs[i]);
		}else
			procs[n++] = procs[i];
	}
	nproc = n;

	qsort(rows, nrow, sizeof rows[0], rowcmp);
	qsort(procs, nproc, sizeof procs[0], proccmp);
}

/* rows don't move while one is being picked */
int
held(void)
{
	return verb >= 0 || nsec() - moved < Holdms*1000000LL;
}

int
matches(Row *r)
{
	int i;

	if(filter[0] == 0)
		return 1;
	if(r->note == 0 && r->broken == 0)
		return cistrstr("kernel", filter) != nil;
	for(i = 0; i < nproc; i++)
		if(procs[i]->row == r && cistrstr(procs[i]->cmd, filter) != nil)
			return 1;
	return 0;
}

void
addline(Row *r, Proc *p)
{
	lines = erealloc(lines, (nline+1)*sizeof lines[0]);
	lines[nline].row = r;
	lines[nline].proc = p;
	nline++;
}

void
mklines(void)
{
	Row *r;
	int i, j;

	nline = 0;
	for(i = 0; i < nrow; i++){
		r = rows[i];
		if(!matches(r))
			continue;
		addline(r, nil);
		if(!r->open)
			continue;
		for(j = 0; j < nproc; j++)
			if(procs[j]->row == r)
				addline(r, procs[j]);
	}
}

/*
 * drawing
 */

Image*
colour(int role)
{
	return display->theme[role];
}

void
layout(void)
{
	Rectangle r;
	int em;

	r = screen->r;
	em = stringwidth(font, "0");
	lineht = font->height + Pad;

	headr = r;
	headr.max.y = r.min.y + lineht + Pad;
	scrollr = r;
	scrollr.min.y = headr.max.y;
	scrollr.max.x = r.min.x + Scrollwid;
	listr = scrollr;
	listr.min.x = scrollr.max.x;
	listr.max.x = r.max.x;

	stripw = em/4;
	if(stripw < 1)
		stripw = 1;
	if(Dx(r) < 60*em)
		stripw = 0;		/* no room */
	cpux = listr.min.x + 5*em;
	stripx = cpux + 2*em;
	sizex = stripx + Nhist*stripw + 5*em;
	namex = sizex + 2*em;
	countx = listr.max.x - em;

	freeimage(back);
	back = allocimage(display, r, screen->chan, 0, DNofill);
	if(back == nil)
		sysfatal("allocimage: %r");
}

int
before(Pos a, Pos b)
{
	if(a.i != b.i)
		return a.i < b.i;
	return a.n < b.n;
}

/* the part of item i that is selected, as bytes *n0 to *n1 */
int
selpart(int i, int *n0, int *n1)
{
	Pos a, b;

	if(!selected)
		return 0;
	a = sel0;
	b = sel1;
	if(before(b, a)){
		a = sel1;
		b = sel0;
	}
	if(i < a.i || i > b.i)
		return 0;
	*n0 = 0;
	*n1 = strlen(items[i].s);
	if(i == a.i)
		*n0 = a.n;
	if(i == b.i)
		*n1 = b.n;
	return *n0 < *n1;
}

/* s from x, cut at maxx */
void
text(int x, int y, int maxx, Image *col, char *s)
{
	Item *it;
	Rectangle r;
	int n0, n1;

	r = Rect(x, y, x+stringwidth(font, s), y+font->height);
	if(r.max.x > maxx)
		r.max.x = maxx;
	replclipr(back, 0, r);
	if(y >= listr.min.y){
		items = erealloc(items, (nitem+1)*sizeof items[0]);
		it = &items[nitem++];
		it->r = r;
		it->s = estrdup(s);
		if(selpart(nitem-1, &n0, &n1)){
			r.min.x = x + stringnwidth(font, s, utfnlen(s, n0));
			r.max.x = x + stringnwidth(font, s, utfnlen(s, n1));
			draw(back, r, colour(DSelect), nil, ZP);
		}
	}
	string(back, Pt(x, y), col, ZP, font, s);
	replclipr(back, 0, back->r);
}

void
rtext(int x, int y, Image *col, char *s)
{
	text(x-stringwidth(font, s), y, x, col, s);
}

void
drawsize(int y, Image *col, ulong k)
{
	char buf[32];

	if(k < 1000)
		snprint(buf, sizeof buf, "%ludK", k);
	else if(k < 10*1024)
		snprint(buf, sizeof buf, "%.1fM", k/1024.);
	else if(k < 1000*1024)
		snprint(buf, sizeof buf, "%ludM", k/1024);
	else
		snprint(buf, sizeof buf, "%.1fG", k/(1024.*1024.));
	rtext(sizex, y, col, buf);
}

void
drawnum(int x, int y, Image *col, int n)
{
	char buf[32];

	snprint(buf, sizeof buf, "%d", n);
	rtext(x, y, col, buf);
}

/* the strip's top is one busy processor */
void
drawstrip(Hist *h, Image *line, int y)
{
	Rectangle bar, edge;
	Image *fill;
	int i, v, ht, top, last;

	fill = colour(DOutlinelo);
	ht = font->height - 2;
	y += font->height;
	last = y - 1;
	for(i = 0; i < Nhist; i++){
		v = h->cpu[i];
		if(v > 100)
			v = 100;
		top = y - 1 - v*ht/100;
		bar = Rect(stripx+i*stripw, top, stripx+(i+1)*stripw, y);
		draw(back, bar, fill, nil, ZP);
		edge = bar;
		edge.max.y = top+1;
		draw(back, edge, line, nil, ZP);

		/* up or down from the sample before */
		edge.max.x = edge.min.x+1;
		if(last < top)
			edge.min.y = last;
		else
			edge.max.y = last+1;
		draw(back, edge, line, nil, ZP);
		last = top;
	}
}

void
drawrow(Row *r, int y)
{
	Image *col, *line;

	col = colour(DText);
	line = colour(DOutlinehi);
	if(r->nproc == 0)
		col = colour(DTextdim);
	else if(r->broken)
		col = line = colour(DAlert);

	if(nsample > 1)
		drawnum(cpux, y, col, r->cpu);
	if(stripw > 0)
		drawstrip(&r->hist, line, y);
	drawsize(y, col, r->size);
	text(namex, y, countx-stringwidth(font, "000000000"), col, rowname(r));
	if(r->broken)
		rtext(countx, y, col, "Broken");
	else if(r->nproc > 0)
		drawnum(countx, y, col, r->nproc);
}

/* from left to right, as selecting needs them */
void
drawproc(Proc *p, int y)
{
	Image *col;
	char buf[32];
	int x;

	col = colour(DTextdim);
	if(!p->gone){
		if(nsample > 1)
			drawnum(cpux, y, col, p->cpu);
		drawsize(y, col, p->size);
	}
	if(stripw > 0)
		drawstrip(&p->hist, colour(DOutlinehi), y);
	x = namex + stringwidth(font, "0000000");
	snprint(buf, sizeof buf, "%d", p->pid);
	rtext(x, y, col, buf);
	x += stringwidth(font, "0");
	text(x, y, countx-stringwidth(font, "000000000"), col, p->cmd);
	if(p->gone)
		rtext(countx, y, col, "gone");
	else
		rtext(countx, y, col, p->state);
}

void
drawlabel(int by, int x, int y, char *s)
{
	Image *col;

	col = colour(DTextdim);
	if(order == by)
		col = colour(DText);
	rtext(x, y, col, s);
}

void
drawhead(void)
{
	Image *col;
	char buf[sizeof filter+sizeof message];
	int y;

	y = headr.min.y + Pad;
	drawlabel(Bycpu, cpux, y, "cpu");
	drawlabel(Bysize, sizex, y, "size");
	if(stripw > 0){
		snprint(buf, sizeof buf, "last %d s", Nhist*sleeptime/1000);
		if(sleeptime == 1000)
			strcpy(buf, "last minute");
		text(stripx, y, sizex, colour(DTextdim), buf);
	}

	col = colour(DTextdim);
	if(message[0] != 0){
		col = colour(DAlert);
		snprint(buf, sizeof buf, "%s", message);
	}else if(nsample == 0)
		snprint(buf, sizeof buf, "reading /proc");
	else if(verb >= 0)
		snprint(buf, sizeof buf, "%s which?", verbs[verb]);
	else if(selected)
		snprint(buf, sizeof buf, "still while text is selected");
	else if(filter[0] != 0)
		snprint(buf, sizeof buf, "program: %s", filter);
	else{
		if(order == Byname)
			col = colour(DText);
		snprint(buf, sizeof buf, "program");
		drawlabel(Bycount, countx, y, "processes");
	}
	text(namex, y, headr.max.x, col, buf);

	draw(back, Rect(headr.min.x, headr.max.y-1, headr.max.x, headr.max.y),
		colour(DBorder), nil, ZP);
}

int
visible(void)
{
	int n;

	n = Dy(listr)/lineht;
	if(n < 1)
		n = 1;
	return n;
}

void
drawbar(void)
{
	Rectangle t;

	t = scrollr;
	if(nline > visible()){
		t.min.y = scrollr.min.y + (vlong)Dy(scrollr)*off/nline;
		t.max.y = scrollr.min.y + (vlong)Dy(scrollr)*(off+visible())/nline;
	}
	drawscroll(back, scrollr, t, colour(DBack), Lit);
}

/* the line at p, or -1 */
int
lineat(Point p)
{
	int i;

	if(!ptinrect(p, listr))
		return -1;
	i = off + (p.y-listr.min.y)/lineht;
	if(i >= nline)
		return -1;
	return i;
}

void
redraw(void)
{
	Rectangle r;
	Line *l;
	int i, n, aim;

	mklines();
	n = visible();
	if(off > nline-n)
		off = nline-n;
	if(off < 0)
		off = 0;

	while(nitem > 0)
		free(items[--nitem].s);
	draw(back, back->r, colour(DBack), nil, ZP);
	aim = -1;
	if(verb >= 0)
		aim = lineat(mouse.xy);
	r = listr;
	for(i = off; i < nline && r.min.y < listr.max.y; i++){
		l = &lines[i];
		r.max.y = r.min.y + lineht;
		if(i == aim)
			draw(back, r, colour(DSelect), nil, ZP);
		else if(l->row->open)
			draw(back, r, colour(DBackalt), nil, ZP);
		if(l->proc != nil)
			drawproc(l->proc, r.min.y+Pad/2);
		else
			drawrow(l->row, r.min.y+Pad/2);
		r.min.y = r.max.y;
	}
	drawbar();
	drawhead();
	draw(screen, screen->r, back, nil, back->r.min);
	flushimage(display, 1);
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0)
		sysfatal("can't reattach to window: %r");
	selected = 0;
	layout();
	redraw();
}

/*
 * selecting text
 */

/* the byte of it nearest x */
int
byteat(Item *it, int x)
{
	Rune c;
	char *s;
	int w, n;

	x -= it->r.min.x;
	for(s = it->s; *s != 0; s += n){
		n = chartorune(&c, s);
		w = runestringnwidth(font, &c, 1);
		if(x < w/2)
			break;
		x -= w;
	}
	return s - it->s;
}

/* the place in the text nearest p */
Pos
posat(Point p)
{
	Item *it;
	Pos pos;
	int i;

	pos.i = 0;
	pos.n = 0;
	for(i = 0; i < nitem; i++){
		it = &items[i];
		if(p.y < it->r.min.y)
			break;
		pos.i = i;
		pos.n = byteat(it, p.x);
		if(p.y < it->r.max.y && p.x < it->r.max.x)
			break;
	}
	return pos;
}

/* the word or number at p */
void
selectword(Point p)
{
	char *s;

	if(nitem == 0)
		return;
	sel0 = sel1 = posat(p);
	s = items[sel0.i].s;
	while(sel0.n > 0 && s[sel0.n-1] != ' ')
		sel0.n--;
	while(s[sel1.n] != 0 && s[sel1.n] != ' ')
		sel1.n++;
	selected = sel0.n < sel1.n;
}

/* what is selected: a tab between items, a newline between lines */
void
snarf(void)
{
	int fd, i, n0, n1, last;

	if(!selected)
		return;
	fd = open("/dev/snarf", OWRITE|OTRUNC);
	if(fd < 0){
		snprint(message, sizeof message, "snarf: %r");
		return;
	}
	last = -1;
	for(i = 0; i < nitem; i++){
		if(!selpart(i, &n0, &n1))
			continue;
		if(last >= 0){
			if(items[last].r.min.y == items[i].r.min.y)
				write(fd, "\t", 1);
			else
				write(fd, "\n", 1);
		}
		write(fd, items[i].s+n0, n1-n0);
		last = i;
	}
	close(fd);
	selected = 0;
}

int
near(Point p, Point q)
{
	return abs(p.x-q.x) <= 3 && abs(p.y-q.y) <= 3;
}

/*
 * button 1 is down in the list: a sweep selects, a click on a row
 * opens or closes it, a double click selects a word
 */
void
press(void)
{
	static Point lastp;
	static ulong lastms;
	Point p;
	Row *row;
	int i, had;

	had = selected;
	selected = 0;
	p = mouse.xy;
	redraw();
	sel0 = sel1 = posat(p);
	do{
		mouse = emouse();
		sel1 = posat(mouse.xy);
		if(!selected && near(mouse.xy, p))
			continue;
		selected = nitem > 0;
		redraw();
	}while(mouse.buttons == 1);
	if(selected){
		selected = before(sel0, sel1) || before(sel1, sel0);
		return;
	}
	i = lineat(p);
	if(i < 0 || mouse.buttons != 0)
		return;

	row = lines[i].row;
	if(mouse.msec-lastms < Dblms && near(p, lastp)){
		if(lines[i].proc == nil)
			row->open ^= 1;		/* undo the first click */
		redraw();
		selectword(p);
		lastms = 0;
		return;
	}
	if(lines[i].proc == nil && !had)
		row->open ^= 1;
	lastms = mouse.msec;
	lastp = p;
}

/*
 * acting on a line
 */

int
post(int pid, char *file, char *msg)
{
	char name[64];
	int fd, n;

	snprint(name, sizeof name, "/proc/%d/%s", pid, file);
	fd = open(name, OWRITE);
	n = -1;
	if(fd >= 0){
		n = write(fd, msg, strlen(msg));
		close(fd);
	}
	if(n < 0)
		snprint(message, sizeof message, "%s: %r", verbs[verb]);
	return n;
}

void
slayrow(Row *r)
{
	int i;

	for(i = 0; i < nproc; i++)
		if(procs[i]->row == r && !procs[i]->gone)
			post(procs[i]->pid, "ctl", "kill");
}

void
run(char *cmd)
{
	switch(rfork(RFPROC|RFFDG|RFNOTEG|RFNOWAIT)){
	case -1:
		snprint(message, sizeof message, "rfork: %r");
		break;
	case 0:
		execl("/bin/rc", "rc", "-c", cmd, nil);
		fprint(2, "top: /bin/rc: %r\n");
		_exits("exec");
	}
}

void
act(Row *r, Proc *p)
{
	char buf[128];
	int one, pid;

	if(r->note == 0 && r->broken == 0){
		snprint(message, sizeof message, "%s: that is the kernel", verbs[verb]);
		return;
	}
	one = p != nil || r->broken;
	if(p == nil)
		p = r->first;
	pid = p->pid;
	if(p->gone){
		snprint(message, sizeof message, "%s: already gone", verbs[verb]);
		return;
	}

	switch(verb){
	case Kill:
		if(r->broken){		/* notes don't reach it */
			post(pid, "ctl", "kill");
			break;
		}
		/* fall through */
	case Interrupt:
		if(one)
			post(pid, "note", verbs[verb]);
		else
			post(pid, "notepg", verbs[verb]);
		break;
	case Slay:
		if(one)
			post(pid, "ctl", "kill");
		else
			slayrow(r);
		break;
	case Files:		/* the editor may see another /proc */
		snprint(buf, sizeof buf, "plumb -i -d edit -a 'action=showdata"
			" filename=/proc/%d/fd' </proc/%d/fd", pid, pid);
		run(buf);
		break;
	case Acid:
		snprint(buf, sizeof buf, "window -m acid %d", pid);
		run(buf);
		break;
	}
}

/* button 3 is down on a line: act if it comes up there */
void
aim(void)
{
	int i;

	i = lineat(mouse.xy);
	do
		mouse = emouse();
	while(mouse.buttons == 4);
	if(i >= 0 && mouse.buttons == 0 && lineat(mouse.xy) == i)
		act(lines[i].row, lines[i].proc);
	verb = -1;
	esetcursor(nil);
}

void
pickverb(void)
{
	int i;

	i = emenuhit(3, &mouse, &menu);
	if(i < 0)
		return;
	if(i == Exit)
		exits(nil);
	verb = i;
	esetcursor(&sight);
}

void
scrollbar(void)
{
	int n;

	n = (mouse.xy.y-scrollr.min.y)/lineht;
	if(n < 1)
		n = 1;
	if(mouse.buttons == 1)
		off -= n;
	else if(mouse.buttons == 4)
		off += n;
	else
		off = (vlong)nline*(mouse.xy.y-scrollr.min.y)/Dy(scrollr);
}

void
sortby(int by)
{
	order = by;
	arrange();
}

void
click(void)
{
	message[0] = 0;
	if(mouse.buttons == 2 && selected){
		if(emenuhit(2, &mouse, &editmenu) == 0)
			snarf();
		return;
	}
	if(mouse.buttons == 1 && verb < 0 && ptinrect(mouse.xy, listr)){
		press();
		return;
	}
	selected = 0;
	if(verb >= 0){
		if(mouse.buttons == 4)
			aim();
		else{
			verb = -1;
			esetcursor(nil);
		}
		return;
	}
	if(ptinrect(mouse.xy, scrollr)){
		scrollbar();
		return;
	}
	if(mouse.buttons == 4){
		pickverb();
		return;
	}
	if(mouse.buttons != 1 || !ptinrect(mouse.xy, headr))
		return;

	if(mouse.xy.x < sizex-stringwidth(font, "size"))
		sortby(Bycpu);
	else if(mouse.xy.x < namex)
		sortby(Bysize);
	else if(mouse.xy.x < countx-stringwidth(font, "processes"))
		sortby(Byname);
	else
		sortby(Bycount);
}

void
domouse(Mouse m)
{
	int was, last;

	was = mouse.buttons;
	last = lineat(mouse.xy);
	mouse = m;
	if(ptinrect(m.xy, listr))
		moved = nsec();
	if(m.buttons & 8){
		selected = 0;
		off -= 3;
	}else if(m.buttons & 16){
		selected = 0;
		off += 3;
	}else if(m.buttons != 0 && was == 0)
		click();
	else if(m.buttons == 2 && ptinrect(m.xy, scrollr))
		scrollbar();
	else if(verb < 0 || lineat(m.xy) == last)
		return;
	redraw();
}

void
type(int k)
{
	int n;

	message[0] = 0;
	selected = 0;
	n = strlen(filter);
	switch(k){
	case Kdel:
		exits(nil);
	case Kesc:
		if(verb >= 0){
			verb = -1;
			esetcursor(nil);
		}else
			filter[0] = 0;
		break;
	case Knack:
		filter[0] = 0;
		break;
	case Kbs:
		while(n > 0 && (filter[n-1]&0xC0) == 0x80)
			n--;
		if(n > 0)
			n--;
		filter[n] = 0;
		break;
	case Kup:
		off--;
		break;
	case Kdown:
		off++;
		break;
	case Kpgup:
		off -= visible();
		break;
	case Kpgdown:
		off += visible();
		break;
	case Khome:
		off = 0;
		break;
	case Kend:
		off = nline;
		break;
	default:
		if(k >= ' ' && (k&~0xFFF) != KF && n < sizeof filter - UTFmax)
			snprint(filter+n, sizeof filter-n, "%C", k);
		break;
	}
	redraw();
}

/* a report, or the end of a sample */
void
input(char *s)
{
	if(s[0] == '!')
		sysfatal("%s", s+1);
	if(s[0] != '@'){
		reports = erealloc(reports, (nreport+1)*sizeof reports[0]);
		reports[nreport++] = estrdup(s);
		return;
	}

	if(selected)
		nmissed++;
	else{
		sample(atoll(s+1));
		if(!held())
			arrange();
		redraw();
	}
	while(nreport > 0)
		free(reports[--nreport]);
}

/*
 * On the way out libdraw stops its processes through /proc.
 * That has to be this machine's, not an imported one, where
 * the same numbers are other processes.
 */
void
ownproc(void)
{
	bind("#p", "/proc", MREPL);
}

void
usage(void)
{
	fprint(2, "usage: top [-T sleepsecs]\n");
	exits("usage");
}

void
main(int argc, char **argv)
{
	Event e;
	double secs;
	ulong proc;
	int fd;

	ARGBEGIN{
	case 'T':
		secs = atof(EARGF(usage()));
		if(secs <= 0)
			usage();
		sleeptime = 1000*secs;
		break;
	default:
		usage();
	}ARGEND
	if(argc != 0)
		usage();

	rfork(RFNAMEG);
	fd = startreader();
	if(initdraw(nil, nil, "top") < 0)
		sysfatal("initdraw: %r");
	einit(Emouse|Ekeyboard);
	atexit(ownproc);		/* runs before libdraw's */
	proc = estart(0, fd, Reportlen);

	layout();
	redraw();
	for(;;){
		switch(eread(Emouse|Ekeyboard|proc, &e)){
		case Emouse:
			domouse(e.mouse);
			break;
		case Ekeyboard:
			type(e.kbdc);
			break;
		default:
			if(e.n <= 0)
				sysfatal("the reader of /proc is gone");
			e.data[e.n] = 0;
			input((char*)e.data);
			break;
		}
	}
}
