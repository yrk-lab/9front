/*
 * top: which programs are using the machine now.
 * A row is a note group; see top(1).
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include "rows.h"

typedef struct Source	Source;
typedef struct Proc	Proc;
typedef struct Row	Row;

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

Proc	**procs;
int	nproc;
Row	**rows;
int	nrow;

int	cpux;			/* right edges of these three */
int	sizex;
int	countx;
int	namex;			/* left edge */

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
		q->hist.v[i] += p->hist.v[i];
	q->hist.sum += p->hist.sum;
}

void
takereports(char **reports, int nreport)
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

void
sample(char **reports, int nreport, long ms)
{
	Proc *p;
	Row *r;
	int i;

	takereports(reports, nreport);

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
mklines(void)
{
	Row *r;
	int i, j;

	for(i = 0; i < nrow; i++){
		r = rows[i];
		if(!matches(r))
			continue;
		addline(r, nil, &r->open);
		if(!r->open)
			continue;
		for(j = 0; j < nproc; j++)
			if(procs[j]->row == r)
				addline(r, procs[j], &r->open);
	}
}

/* the strip's top is one busy processor */
int
stripheight(long cpu, int ht)
{
	if(cpu > 100)
		cpu = 100;
	return cpu*ht/100;
}

void
setcolumns(void)
{
	int em;

	em = stringwidth(font, "0");
	cpux = listr.min.x + 5*em;
	stripx = cpux + 2*em;
	sizex = stripx + Nhist*stripw + 5*em;
	namex = sizex + 2*em;
	countx = listr.max.x - em;
}

int
orderat(int x)
{
	if(x < sizex-stringwidth(font, "size"))
		return Bycpu;
	if(x < namex)
		return Bysize;
	if(x < countx-stringwidth(font, "processes"))
		return Byname;
	return Bycount;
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
drawline(Line *l, int y)
{
	if(l->sub != nil)
		drawproc(l->sub, y);
	else
		drawrow(l->row, y);
}

void
drawhead(int y)
{
	drawlabel(Bycpu, cpux, y, "cpu");
	drawlabel(Bysize, sizex, y, "size");
	if(stripw > 0)
		drawstriplabel(y, sizex);
	if(drawname(Byname, namex, y, "program"))
		drawlabel(Bycount, countx, y, "processes");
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
act(Line *l)
{
	char buf[128];
	Row *r;
	Proc *p;
	int one, pid;

	r = l->row;
	p = l->sub;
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

void
usage(void)
{
	fprint(2, "usage: top [-T sleepsecs]\n");
	exits("usage");
}

void
main(int argc, char **argv)
{
	double secs;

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
	rowsmain("top");
}
