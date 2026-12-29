/*
 * nettop: who this machine is talking to now.
 * A row is a far end: a machine and a service; see nettop(1).
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <bio.h>
#include <ndb.h>
#include "rows.h"

typedef struct Name	Name;
typedef struct Slot	Slot;
typedef struct Call	Call;
typedef struct Row	Row;

enum
{
	Stallms	= 5000,		/* data has waited this long: stalled */
	Lookms	= 10000,	/* between looks for the programs */
	Naddr	= 64,
	Nstate	= 24,
};

/* what the reader of /net knows of a connection's directory */
struct Slot
{
	char	*proto;
	int	n;
	ulong	ctime;		/* when the connection began */
	int	seen;		/* in this sample */
	int	live;		/* it still belongs to someone */
	int	age;		/* samples */
	int	fresh;		/* its addresses are to be read */
	int	in;		/* the call came in */
	int	statsfd;
	int	statusfd;
	uvlong	datain;
	uvlong	dataout;
	char	state[Nstate];
	int	qout;		/* bytes that wait to go out */
	int	delay;		/* ms there and back, or -1 */
	char	laddr[Naddr];
	char	lport[8];
	char	raddr[Naddr];
	char	rport[8];
	uvlong	ctl;		/* qid of its ctl, while it dials */
	int	holder;		/* pid that this look found; or -1, not looked for */
	int	pid;		/* who has it open; 0 is the kernel, -1 unknown */
	char	*cmd;
};

/* an address or a proto!port, and its name once that is found */
struct Name
{
	char	*key;
	char	*name;
	Name	*next;
};

struct Call
{
	char	*proto;
	int	n;
	int	live;
	int	in;
	uvlong	datain;
	uvlong	dataout;
	long	inrate;		/* bytes a second */
	long	outrate;
	Hist	hist;		/* of the two together */
	char	state[Nstate];
	int	waited;		/* ms with nothing moving, though something should */
	int	delay;
	char	laddr[Naddr];
	char	lport[8];
	char	raddr[Naddr];
	char	rport[8];
	int	pid;
	char	*cmd;
	Row	*row;
};

struct Row
{
	char	*key;
	char	*label;
	int	open;
	int	ncall;		/* live ones; 0 when it is over */
	int	stalled;
	long	inrate;
	long	outrate;
	Hist	hist;
	int	pid;
	char	*cmd;
};

enum
{
	Byin,
	Byout,
	Byfar,
	Byprogram,
	Bycount,
};

enum
{
	Hangup,
	Snoopy,
	Exit,
};

char *verbs[] = {
	[Hangup]	"hangup",
	[Snoopy]	"snoopy",
	[Exit]		"exit",
	nil
};

char *protos[] = {
	"tcp",
	"udp",
	"il",
	"icmp",
	"icmpv6",
};

char	*netdir = "/net";
char	procdir[128];		/* of the same machine, or empty */
int	netdev;			/* which IP device, when it is ours; or -1 */
int	numeric;		/* don't look up names */
Dir	*procs;			/* still to be looked at for programs */
int	nproc;
vlong	lookstart;
vlong	looktime;		/* what the last look took */
Name	*names;			/* the reader's, and the namer's */

Call	**calls;
int	ncall;
Row	**rows;
int	nrow;
int	counted;		/* the kernel counts bytes */

int	inx;			/* right edges of these three */
int	outx;
int	countx;
int	farx;			/* left edges of these two */
int	programx;		/* or 0, without programs */

/*
 * reading /net
 */

int
readfile(char *name, char *buf, int nbuf)
{
	int fd, n;

	buf[0] = 0;
	fd = open(name, OREAD);
	if(fd < 0)
		return -1;
	n = readn(fd, buf, nbuf-1);
	close(fd);
	if(n < 0)
		return -1;
	buf[n] = 0;
	return n;
}

/*
 * It is opened each time: an open directory of an imported /net
 * can't be read again from its start.
 */
int
readdir(char *dir, char *name, Dir **d)
{
	char buf[128];
	int fd, n;

	snprint(buf, sizeof buf, "%s/%s", dir, name);
	fd = open(buf, OREAD);
	if(fd < 0)
		return -1;
	n = dirreadall(fd, d);
	close(fd);
	return n;
}

/*
 * The namer is a process of its own too, sharing the reader's
 * memory: the name system can take long to answer.
 */
char*
findname(Ndb *db, char *key)
{
	char buf[Naddr+16], *f[2], *name;
	Ndbtuple *t, *p;
	Ndbs s;

	strecpy(buf, buf+sizeof buf, key);
	if(getfields(buf, f, 2, 0, "!") == 2)
		return ndbgetvalue(db, &s, "port", f[1], f[0], nil);

	name = ndbgetvalue(db, &s, "ip", key, "sys", nil);
	if(name == nil)
		name = ndbgetvalue(db, &s, "ip", key, "dom", nil);
	if(name != nil)
		return name;
	t = dnsquery(nil, key, "ptr");
	for(p = t; p != nil; p = p->entry)
		if(strcmp(p->attr, "dom") == 0){
			name = estrdup(p->val);
			break;
		}
	ndbfree(t);
	return name;
}

void
namer(int parent)
{
	Name *p;
	Ndb *db;
	char alive[32];

	snprint(alive, sizeof alive, "#p/%d/status", parent);
	db = ndbopen(nil);
	while(access(alive, AEXIST) == 0){
		for(p = names; p != nil; p = p->next){
			if(p->name != nil)
				continue;
			p->name = findname(db, p->key);
			if(p->name == nil)
				p->name = "";
		}
		sleep(200);
	}
	_exits(nil);
}

void
startnamer(void)
{
	int pid;

	pid = getpid();
	switch(rfork(RFPROC|RFMEM|RFNOWAIT|RFFDG)){
	case -1:
		numeric = 1;
		break;
	case 0:
		namer(pid);
	}
}

/* the name of key, or s until there is one */
char*
lookup(char *key, char *s)
{
	Name *p;

	if(numeric)
		return s;
	for(p = names; p != nil; p = p->next)
		if(strcmp(p->key, key) == 0){
			if(p->name == nil || p->name[0] == 0)
				return s;
			return p->name;
		}
	p = emalloc(sizeof *p);
	p->key = estrdup(key);
	p->next = names;
	names = p;
	return s;
}

/*
 * The programs of an imported /net are not in our /proc.  They
 * are in the one next to it, if that is imported as well.
 */
void
findproc(void)
{
	Dir *net, *proc;
	char buf[128], *p;

	netdev = -1;
	snprint(buf, sizeof buf, "%s/tcp", netdir);
	net = dirstat(buf);
	if(net == nil)
		sysfatal("%s: %r", buf);

	strecpy(buf, buf+sizeof buf, netdir);
	p = strrchr(buf, '/');
	if(p == nil)
		p = buf;
	snprint(p, buf+sizeof buf-p, "/proc");
	proc = dirstat(buf);
	if(proc != nil && (net->type == 'I') == (proc->type == 'p'))
		strcpy(procdir, buf);
	if(net->type == 'I')
		netdev = net->dev;
	free(net);
	free(proc);
}

void
splitaddr(Slot *s, char *file, char *addr, char *port)
{
	char name[128], buf[128], *p;

	addr[0] = 0;
	port[0] = 0;
	snprint(name, sizeof name, "%s/%s/%d/%s", netdir, s->proto, s->n, file);
	if(readfile(name, buf, sizeof buf) <= 0)
		return;
	p = strchr(buf, '\n');
	if(p != nil)
		*p = 0;
	p = strchr(buf, '!');
	if(p == nil)
		return;
	*p++ = 0;
	strecpy(addr, addr+Naddr, buf);
	strecpy(port, port+8, p);
}

int
nobody(char *addr)
{
	return addr[0] == 0 || strcmp(addr, "::") == 0 || strcmp(addr, "0.0.0.0") == 0;
}

Slot*
newslot(char *proto, int n)
{
	char name[128];
	Slot *s;

	s = emalloc(sizeof *s);
	s->proto = proto;
	s->n = n;
	s->pid = -1;
	s->holder = -1;
	s->cmd = estrdup("");
	snprint(name, sizeof name, "%s/%s/%d/stats", netdir, proto, n);
	s->statsfd = open(name, OREAD|OCEXEC);
	s->statusfd = -1;
	return s;
}

/* have the counts changed? */
int
readstats(Slot *s)
{
	char buf[128], *p;
	uvlong in, out;
	int n;

	if(s->statsfd < 0)
		return 1;	/* who knows */
	n = pread(s->statsfd, buf, sizeof buf-1, 0);
	if(n <= 0)
		return 0;
	buf[n] = 0;
	in = 0;
	out = 0;
	p = strstr(buf, "DataIn: ");
	if(p != nil)
		in = strtoull(p+8, nil, 10);
	p = strstr(buf, "DataOut: ");
	if(p != nil)
		out = strtoull(p+9, nil, 10);
	n = in != s->datain || out != s->dataout;
	s->datain = in;
	s->dataout = out;
	return n;
}

void
readstatus(Slot *s)
{
	char name[128], buf[512], *p;
	int n;

	if(s->statusfd < 0){
		snprint(name, sizeof name, "%s/%s/%d/status", netdir, s->proto, s->n);
		s->statusfd = open(name, OREAD|OCEXEC);
	}
	n = pread(s->statusfd, buf, sizeof buf-1, 0);
	if(n <= 0)
		return;
	buf[n] = 0;
	s->qout = 0;
	p = strstr(buf, " qout ");
	if(p != nil)
		s->qout = atoi(p+6);
	s->delay = -1;
	p = strstr(buf, " srtt ");
	if(p != nil){
		s->delay = strtol(p+6, &p, 10);
		if(strncmp(p, ">>", 2) == 0)
			s->delay >>= atoi(p+2);
	}
	n = strcspn(buf, " \n");
	buf[n] = 0;
	strecpy(s->state, s->state+sizeof s->state, buf);
}

/* can the status have changed, when no bytes went through? */
int
unsettled(Slot *s)
{
	if(s->age < 2 || s->qout > 0)
		return 1;
	return strcmp(s->state, "Established") != 0
		&& strcmp(s->state, "Listen") != 0
		&& strcmp(s->state, "Open") != 0;
}

/*
 * Take in d, the directory of s.  The files read again and again
 * are kept open, and read only if they can have changed: when
 * /net is another machine's, each read is a trip there.
 */
void
readslot(Slot *s, Dir *d, int first)
{
	int live, moved;

	live = strcmp(d->uid, "network") != 0;
	if(d->mtime != s->ctime || live && !s->live){
		s->age = 0;
		s->raddr[0] = 0;
		s->pid = -1;
		s->holder = -1;
		s->cmd[0] = 0;
	}
	s->fresh = s->age < 2;
	s->ctime = d->mtime;
	moved = 0;
	if(live || s->live || s->fresh)
		moved = readstats(s);
	if(live && (moved || unsettled(s)))
		readstatus(s);
	s->live = live;

	/* it may still dial; or have been short, and be over */
	if(s->fresh && live && nobody(s->raddr) || s->age == 0 && moved && !first){
		splitaddr(s, "local", s->laddr, s->lport);
		splitaddr(s, "remote", s->raddr, s->rport);
	}
	s->age++;
}

/* did the call come in, to a port that is listened to? */
int
calledus(Slot **slots, int nslot, Slot *s)
{
	Slot *l;
	int i;

	if(nobody(s->raddr))
		return 1;
	for(i = 0; i < nslot; i++){
		l = slots[i];
		if(l->live && l->proto == s->proto && nobody(l->raddr)
		&& strcmp(l->lport, s->lport) == 0)
			return 1;
	}
	return 0;
}

/*
 * Finding the programs: a connection is one of their open files.
 * To look through all processes can take long when they are
 * another machine's, so it goes on between the samples.
 */

void
heldby(Slot **slots, int nslot, char *proto, int n, int pid)
{
	Slot *s;
	int i;

	for(i = 0; i < nslot; i++){
		s = slots[i];
		if(s->n != n || strcmp(s->proto, proto) != 0)
			continue;
		if(s->holder == 0 || s->holder > pid)
			s->holder = pid;	/* the oldest has it */
		return;
	}
}

/* path is of an open file; under tls is the connection itself */
void
openfile(Slot **slots, int nslot, char *path, int pid)
{
	char buf[1024], name[160], *f[32], *p;
	int n;

	n = getfields(path, f, nelem(f), 1, "/");
	if(n < 3)
		return;
	if(strcmp(f[n-1], "data") != 0 && strcmp(f[n-1], "ctl") != 0)
		return;
	if(strcmp(f[n-3], "tls") != 0){
		heldby(slots, nslot, f[n-3], atoi(f[n-2]), pid);
		return;
	}
	snprint(name, sizeof name, "%s/tls/%s/status", netdir, f[n-2]);
	readfile(name, buf, sizeof buf);
	p = strstr(buf, "Chan: ");
	if(p == nil)
		return;
	p += 6;
	p[strcspn(p, "\n")] = 0;
	n = getfields(p, f, nelem(f), 1, "/");
	if(n >= 3)
		heldby(slots, nslot, f[n-3], atoi(f[n-2]), pid);
}

/* before there is data, a connection is held by the clone file it began as */
void
dialing(Slot **slots, int nslot, uvlong qid, int pid)
{
	int i;

	for(i = 0; i < nslot; i++)
		if(slots[i]->ctl == qid && qid != 0)
			heldby(slots, nslot, slots[i]->proto, slots[i]->n, pid);
}

/* a line of /proc/n/fd: fd, mode, device, instance, (qid, ..., path */
void
fdline(Slot **slots, int nslot, char *line, int pid)
{
	char *f[5], *path;
	int n;

	path = strrchr(line, ' ');
	if(path == nil)
		return;
	*path++ = 0;
	if(getfields(line, f, nelem(f), 1, " ") < nelem(f))
		return;
	if(f[2][0] != 'a' && f[2][0] != 'I')
		return;
	if(f[2][0] == 'I' && netdev >= 0 && atoi(f[3]) != netdev)
		return;
	n = strlen(path);
	if(n > 6 && strcmp(path+n-6, "/clone") == 0)
		dialing(slots, nslot, strtoull(f[4]+1, nil, 16), pid);
	else
		openfile(slots, nslot, path, pid);
}

void
lookat(Slot **slots, int nslot, int pid)
{
	static char buf[64*1024];
	char name[160], *line, *next;

	if(pid == 0)
		return;
	snprint(name, sizeof name, "%s/%d/fd", procdir, pid);
	readfile(name, buf, sizeof buf);
	for(line = buf; line != nil; line = next){
		next = strchr(line, '\n');
		if(next != nil)
			*next++ = 0;
		fdline(slots, nslot, line, pid);
	}
}

void
startlook(Slot **slots, int nslot)
{
	Slot *s;
	Dir *d;
	char name[128];
	int i;

	lookstart = nsec();
	nproc = readdir(procdir, "", &procs);
	for(i = 0; i < nslot; i++){
		s = slots[i];
		s->ctl = 0;
		if(!s->live)
			continue;
		s->holder = 0;
		if(strcmp(s->state, "Syn_sent") != 0)
			continue;
		snprint(name, sizeof name, "%s/%s/%d/ctl", netdir, s->proto, s->n);
		d = dirstat(name);
		if(d != nil)
			s->ctl = d->qid.path;
		free(d);
	}
}

void
setprogram(Slot *s)
{
	char name[160], buf[512], *p;

	if(s->holder < 0 || !s->live)
		return;
	if(s->holder == 0){
		s->pid = -1;
		if(s->age < 3)
			s->holder = -1;		/* it may be on its way to one */
		else if(strcmp(s->state, "Established") == 0)
			s->pid = 0;
		return;
	}
	if(s->pid == s->holder)
		return;
	s->pid = s->holder;
	snprint(name, sizeof name, "%s/%d/args", procdir, s->pid);
	readfile(name, buf, sizeof buf);
	for(p = buf; *p != 0; p++)
		if(*p == '\n' || *p == '\t')
			*p = ' ';
	free(s->cmd);
	s->cmd = estrdup(buf);
}

/* for new calls, but not all the time; and now and then for all */
int
wantlook(Slot **slots, int nslot)
{
	vlong idle;
	int i;

	idle = nsec() - lookstart - looktime;
	if(procdir[0] == 0 || idle < 2*looktime)
		return 0;
	for(i = 0; i < nslot; i++)
		if(slots[i]->live && slots[i]->holder < 0)
			return 1;
	return idle > Lookms*1000000LL;
}

void
findprograms(Slot **slots, int nslot, vlong until)
{
	int i;

	if(procs == nil){
		if(!wantlook(slots, nslot))
			return;
		startlook(slots, nslot);
	}
	while(nproc > 0){
		if(nsec() > until)
			return;
		lookat(slots, nslot, atoi(procs[--nproc].name));
	}
	free(procs);
	procs = nil;
	for(i = 0; i < nslot; i++)
		setprogram(slots[i]);
	looktime = nsec() - lookstart;
}

/* one field to a line, as report() takes them */
void
writeslot(Slot *s, int out)
{
	char msg[Reportlen], key[Naddr], *port;
	int n;

	port = s->rport;
	if(s->in)
		port = s->lport;
	snprint(key, sizeof key, "%s!%s", s->proto, port);
	n = snprint(msg, sizeof msg,
		"%s\n%d\n%d\n%d\n%d\n%llud\n%llud\n%s\n%d\n%d\n"
		"%s\n%s\n%s\n%s\n%s\n%s\n%d\n%s",
		s->proto, s->n, s->live, s->in, s->statsfd >= 0,
		s->datain, s->dataout, s->state, s->qout, s->delay,
		s->laddr, s->lport, s->raddr, s->rport,
		nobody(s->raddr)? "*": lookup(s->raddr, s->raddr),
		lookup(key, port), s->pid, s->cmd);
	if(write(out, msg, n) != n)
		exits(nil);
}

Slot*
findslot(Slot ***slots, int *nslot, char *proto, int n)
{
	Slot *s;
	int i;

	for(i = 0; i < *nslot; i++){
		s = (*slots)[i];
		if(s->n == n && s->proto == proto)
			return s;
	}
	s = newslot(proto, n);
	*slots = erealloc(*slots, (*nslot+1)*sizeof s);
	(*slots)[(*nslot)++] = s;
	return s;
}

void
reader(int out)
{
	Slot **slots, *s;
	Dir *d;
	vlong start, until;
	char name[128];
	long ms;
	int have[nelem(protos)], first, i, j, n, nslot;

	if(!numeric)
		startnamer();
	for(i = 0; i < nelem(protos); i++){
		snprint(name, sizeof name, "%s/%s", netdir, protos[i]);
		have[i] = access(name, AEXIST) == 0;
	}

	slots = nil;
	nslot = 0;
	for(first = 1;; first = 0){
		start = nsec();
		for(i = 0; i < nelem(protos); i++){
			if(!have[i])
				continue;
			n = readdir(netdir, protos[i], &d);
			if(n < 0){
				fprint(out, "!can't read %s/%s: %r", netdir, protos[i]);
				exits("net");
			}
			for(j = 0; j < n; j++){
				if(d[j].name[0] < '0' || d[j].name[0] > '9')
					continue;
				s = findslot(&slots, &nslot, protos[i], atoi(d[j].name));
				readslot(s, &d[j], first);
			}
			free(d);
		}
		for(i = 0; i < nslot; i++)
			if(slots[i]->fresh)
				slots[i]->in = calledus(slots, nslot, slots[i]);
		for(i = 0; i < nslot; i++)
			writeslot(slots[i], out);
		fprint(out, "@%lld", nsec());

		until = start + sleeptime*1000000LL;
		if(until < nsec() + sleeptime*250000LL)
			until = nsec() + sleeptime*250000LL;	/* some time in any case */
		findprograms(slots, nslot, until);
		ms = (until-nsec()) / 1000000;
		if(ms > 0)
			sleep(ms);
	}
}

/*
 * taking in a sample
 */

Call*
findcall(char *proto, int n)
{
	Call *c;
	int i;

	for(i = 0; i < ncall; i++){
		c = calls[i];
		if(c->n == n && strcmp(c->proto, proto) == 0)
			return c;
	}
	c = emalloc(sizeof *c);
	c->proto = estrdup(proto);
	c->n = n;
	c->cmd = estrdup("");
	calls = erealloc(calls, (ncall+1)*sizeof calls[0]);
	calls[ncall++] = c;
	return c;
}

Row*
findrow(char *key)
{
	Row *r;
	int i;

	for(i = 0; i < nrow; i++)
		if(strcmp(rows[i]->key, key) == 0)
			return rows[i];
	r = emalloc(sizeof *r);
	r->key = estrdup(key);
	r->label = estrdup("");
	r->cmd = estrdup("");
	r->pid = -1;
	rows = erealloc(rows, (nrow+1)*sizeof rows[0]);
	rows[nrow++] = r;
	return r;
}

void
setstr(char **s, char *new)
{
	if(strcmp(*s, new) == 0)
		return;
	free(*s);
	*s = estrdup(new);
}

long
rate(uvlong now, uvlong was, long ms)
{
	uvlong r;

	if(nsample == 0 || now < was)
		return 0;
	r = (now - was) * 1000 / ms;
	if(r > 0x7fffffff)
		r = 0x7fffffff;
	return r;
}

/* the row of c, called far and service */
Row*
callrow(Call *c, char *far, char *service)
{
	char key[2*Naddr], label[256], *proto;
	Row *r;

	proto = "";
	if(strcmp(c->proto, "tcp") != 0)
		proto = smprint("%s!", c->proto);
	if(c->in){
		snprint(key, sizeof key, "%s!%s<%s", c->proto, c->lport, c->raddr);
		snprint(label, sizeof label, "%s%s from %s", proto, service, far);
	}else{
		snprint(key, sizeof key, "%s!%s!%s", c->proto, c->raddr, c->rport);
		snprint(label, sizeof label, "%s%s!%s", proto, far, service);
	}
	if(proto[0] != 0)
		free(proto);
	r = findrow(key);
	setstr(&r->label, label);
	return r;
}

void
report(char *s, long ms)
{
	char *f[18];
	Call *c;
	Row *r;
	uvlong in, out;
	int qout;

	if(getfields(s, f, nelem(f), 0, "\n") != nelem(f))
		return;
	c = findcall(f[0], atoi(f[1]));
	c->live = atoi(f[2]);
	c->in = atoi(f[3]);
	if(atoi(f[4]))
		counted = 1;
	in = strtoull(f[5], nil, 10);
	out = strtoull(f[6], nil, 10);
	c->inrate = rate(in, c->datain, ms);
	c->outrate = rate(out, c->dataout, ms);
	if(!c->live && nobody(f[12])){		/* no telling whose they were */
		c->inrate = 0;
		c->outrate = 0;
	}
	c->datain = in;
	c->dataout = out;
	strecpy(c->state, c->state+sizeof c->state, f[7]);
	qout = atoi(f[8]);
	c->delay = atoi(f[9]);
	strecpy(c->laddr, c->laddr+sizeof c->laddr, f[10]);
	strecpy(c->lport, c->lport+sizeof c->lport, f[11]);
	strecpy(c->raddr, c->raddr+sizeof c->raddr, f[12]);
	strecpy(c->rport, c->rport+sizeof c->rport, f[13]);
	c->pid = atoi(f[16]);
	setstr(&c->cmd, f[17]);
	if(c->pid == 0)
		setstr(&c->cmd, "kernel");

	if(!c->live || c->inrate+c->outrate > 0
	|| qout == 0 && strcmp(c->state, "Syn_sent") != 0)
		c->waited = 0;
	else if(counted && nsample > 0)
		c->waited += ms;

	r = callrow(c, f[14], f[15]);
	if(r != c->row)
		memset(&c->hist, 0, sizeof c->hist);
	c->row = r;
	remember(&c->hist, c->inrate+c->outrate);
}

/* is c worth a line? */
int
shown(Call *c)
{
	if(!counted)
		return c->live && !nobody(c->raddr);
	return c->hist.sum > 0 || c->waited >= Stallms;
}

void
addtorow(Row *r, Call *c)
{
	r->inrate += c->inrate;
	r->outrate += c->outrate;
	if(c->live && shown(c))
		r->ncall++;
	if(c->waited >= Stallms)
		r->stalled = 1;
	if(c->pid >= 0 && (r->pid < 0 || c->pid < r->pid)){
		r->pid = c->pid;
		setstr(&r->cmd, c->cmd);
	}
}

void
sample(char **reports, int nreport, long ms)
{
	Row *r;
	int i, had;

	for(i = 0; i < nrow; i++){
		r = rows[i];
		r->inrate = 0;
		r->outrate = 0;
		r->ncall = 0;
		r->stalled = 0;
		r->pid = -1;
	}
	had = counted;
	for(i = 0; i < nreport; i++)
		report(reports[i], ms);
	for(i = 0; i < ncall; i++)
		addtorow(calls[i]->row, calls[i]);
	for(i = 0; i < nrow; i++){
		r = rows[i];
		remember(&r->hist, r->inrate+r->outrate);
	}
	if(nsample == 0 && !counted)
		order = Byfar;
	if(counted != had)
		setcolumns();
}

/*
 * rows
 */

int
longcmp(long a, long b)
{
	if(a == b)
		return 0;
	return a > b? -1: 1;
}

int
rowcmp(void *va, void *vb)
{
	Row *a, *b;
	int c;

	a = *(Row**)va;
	b = *(Row**)vb;
	if(a->stalled != b->stalled)
		return b->stalled - a->stalled;

	c = 0;
	switch(order){
	case Byin:
		c = longcmp(a->inrate, b->inrate);
		break;
	case Byout:
		c = longcmp(a->outrate, b->outrate);
		break;
	case Byprogram:
		c = cistrcmp(a->cmd, b->cmd);
		break;
	case Bycount:
		c = b->ncall - a->ncall;
		break;
	}
	if(c == 0 && order != Byfar)
		c = longcmp(a->inrate+a->outrate, b->inrate+b->outrate);
	if(c == 0 && order != Byfar && a->hist.sum != b->hist.sum)
		c = a->hist.sum > b->hist.sum? -1: 1;
	if(c == 0)
		c = cistrcmp(a->label, b->label);
	if(c == 0)
		c = strcmp(a->key, b->key);
	return c;
}

int
callcmp(void *va, void *vb)
{
	Call *a, *b;
	int c;

	a = *(Call**)va;
	b = *(Call**)vb;
	c = 0;
	if(order == Byin)
		c = longcmp(a->inrate, b->inrate);
	if(order == Byout)
		c = longcmp(a->outrate, b->outrate);
	if(c == 0)
		c = strcmp(a->proto, b->proto);
	if(c == 0)
		c = a->n - b->n;
	return c;
}

/* does a connection still belong to r, shown or not? */
int
hascall(Row *r)
{
	int i;

	for(i = 0; i < ncall; i++)
		if(calls[i]->row == r)
			return 1;
	return 0;
}

void
arrange(void)
{
	Row *r;
	int i, n;

	n = 0;
	for(i = 0; i < nrow; i++){
		r = rows[i];
		if(r->hist.sum > 0 || hascall(r)){
			rows[n++] = r;
			continue;
		}
		free(r->key);
		free(r->label);
		free(r->cmd);
		free(r);
	}
	nrow = n;
	qsort(rows, nrow, sizeof rows[0], rowcmp);
	qsort(calls, ncall, sizeof calls[0], callcmp);
}

int
matches(Row *r)
{
	int i;

	if(filter[0] == 0 || cistrstr(r->label, filter) != nil)
		return 1;
	for(i = 0; i < ncall; i++)
		if(calls[i]->row == r && shown(calls[i])
		&& cistrstr(calls[i]->cmd, filter) != nil)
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
		if(r->ncall == 0 && r->hist.sum == 0 || !matches(r))
			continue;
		addline(r, nil, &r->open);
		if(!r->open)
			continue;
		for(j = 0; j < ncall; j++)
			if(calls[j]->row == r && shown(calls[j]))
				addline(r, calls[j], &r->open);
	}
}

/*
 * drawing
 */

/*
 * The strip goes up a sixth for each ten times more, from 100
 * bytes to 100 megabytes a second.
 */
int
stripheight(long v, int ht)
{
	int h;

	if(v <= 0)
		return 0;
	h = ht*log10(v/100.)/6;
	if(h < 1)
		return 1;
	if(h > ht)
		return ht;
	return h;
}

void
setcolumns(void)
{
	int em;

	em = stringwidth(font, "0");
	countx = listr.max.x - em;
	farx = listr.min.x + em;
	if(counted){
		inx = listr.min.x + 5*em;
		outx = inx + 6*em;
		stripx = outx + 2*em;
		farx = stripx;
		if(stripw > 0)
			farx += Nhist*stripw + 2*em;
	}
	programx = 0;
	if(procdir[0] != 0)
		programx = farx + (countx-farx)*11/20;
}

int
orderat(int x)
{
	if(counted && x < inx+stringwidth(font, "0"))
		return Byin;
	if(counted && x < farx)
		return Byout;
	if(x >= countx-stringwidth(font, "calls"))
		return Bycount;
	if(programx > 0 && x >= programx)
		return Byprogram;
	return Byfar;
}

void
drawrate(int x, int y, Image *col, long v)
{
	char buf[32];

	if(v < 1000)
		snprint(buf, sizeof buf, "%ld", v);
	else if(v < 10*1000)
		snprint(buf, sizeof buf, "%.1fK", v/1e3);
	else if(v < 1000*1000)
		snprint(buf, sizeof buf, "%ldK", v/1000);
	else if(v < 10*1000*1000)
		snprint(buf, sizeof buf, "%.1fM", v/1e6);
	else
		snprint(buf, sizeof buf, "%ldM", v/1000000);
	rtext(x, y, col, buf);
}

/* the columns before the far end */
void
drawrates(long in, long out, Hist *h, Image *col, Image *line, int y)
{
	if(!counted)
		return;
	if(nsample > 1){
		drawrate(inx, y, col, in);
		drawrate(outx, y, col, out);
	}
	if(stripw > 0)
		drawstrip(h, line, y);
}

/* the far end, or a connection, and the program */
void
drawnames(int x, int y, Image *col, char *far, char *program)
{
	int em, maxx;

	em = stringwidth(font, "0");
	maxx = countx - 8*em;
	if(programx == 0){
		text(x, y, maxx, col, far);
		return;
	}
	text(x, y, programx-em, col, far);
	text(programx, y, maxx, col, program);
}

void
drawrow(Row *r, int y)
{
	Image *col, *line;

	col = colour(DText);
	line = colour(DOutlinehi);
	if(r->stalled)
		col = line = colour(DAlert);
	else if(r->ncall == 0)
		col = colour(DTextdim);

	drawrates(r->inrate, r->outrate, &r->hist, col, line, y);
	drawnames(farx, y, col, r->label, r->cmd);
	if(r->stalled)
		rtext(countx, y, col, "stalled");
	else if(r->ncall > 0)
		drawnum(countx, y, col, r->ncall);
}

void
drawcall(Call *c, int y)
{
	Image *col;
	char far[64], program[256], buf[32];

	col = colour(DTextdim);
	drawrates(c->inrate, c->outrate, &c->hist, col, colour(DOutlinehi), y);
	snprint(far, sizeof far, "%s/%d %s", c->proto, c->n, c->live? c->state: "over");
	program[0] = 0;
	if(c->pid == 0)
		strcpy(program, "kernel");
	if(c->pid > 0)
		snprint(program, sizeof program, "%d %s", c->pid, c->cmd);
	drawnames(farx+2*stringwidth(font, "0"), y, col, far, program);
	if(c->live && c->delay >= 0){
		snprint(buf, sizeof buf, "%d ms", c->delay);
		rtext(countx, y, col, buf);
	}
}

void
drawline(Line *l, int y)
{
	if(l->sub != nil)
		drawcall(l->sub, y);
	else
		drawrow(l->row, y);
}

void
drawhead(int y)
{
	Image *col;

	if(counted){
		drawlabel(Byin, inx, y, "in");
		drawlabel(Byout, outx, y, "out");
		if(stripw > 0)
			drawstriplabel(y, farx);
	}
	if(!drawname(Byfar, farx, y, "far end"))
		return;
	if(programx > 0){
		col = colour(DTextdim);
		if(order == Byprogram)
			col = colour(DText);
		text(programx, y, countx, col, "program");
	}
	drawlabel(Bycount, countx, y, "calls");
}

/*
 * acting on a line
 */

void
hang(Call *c)
{
	char name[128];
	int fd;

	snprint(name, sizeof name, "%s/%s/%d/ctl", netdir, c->proto, c->n);
	fd = open(name, OWRITE);
	if(fd < 0 || hangup(fd) < 0)
		snprint(message, sizeof message, "hangup: %r");
	close(fd);
}

/* the Ethernet that packets of c go through, in name, or 0 */
int
ethernet(Call *c, char *name, int nname)
{
	Dir *d;
	char file[128], buf[4096], *f[4], *p;
	int found, i, n;

	n = readdir(netdir, "ipifc", &d);
	found = 0;
	for(i = 0; i < n && !found; i++){
		if(d[i].name[0] < '0' || d[i].name[0] > '9')
			continue;
		snprint(file, sizeof file, "%s/ipifc/%s/status", netdir, d[i].name);
		readfile(file, buf, sizeof buf);
		snprint(file, sizeof file, "\t%s ", c->laddr);
		if(strstr(buf, file) == nil)
			continue;
		if(tokenize(buf, f, nelem(f)) < 2)
			continue;
		p = strrchr(f[1], '/');
		if(p == nil || strncmp(p, "/ether", 6) != 0)
			continue;
		snprint(name, nname, "%s%s", netdir, p);
		found = 1;
	}
	if(n >= 0)
		free(d);
	return found;
}

/* c alone, or all between its far end and the service */
void
snoopy(Call *c, int one)
{
	char ether[128], ports[64], cmd[512], *ip;

	if(!ethernet(c, ether, sizeof ether)){
		snprint(message, sizeof message, "snoopy: it goes through no Ethernet");
		return;
	}
	ports[0] = 0;
	if(strcmp(c->proto, "tcp") == 0 || strcmp(c->proto, "udp") == 0){
		snprint(ports, sizeof ports, "(sd=%s)", c->in? c->lport: c->rport);
		if(one && !nobody(c->raddr))
			snprint(ports, sizeof ports, "(sd=%s && sd=%s)", c->lport, c->rport);
	}
	ip = "ip";
	if(strchr(c->laddr, ':') != nil)
		ip = "ip6";
	if(nobody(c->raddr))
		snprint(cmd, sizeof cmd, "window -m snoopy -f '%s(%s%s)' %s",
			ip, c->proto, ports, ether);
	else
		snprint(cmd, sizeof cmd, "window -m snoopy -f '%s(sd=%s && %s%s)' %s",
			ip, c->raddr, c->proto, ports, ether);
	run(cmd);
}

void
act(Line *l)
{
	Row *r;
	Call *c;
	int i;

	r = l->row;
	c = l->sub;
	if(verb == Snoopy){
		for(i = 0; c == nil && i < ncall; i++)
			if(calls[i]->row == r)
				c = calls[i];
		if(c != nil)
			snoopy(c, l->sub != nil);
		return;
	}
	for(i = 0; i < ncall; i++){
		if(calls[i]->row != r || !calls[i]->live || !shown(calls[i]))
			continue;
		if(c != nil && calls[i] != c)
			continue;
		if(calls[i]->pid == 0){		/* it could be our root */
			snprint(message, sizeof message, "hangup: that is mounted; use unmount");
			continue;
		}
		hang(calls[i]);
	}
}

void
usage(void)
{
	fprint(2, "usage: nettop [-n] [-T sleepsecs] [netmtpt]\n");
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
	case 'n':
		numeric = 1;
		break;
	default:
		usage();
	}ARGEND
	if(argc > 1)
		usage();
	if(argc == 1)
		netdir = argv[0];
	findproc();
	rowsmain("nettop");
}
