#include <u.h>
#include <libc.h>
#include <thread.h>
#include <draw.h>
#include "dat.h"
#include "fns.h"

char *segname;
int segrclose;
Region *mmap;
int ctlfd, regsfd, regsrawfd, mapfd, waitfd;
Channel *sleepch, *notifch;
enum { MSEC = 1000*1000, MinSleep = MSEC, SleeperPoll = 2000*MSEC } ;
int getexit, state, debug;
typedef struct VmxNotif VmxNotif;
struct VmxNotif {
	void (*f)(void *);
	void *arg;
};

int mainstacksize = 65536;

void *
emalloc(ulong sz)
{
	void *v;
	
	v = malloc(sz);
	if(v == nil)
		sysfatal("malloc: %r");
	memset(v, 0, sz);
	setmalloctag(v, getcallerpc(&sz));
	return v;
}

void
vmerror(char *fmt, ...)
{
	Fmt f;
	char buf[256];
	va_list arg;
	
	fmtfdinit(&f, 2, buf, sizeof buf);
	va_start(arg, fmt);
	fmtvprint(&f, fmt, arg);
	va_end(arg);
	fmtprint(&f, "\n");
	fmtfdflush(&f);
}

int
ctl(char *fmt, ...)
{
	va_list va;
	int rc;
	
	char *s;

	/* one write per message: vfprint would split long ones */
	va_start(va, fmt);
	s = vsmprint(fmt, va);
	va_end(va);
	if(s == nil)
		return -1;
	rc = write(ctlfd, s, strlen(s));
	free(s);
	return rc;
}

void
modregion(Region *r)
{
	if(r->segname == nil){
		if(fprint(mapfd, "--- wb %#ullx %#ullx\n", (uvlong)r->start, (uvlong)r->end) < 0)
			vmerror("updating memory map: %r");
	}else
		if(fprint(mapfd, "%c%c%c wb %#ullx %#ullx %s %#ullx\n",
			(r->type & REGR) != 0 ? 'r' : '-',
			(r->type & REGW) != 0 ? 'w' : '-',
			(r->type & REGX) != 0 ? 'x' : '-',
			(uvlong)r->start, (uvlong)r->end, r->segname, (uvlong)r->segoff) < 0)
			vmerror("updating memory map: %r");
}

static void rcinit(void);

static void
vmxsetup(void)
{
	static char buf[128];
	static char name[128];
	int rc;
	
	ctlfd = open("#X/clone", ORDWR|ORCLOSE);
	if(ctlfd < 0) sysfatal("open: %r");
	rc = read(ctlfd, name, sizeof(name) - 1);
	if(rc < 0) sysfatal("read: %r");
	name[rc] = 0;
	if(segname == nil){
		segname = smprint("vm.%s", name);
		segrclose = ORCLOSE;
	}
	
	snprint(buf, sizeof(buf), "#X/%s/regs", name);
	regsfd = open(buf, ORDWR);
	if(regsfd < 0) sysfatal("open: %r");

	snprint(buf, sizeof(buf), "#X/%s/regsraw", name);
	regsrawfd = open(buf, ORDWR);
	if(regsrawfd < 0) sysfatal("open: %r");
	rcinit();
	
	snprint(buf, sizeof(buf), "#X/%s/map", name);
	mapfd = open(buf, OWRITE|OTRUNC);
	if(mapfd < 0) sysfatal("open: %r");
	
	snprint(buf, sizeof(buf), "#X/%s/wait", name);
	waitfd = open(buf, OREAD);
	if(waitfd < 0) sysfatal("open: %r");
}

/*
 * A cache of the guest's registers while it is stopped.  Register i is at
 * offset 8*i in regsraw; the names come from regs, once.  Exits mostly
 * need only the first rcngpr, pc to r15, and reading and writing those
 * is cheap; the others are left alone until one of them is asked for.
 */
enum { RCENT = 128 };
static char *rcname[RCENT];
static uvlong rcval[RCENT];
static uchar rcvalid[RCENT], rcdirty[RCENT];
static int rcn, rcngpr;

static void
rcinit(void)
{
	static char buf[4096];
	char *p, *q;
	int rc;

	rc = pread(regsfd, buf, sizeof(buf) - 1, 0);
	if(rc < 0) sysfatal("rcinit: pread: %r");
	buf[rc] = 0;
	for(p = buf; q = strchr(p, '\n'), q != nil; p = q + 1){
		*q = 0;
		if(rcn >= RCENT) sysfatal("rcinit: too many registers");
		rcname[rcn] = p;
		p = strchr(p, ' ');
		if(p == nil) sysfatal("rcinit: bad register list");
		*p = 0;
		if(rcngpr == 0 && strcmp(rcname[rcn], "gdtrbase") == 0)
			rcngpr = rcn;
		rcn++;
	}
}

static int
rclookup(char *n)
{
	int i;

	for(i = 0; i < rcn; i++)
		if(rcname[i][0] == n[0] && strcmp(n, rcname[i]) == 0)
			return i;
	sysfatal("unknown register %s", n);
}

/* write back the changed registers from i up to n, in as few writes as the valid ones allow */
static void
rcwrite(int i, int n)
{
	int j, e;

	for(; i < n; i = e){
		e = i + 1;
		if(!rcdirty[i])
			continue;
		for(j = e; j < n && rcvalid[j]; j++)
			if(rcdirty[j])
				e = j + 1;
		if(pwrite(regsrawfd, rcval + i, (e - i) * 8, i * 8) != (e - i) * 8)
			sysfatal("rcwrite: %s: %r", rcname[i]);
		memset(rcdirty + i, 0, e - i);
	}
}

static void
rcload(int i)
{
	uvlong buf[RCENT];
	int n;

	if(i < rcngpr)
		n = rcngpr;
	else{
		/* some registers depend on others */
		rcwrite(rcngpr, rcn);
		memset(rcvalid + rcngpr, 0, rcn - rcngpr);
		n = rcn;
	}
	if(pread(regsrawfd, buf, n * 8, 0) != n * 8)
		sysfatal("rcload: pread: %r");
	for(i = 0; i < n; i++)
		if(!rcvalid[i]){
			rcval[i] = buf[i];
			rcvalid[i] = 1;
		}
}

/* the guest ran: only what is still to be written holds */
void
rcforget(void)
{
	memmove(rcvalid, rcdirty, rcn);
}

uvlong
rget(char *reg)
{
	int i;

	i = rclookup(reg);
	if(!rcvalid[i])
		rcload(i);
	return rcval[i];
}

void
rpoke(char *reg, uvlong val, int clean)
{
	int i;

	i = rclookup(reg);
	if(rcvalid[i] && rcval[i] == val)
		return;
	rcval[i] = val;
	rcvalid[i] = 1;
	if(!clean)
		rcdirty[i] = 1;
}

uvlong
rgetsz(char *reg, int sz)
{
	switch(sz){
	case 1: return (u8int)rget(reg);
	case 2: return (u16int)rget(reg);
	case 4: return (u32int)rget(reg);
	case 8: return rget(reg);
	default:
		vmerror("invalid size operand for rgetsz");
		assert(0);
		return 0;
	}
}

void
rsetsz(char *reg, uvlong val, int sz)
{
	switch(sz){
	case 1: rset(reg, (u8int)val | rget(reg) & ~0xffULL); break;
	case 2: rset(reg, (u16int)val | rget(reg) & ~0xffffULL); break;
	case 4: rset(reg, (u32int)val); break;
	case 8: rset(reg, val); break;
	default:
		vmerror("invalid size operand for rsetsz");
		assert(0);
	}
}

Region *
mkregion(u64int pa, u64int end, int type)
{
	Region *r, *s, **rp;

	r = emalloc(sizeof(Region));
	if(end < pa) sysfatal("end of region %p before start of region %#p", (void*)end, (void*)pa);
	if((pa & BY2PG-1) != 0 || (end & BY2PG-1) != 0) sysfatal("address %#p not page aligned", (void*)pa);
	r->start = pa;
	r->end = end;
	r->type = type;
	for(s = mmap; s != nil; s = s->next)
		if(!(pa < s->start && end < s->end || pa >= s->start && pa >= s->end))
			sysfatal("region %#p-%#p overlaps region %#p-%#p", (void*)pa, (void*)end, (void*)s->start, (void*)s->end);
	for(rp = &mmap; (*rp) != nil && (*rp)->start < end; rp = &(*rp)->next)
		;
	r->next = *rp;
	*rp = r;
	return r;
}

Region *
regptr(u64int addr)
{
	Region *r;

	for(r = mmap; r != nil; r = r->next)
		if(addr >= r->start && addr < r->end)
			return r;
	return nil;
}

void *
gptr(u64int addr, u64int len)
{
	Region *r;

	if(addr + len < addr)
		return nil;
	for(r = mmap; r != nil; r = r->next)
		if(addr >= r->start && addr < r->end){
			if(addr + len > r->end)
				return nil;
			return (uchar *) r->v + (addr - r->start);
		}
	return nil;
}

uintptr
gpa(void *v)
{
	Region *r;

	for(r = mmap; r != nil; r = r->next)
		if(v >= r->v && v < r->ve)
			return (uchar *) v - (uchar *) r->v + r->start;
	return -1;
}

uintptr
gavail(void *v)
{
	Region *r;
	
	for(r = mmap; r != nil; r = r->next)
		if(v >= r->v && v < r->ve)
			return (uchar *) r->ve - (uchar *) v;
	return 0;
}

void *
gend(void *v)
{
	return (u8int *) v + gavail(v);
}

static void
mksegment(char *sn)
{
	uintptr sz;
	int fd;
	Region *r;
	char buf[256];
	u8int *gmem, *p;

	sz = BY2PG; /* temporary page */
	sz += 256*1024; /* vga */
	for(r = mmap; r != nil; r = r->next){
		if((r->type & REGALLOC) == 0)
			continue;
		r->segname = sn;
		if(sz + (r->end - r->start) < sz)
			sysfatal("out of address space");
		sz += r->end - r->start;
	}
	gmem = segattach(0, sn, nil, sz);
	if(gmem == (void*)-1){
		snprint(buf, sizeof(buf), "#g/%s", sn);
		fd = create(buf, OREAD|segrclose, DMDIR | 0777);
		if(fd < 0) sysfatal("create: %r");
		snprint(buf, sizeof(buf), "#g/%s/ctl", sn);
		fd = open(buf, OWRITE|OTRUNC);
		if(fd < 0) sysfatal("open: %r");
		snprint(buf, sizeof(buf), "va %#ullx %#ullx sticky", 0x10000000ULL, (uvlong)sz);
		if(write(fd, buf, strlen(buf)) < 0) sysfatal("write: %r");
		close(fd);
		gmem = segattach(0, sn, nil, sz);
		if(gmem == (void*)-1) sysfatal("segattach: %r");
	}else{
		memset(gmem, 0, sz > 1<<24 ? 1<<24 : sz);
	}
	p = gmem;
	for(r = mmap; r != nil; r = r->next){
		if(r->segname == nil) continue;
		r->segoff = p - gmem;
		r->v = p;
		p += r->end - r->start;
		r->ve = p;
	}
	/* vga */
	r = regptr(0xa0000);
	r->segoff = p - gmem;
	r->v = p;
	p += 256*1024;
	r->ve = p;

	for(r = mmap; r != nil; r = r->next)
		modregion(r);

}

void
postexc(char *name, vlong code)
{
	if(code >= 0){
		if(ctl("exc %s,%#ux", name, (u32int)code) < 0)
			sysfatal("ctl(postexc): %r");
	}else
		if(ctl("exc %s", name) < 0)
			sysfatal("ctl(postexc): %r");
}

void
launch(void)
{
	rcwrite(0, rcn);
	rcforget();
	if(write(ctlfd, "go", 2) < 0)
		sysfatal("go: %r");
	getexit++;
}

/*
 * The guest runs in exitproc, while it reads wait, and exitproc handles the
 * exits.  The main proc does timers and notifications.  Whoever touches
 * the machine holds machlock.
 */
static QLock machlock;
static int mainid, exitid;

static void
relaunch(void)
{
	if(getexit == 0 && state == VMRUNNING)
		launch();
}

static void
exitproc(void *)
{
	static char buf[512];
	char *p;
	int rc;

	exitid = threadid();
	threadsetname("exit");
	for(;;){
		rc = read(waitfd, buf, sizeof(buf) - 1);
		if(rc < 0)
			sysfatal("read: %r");
		buf[rc] = 0;
		p = strchr(buf, '\n');
		if(p != nil) *p = 0;
		qlock(&machlock);
		getexit--;
		processexit(buf);
		relaunch();
		qunlock(&machlock);
	}
}

uvlong tscbase;	/* the host's TSC when the guest's was 0 */
vlong timerevent = -1;
Lock timerlock;
int timerid;

static void
sleeperproc(void *)
{
	vlong then, now, dt, adj;

	timerid = threadid();
	timerevent = nanosec() + SleeperPoll;
	unlock(&timerlock);
	threadsetname("sleeper");
	adj = 0;
	for(;;){
		lock(&timerlock);
		then = timerevent;
		now = nanosec();
		if(then <= now) timerevent = now + SleeperPoll;
		unlock(&timerlock);
		if(then > now){
			dt = then - now;
			if(dt+adj >= MinSleep){
				sleep((dt + adj) / MSEC);
				continue;
			}
			adj = dt;
		}

		sendul(sleepch, 0);
	}
}

/*
 * A file server may drop an exclusive-use (DMEXCL) lock on a file
 * that sees no reads or writes for a while (cwfs: 5 minutes), and
 * then fails the holder's next access.  Read once a minute from every
 * such disk image so an idle guest keeps its lock.  The read is at the
 * end of the file: a mount cache (mount -C) holds nothing there, so the
 * read reaches the file server, which renews the lock and returns 0 bytes.
 */
enum { Nkeep = 8, Keepms = 60*1000 };
static int keepfd[Nkeep];
static vlong keepoff[Nkeep];
static int nkeep;

static void
keepproc(void *)
{
	int i;
	uchar b;

	threadsetname("keeplock");
	for(;;){
		sleep(Keepms);
		for(i = 0; i < nkeep; i++)
			if(pread(keepfd[i], &b, 1, keepoff[i]) < 0)
				vmerror("keeplock: %r");
	}
}

void
keeplock(int fd)
{
	Dir *d;

	d = dirfstat(fd);
	if(d == nil)
		return;
	if((d->mode & DMEXCL) != 0 && nkeep < Nkeep){
		keepfd[nkeep] = fd;
		keepoff[nkeep++] = d->length;
		if(nkeep == 1)
			proccreate(keepproc, nil, 4096);
	}
	free(d);
}

static void
runloop(void)
{
	ulong ul;
	VmxNotif notif;

	lock(&timerlock);
	qlock(&machlock);
	proccreate(exitproc, nil, mainstacksize);
	proccreate(sleeperproc, nil, 4096);
	launch();
	qunlock(&machlock);
	for(;;){
		enum {
			SLEEP,
			NOTIF,
		};
		Alt a[] = {
			[SLEEP] {sleepch, &ul, CHANRCV},
			[NOTIF] {notifch, &notif, CHANRCV},
			{nil, nil, CHANEND}
		};
		switch(alt(a)){
		case SLEEP:
			qlock(&machlock);
			pitadvance();
			rtcadvance();
			apicadvance();
			hypervadvance();
			break;
		case NOTIF:
			qlock(&machlock);
			notif.f(notif.arg);
			break;
		default:
			continue;
		}
		relaunch();
		qunlock(&machlock);
	}
}

/*
 * Have the main proc call f.  This waits while the queue is full, and the
 * main proc waits for machlock: the caller must hold no lock that exit
 * handling takes.
 */
void
sendnotif(void (*f)(void *), void *arg)
{
	VmxNotif notif = {f, arg};
	
	if(threadid() == mainid || threadid() == exitid)
		f(arg);
	else
		send(notifch, &notif);
}

extern void vgainit(int);
extern void pciinit(void);
extern void pcibusmap(void);
extern void cpuidinit(void);
extern void vgafbparse(char *);
extern void init9p(char *);

int cmdlinen;
char **cmdlinev;
int bootmodn;
char **bootmod;

static uvlong
siparse(char *s)
{
	uvlong l;
	char *p;
	
	l = strtoull(s, &p, 0);
	switch(*p){
	case 'k': case 'K': p++; l *= 1<<10; break;
	case 'm': case 'M': p++; l *= 1<<20; break;
	case 'g': case 'G': p++; l *= 1<<30; break;
	}
	if(*p != 0) sysfatal("invalid argument: %s", s);
	return l;
}

static void
setiodebug(char *s)
{
	char *p;
	int n, m, neg;
	extern u32int iodebug[32];
	
	do{
		if(neg = *s == '!')
			s++;
		n = strtoul(s, &p, 0);
		if(s == p)
no:			sysfatal("invalid iodebug argument (error at %#q)", s);
		if(n >= sizeof(iodebug)*8)
range:			sysfatal("out of iodebug range (0-%#ux)", sizeof(iodebug)*8-1);
		s = p + 1;
		if(*p == '-'){
			m = strtoul(s, &p, 0);
			if(m >= sizeof(iodebug)*8)
				goto range;
			if(s == p || m < n) goto no;
			s = p + 1;
		}else
			m = n;
		for(; n <= m; n++)
			if(neg)
				iodebug[n>>5] &= ~(1<<(n&31));
			else
				iodebug[n>>5] |= 1<<(n&31);
	}while(*p == ',');
	if(*p != 0) goto no;
}

static void
usage(void)
{
	char *blanks, *p;
	
	blanks = strdup(argv0);
	for(p = blanks; *p != 0; p++)
		*p = ' ';
	fprint(2, "usage: %s [ -H ] [ -M mem ] [ -c com1rd[,com1wr] ] [ -C com2rd[,com2r] ] [ -n nic ]\n", argv0);
	fprint(2, "       %s [ -d blockfile ] [ -p [tag!]9p ] [ -m module ] [ -v|-w vga ] [ -9 srv ] kernel [ args ... ]\n", blanks);
	fprint(2, "       %s [ -d blockfile ] [ -v|-w vga ] [ -f name=file ] -b bios\n", blanks);
	threadexitsall("usage");
}

void (*kconfig)(void);

/*
 * The guest reset the machine: this process exits with status
 * "reset" and supervise starts the machine again.
 */
void
vmreset(void)
{
	vmerror("system reset");
	threadexitsall("reset");
}

/*
 * The machine runs in a child process (vmx run again with
 * vmxmachine set); when the guest resets it, a fresh child starts it
 * again, with no devices or memory left
 * over from the last run.  When vmx drew in the window it was
 * started in (-v), that window gets its old size back at the end.
 */
static int
superviseintr(void *, char *msg)
{
	/* the child gets interrupts; keep waiting for it */
	return strcmp(msg, "interrupt") == 0;
}

static void
supervise(int argc, char **argv)
{
	int i, fd, n, takeover;
	char buf[256], st[256], err[ERRMAX], *f[6], *p;
	Waitmsg *w;

	if((p = getenv("vmxmachine")) != nil){
		free(p);
		return;
	}
	takeover = 0;
	/* options only: their arguments do not start with - */
	for(i = 1; i < argc; i++){
		if(argv[i][0] != '-' || argv[i][1] == '-')
			continue;
		for(p = argv[i]+1; *p != 0; p++){
			if(*p == 'w')
				takeover = -1;
			if(*p == 'v' && takeover == 0)
				takeover = 1;
		}
	}
	buf[0] = 0;
	if(takeover > 0 && (fd = open("/dev/wctl", OREAD)) >= 0){
		n = read(fd, st, sizeof(st)-1);
		close(fd);
		if(n > 0){
			st[n] = 0;
			if(tokenize(st, f, nelem(f)) >= 4)
				snprint(buf, sizeof(buf), "resize -r %s %s %s %s", f[0], f[1], f[2], f[3]);
		}
	}
	atnotify(superviseintr, 1);
	for(;;){
		switch(rfork(RFPROC|RFFDG|RFREND|RFENVG)){
		case -1:
			sysfatal("rfork: %r");
		case 0:
			/* a fresh exec: libthread here still has the parent's pid */
			atnotify(superviseintr, 0);
			putenv("vmxmachine", "1");
			exec(argv[0], argv);
			snprint(st, sizeof(st), "/bin/%s", argv[0]);
			exec(st, argv);
			snprint(st, sizeof(st), "/proc/%d/text", getppid());
			exec(st, argv);
			sysfatal("exec: %r");
		}
		while((w = wait()) == nil){
			rerrstr(err, sizeof(err));
			if(strstr(err, "interrupt") == nil)
				break;
		}
		if(w == nil || strstr(w->msg, "reset") == nil)
			break;
		free(w);
	}
	if(buf[0] != 0 && (fd = open("/dev/wctl", OWRITE)) >= 0){
		write(fd, "liveresize", 10);
		write(fd, buf, strlen(buf));
		close(fd);
	}
	exits(w == nil ? "wait" : w->msg);
}

void
threadmain(int argc, char **argv)
{
	static int (*edev[16])(char *);
	static char *edevt[nelem(edev)];
	static char *edevaux[nelem(edev)];
	static int edevn;
	static uvlong gmemsz = 64*1024*1024;
	static char *srvname;
	extern uintptr fbsz, fbaddr;
	int newwin = 0;
	int i;

	supervise(argc, argv);
	quotefmtinstall();
	mainid = threadid();
	cpuidinit();
	sleepch = chancreate(sizeof(ulong), 32);
	notifch = chancreate(sizeof(VmxNotif), 16);

	ARGBEGIN {
	case 'm':
		bootmod = realloc(bootmod, (bootmodn + 1) * sizeof(char *));
		bootmod[bootmodn++] = strdup(EARGF(usage()));
		break;
	case 's':
		segname = strdup(EARGF(usage()));
		segrclose = 0;
		break;
	case 'c':
		uartinit(0, EARGF(usage()));
		break;
	case 'C':
		uartinit(1, EARGF(usage()));
		break;
	case 'n':
		assert(edevn < nelem(edev));
		edevaux[edevn] = strdup(EARGF(usage()));
		if(strncmp(edevaux[edevn], "rtl8139:", 8) == 0){
			edevaux[edevn] += 8;
			edev[edevn] = mkrtl8139;
			edevt[edevn] = "rtl8139 network";
		}else{
			edev[edevn] = mkvionet;
			edevt[edevn] = "virtio network";
		}
		edevn++;
		break;
	case 'd':
		assert(edevn < nelem(edev));
		edevaux[edevn] = strdup(EARGF(usage()));
		if(strncmp(edevaux[edevn], "ide:", 4) == 0){
			edevaux[edevn] += 4;
			edev[edevn] = mkideblk;
			edevt[edevn] = "ide block";
		}else if(strncmp(edevaux[edevn], "cd:", 3) == 0){
			edevaux[edevn] += 3;
			edev[edevn] = mkidecd;
			edevt[edevn] = "ide cd-rom";
		}else{
			edev[edevn] = mkvioblk;
			edevt[edevn] = "virtio block";
		}
		edevn++;
		break;
	case 'p':
		assert(edevn < nelem(edev));
		edevaux[edevn] = strdup(EARGF(usage()));
		edev[edevn] = mkvio9p;
		edevt[edevn] = "virtio 9p";
		edevn++;
		break;
	case 'b':
		biosfile = strdup(EARGF(usage()));
		break;
	case 'f':
		fwcfgfile(EARGF(usage()));
		break;
	case 'D':
		debug++;
		break;
	case 'M':
		gmemsz = siparse(EARGF(usage()));
		if(gmemsz != (uintptr) gmemsz) sysfatal("too much memory for address space");
		break;
	case 'w':
		newwin = 1;
	case 'v':
		vgafbparse(EARGF(usage()));
		break;
	case '9':
		if(srvname != nil) usage();
		srvname = EARGF(usage());
		break;
	case 'H':
		hyperv = 1;
		break;
	case L'ι':
		setiodebug(EARGF(usage()));
		break;
	default:
		usage();
	} ARGEND;
	if(biosfile != nil){
		if(argc != 0) usage();
	}else{
		if(argc < 1) usage();
		cmdlinen = argc - 1;
		cmdlinev = argv + 1;
	}
	
	if(gmemsz < 1<<20) sysfatal("640 KB of RAM is not enough for everyone");
	mkregion(0, 0xa0000, REGALLOC|REGFREE|REGRWX);
	mkregion(0xa0000, 0xc0000, REGALLOC|REGRWX);
	mkregion(0xc0000, 0x100000, REGALLOC|REGRES|REGRWX);
	if(fbsz != 0 && fbaddr < gmemsz){
		mkregion(0x100000, fbaddr, REGALLOC|REGFREE|REGRWX);
		mkregion(fbaddr + fbsz, gmemsz, REGALLOC|REGFREE|REGRWX);
	}else
		mkregion(0x100000, gmemsz, REGALLOC|REGFREE|REGRWX);
	if(fbsz != 0){
		if(fbaddr < 1<<20) sysfatal("framebuffer must not be within first 1 MB");
		if(fbaddr != (u32int) fbaddr || (u32int)(fbaddr+fbsz) < fbaddr) sysfatal("framebuffer must be within first 4 GB");
		mkregion(fbaddr, fbaddr+fbsz, REGALLOC|REGRWX);
	}
	if(biosfile != nil)
		biosregions();
	apicinit();
	vmxsetup();
	/*
	 * The guest's TSC has to go on while we handle an exit:
	 * the timers it is measured against do.
	 */
	cycles(&tscbase);
	rset("tscoffset", -tscbase);
	hypervinit();
	mksegment(segname);
	if(biosfile != nil)
		loadbios();
	else
		loadkernel(argv[0]);
	pciinit();

	vgainit(newwin);
	for(i = 0; i < edevn; i++)
		if(edev[i](edevaux[i]) < 0)
			sysfatal("%s: %r", edevt[i]);

	pcibusmap();
	
	if(srvname != nil) init9p(srvname);
	if(kconfig != nil) kconfig();
	runloop();
	exits(nil);
}
