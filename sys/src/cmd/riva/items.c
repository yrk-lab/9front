#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <cursor.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <fcall.h>
#include "dat.h"
#include "fns.h"

/*
 * The bar's items left of the clock, right to left: the power
 * button, the battery and
 * a wifi mark (each only if there is one), the keyboard layout,
 * and little load graphs, which button 3 adds and drops with the
 * menu of stats(1).  A proc samples them every second.  The clock's
 * month calendar is here too.
 */

enum
{
	Nhist	= 128,		/* samples kept, a pixel each; the newest shown */
	Sample	= 1000,		/* ms */
	Opwid	= 5,		/* strlen("add  ") */
};

/* stats(1)'s button 3 menu, word for word */
static char *graphstr[] = {
	"add  battery ",
	"add  context ",
	"add  ether   ",
	"add  ethererr",
	"add  etherin ",
	"add  etherout",
	"add  etherovf",
	"add  fault   ",
	"add  gpu     ",
	"add  idle    ",
	"add  inintr  ",
	"add  intr    ",
	"add  load    ",
	"add  mem     ",
	"add  swap    ",
	"add  reclaim ",
	"add  kern    ",
	"add  draw    ",
	"add  syscall ",
	"add  tlbmiss ",
	"add  tlbpurge",
	"add  temp    ",
	nil,
};

enum
{
	Gbattery,
	Gcontext,
	Gether,
	Gethererr,
	Getherin,
	Getherout,
	Getherovf,
	Gfault,
	Ggpu,
	Gidle,
	Ginintr,
	Gintr,
	Gload,
	Gmem,
	Gswap,
	Greclaim,
	Gkern,
	Gdraw,
	Gsyscall,
	Gtlbmiss,
	Gtlbpurge,
	Gtemp,
	Ngraph,
	Gvideo = Ngraph,	/* not in the menu: a second line in gpu's */
};

typedef struct Graph Graph;
struct Graph
{
	int	on;		/* 0, or when it was added: the bar's order */
	uvlong	v[Nhist];	/* newest last */
	uvlong	max;		/* 0: the biggest of v */
	Rectangle	r;	/* on the bar */
};

static char	*graphmenustr[Ngraph+1];
static Menu	graphmenu = { graphmenustr };
static Graph	graph[Ngraph+1];
static int	graphseq;

/* a graph shown, at the right end, or not */
static void
graphset(int k, int on)
{
	if(!on)
		graph[k].on = 0;
	else if(!graph[k].on)
		graph[k].on = ++graphseq;
}

/* the graphs shown, in the order they were added */
static int
graphsshown(int *v)
{
	int i, j, n, t;

	n = 0;
	for(i=0; i<Ngraph; i++)
		if(graph[i].on)
			v[n++] = i;
	for(i=1; i<n; i++)
		for(j=i; j>0 && graph[v[j-1]].on > graph[v[j]].on; j--){
			t = v[j];
			v[j] = v[j-1];
			v[j-1] = t;
		}
	return n;
}

/* the sampled state, written by itemproc */
static int	battery = -1;	/* percent, -1 for none */
enum { Bdischarge, Bcharge, Bmains };
static int	batstate;	/* Bdischarge, Bcharge or Bmains */
static int	batmins = -1;	/* to empty or to full, -1 unknown */
static int	batmw = -1;	/* the draw, mW, -1 unknown */
static int	bathealth = -1;	/* full charge of the design, percent */
static Rectangle	batr;

static int	batparse(char*);
static void	popwait(Rectangle);

/*
 * the first wifi card, from its ifstats: the network joined and
 * those seen, newest first, the joined one apart
 */
typedef struct Wnet Wnet;
struct Wnet
{
	char	ssid[33];
	int	lock;		/* the privacy bit of its capabilities */
	int	chan;
	long	age;		/* ms since it was seen */
	int	rssi;		/* its signal in dBm, 0 unknown */
};
enum { Nwnet = 12, Cprivacy = 0x10 };
static Lock	wifilk;
static int	wifiif = -1;	/* the card's etherN, -1 for none */
static char	wifiname[32];	/* its driver, from the kernel's messages */
static int	joined;
static Wnet	wjoin;
static Wnet	wnet[Nwnet];
static int	nwnet;
static Rectangle	wifir;

/* keyboard layouts: /sys/lib/kbmap files; the first is the one at start */
static char	*layouts[8];
static int	nlayout;
static int	layout;
static Rectangle	layoutr;

static Rectangle	clockr;
static Rectangle	powr;

char*
readfile(char *f, char *buf, int n)
{
	int fd, m;

	fd = open(f, OREAD);
	if(fd < 0)
		return nil;
	m = readn(fd, buf, n-1);
	close(fd);
	if(m < 0)
		return nil;
	buf[m] = 0;
	return buf;
}

static void
push(int g, uvlong v, uvlong max)
{
	Graph *p;

	p = &graph[g];
	memmove(p->v, p->v+1, (Nhist-1)*sizeof p->v[0]);
	p->v[Nhist-1] = v;
	p->max = max;
}

/* /dev/swap: "used/max name" lines */
static void
swapline(char *s, char *name, int g)
{
	char *p;
	uvlong v;

	p = strstr(s, name);
	if(p == nil)
		return;
	while(p > s && p[-1] != '\n')
		p--;
	v = strtoull(p, &p, 10);
	if(*p == '/')
		push(g, v, strtoull(p+1, nil, 10));
}

/*
 * the first n numbers in s, words between them skipped, as
 * stats(8)'s readnums; how many there were
 */
static int
nums(char *s, uvlong *a, int n)
{
	int i;

	for(i=0; i<n; i++){
		while(*s != 0 && (*s < '0' || *s > '9'))
			s++;
		if(*s == 0)
			break;
		a[i] = strtoull(s, &s, 10);
	}
	return i;
}

/*
 * The graphs read and scale as stats(8)'s of the same name, a
 * second apart: its sources, its deltas and its tops (see
 * stats.c's ...val functions), a value over the top at the top.
 */
static void
sample(int ncpu)
{
	static uvlong prev[10], prevg[3], preve[9];
	static int first = 1, firste = 1;
	uvlong g[3], et[9], ea[9];
	uvlong st[10], a[10];
	static char buf[8192];
	char *p, *e, *f[12], name[64];
	int i, n, nf, fd;
	Dir *dir;
	static int dg[] = { Gcontext, Gintr, Gsyscall, Gfault, Gtlbmiss, Gtlbpurge };
	uvlong dmax[] = {
		Sample*ncpu,		/* context */
		Sample*ncpu*10,		/* intr */
		Sample*ncpu,		/* syscall */
		Sample*ncpu,		/* fault */
		(Sample/1000)*10*ncpu,	/* tlbmiss */
		(Sample/1000)*10*ncpu,	/* tlbpurge */
	};

	memset(st, 0, sizeof st);
	if(readfile("/dev/sysstat", buf, sizeof buf) != nil){
		p = buf;
		for(n=0; n<ncpu; n++){
			e = strchr(p, '\n');
			if(e == nil)
				break;
			*e = 0;
			nf = tokenize(p, f, nelem(f));
			for(i=0; i<10 && i<nf; i++){
				a[i] = strtoull(f[i], nil, 10);
				st[i] += a[i];
			}
			p = e+1;
		}
		if(!first)
			for(i=0; i<nelem(dg); i++)
				push(dg[i], (st[1+i]-prev[1+i])&0xffffffff, dmax[i]);
		push(Gload, st[7], 1000*ncpu);
		push(Gidle, st[8], 100*ncpu);
		push(Ginintr, st[9], 100*ncpu);
		memmove(prev, st, sizeof prev);
		first = 0;
	}
	if(readfile("/dev/swap", buf, sizeof buf) != nil){
		swapline(buf, " user", Gmem);
		swapline(buf, " swap", Gswap);
		swapline(buf, " reclaim", Greclaim);
		swapline(buf, " kernel malloc", Gkern);
		swapline(buf, " kernel draw", Gdraw);
	}
	/* vgactl's gpubusy line: ns each GPU engine drew; the busier one, and video's apart, as stats(8) */
	if(readfile("/dev/vgactl", buf, sizeof buf) != nil && (p = strstr(buf, "gpubusy ")) != nil){
		/* gpubusy render n blit m video v */
		if((e = strchr(p, '\n')) != nil)
			*e = 0;
		g[0] = g[1] = g[2] = 0;
		nums(p, g, 3);
		if(prevg[0] != 0 || prevg[1] != 0 || prevg[2] != 0){
			/* a count that went back gives 0, not a wrapped huge value */
			a[0] = g[0] > prevg[0]? g[0]-prevg[0] : 0;
			a[1] = g[1] > prevg[1]? g[1]-prevg[1] : 0;
			if(a[1] > a[0])
				a[0] = a[1];
			if(a[0] > Sample*1000000ULL)
				a[0] = Sample*1000000ULL;
			push(Ggpu, a[0], Sample*1000000ULL);
			a[0] = g[2] > prevg[2]? g[2]-prevg[2] : 0;
			if(a[0] > Sample*1000000ULL)
				a[0] = Sample*1000000ULL;
			push(Gvideo, a[0], Sample*1000000ULL);
		}
		prevg[0] = g[0];
		prevg[1] = g[1];
		prevg[2] = g[2];
	}
	/* every /net/ether*'s stats: in, link, out, errors, overflows */
	memset(et, 0, sizeof et);
	n = 0;
	if((fd = open("/net", OREAD)) >= 0){
		nf = dirreadall(fd, &dir);
		close(fd);
		for(i=0; i<nf; i++){
			if(strncmp(dir[i].name, "ether", 5) != 0)
				continue;
			snprint(name, sizeof name, "/net/%s/stats", dir[i].name);
			memset(ea, 0, sizeof ea);
			if(readfile(name, buf, sizeof buf) != nil && nums(buf, ea, nelem(ea)) == nelem(ea)){
				for(fd=0; fd<nelem(et); fd++)
					et[fd] += ea[fd];
				n++;
			}
		}
		if(nf > 0)
			free(dir);
	}
	if(n > 0){
		if(!firste){
			for(i=0; i<nelem(et); i++)
				ea[i] = et[i]-preve[i];
			push(Getherin, ea[0], Sample);
			push(Getherout, ea[2], Sample);
			push(Gether, ea[0]+ea[2], Sample);
			push(Gethererr, ea[3]+ea[4]+ea[5]+ea[6]+ea[7]+ea[8], (Sample/1000)*10);
			push(Getherovf, ea[4]+ea[5], (Sample/1000)*10);
		}
		memmove(preve, et, sizeof preve);
		firste = 0;
	}
	/* the first CPU's temperature, of 100 */
	if(readfile("/dev/cputemp", buf, sizeof buf) != nil
	|| readfile("/mnt/pm/cputemp", buf, sizeof buf) != nil){
		a[0] = 0;
		nums(buf, a, 1);
		if(a[0] == 0xffffffff)
			a[0] = 0;
		push(Gtemp, a[0], 100);
	}
	battery = -1;
	if(readfile("/mnt/acpi/battery", buf, sizeof buf) != nil
	|| readfile("/dev/battery", buf, sizeof buf) != nil){
		battery = batparse(buf);
		push(Gbattery, battery<0? 0 : battery, 100);
	}
}

/*
 * aux/acpi's battery lines, one a battery: percent, unit, capacity,
 * last full, design, warning, low, mV, voltage, design voltage,
 * time to go as hh:mm:ss, state, charge start and stop.  All of
 * them make one battery, as stats(1) adds them up: the charge of
 * the full charge, and the time at the rate they draw together.
 * Whatever is missing stays unknown; /dev/battery has the percent,
 * capacity and full charge, or the percent alone.  The percent, -1
 * for none.
 */
static int
batparse(char *buf)
{
	char *f[16], *l, *nl, *e;
	int nf, n, pct, h, m, s, secs, energy, states;
	vlong cap, full, design, rate, c, fl;

	batstate = Bmains;
	batmins = batmw = bathealth = -1;
	pct = -1;
	n = 0;
	energy = 1;
	states = 0;
	cap = full = design = rate = 0;
	for(l = buf; l != nil && *l != 0; l = nl){
		if((nl = strchr(l, '\n')) != nil)
			*nl++ = 0;
		nf = tokenize(l, f, nelem(f));
		if(nf < 1)
			continue;
		if(n++ == 0){
			pct = strtol(f[0], &e, 10);
			if(e == f[0] || pct < 0 || pct > 100)
				pct = -1;
		}
		if(nf < 3)
			continue;
		if(nf < 12){	/* percent, capacity, full charge */
			cap += atoll(f[1]);
			full += atoll(f[2]);
			continue;
		}
		states = 1;
		c = atoll(f[2]);
		fl = atoll(f[3]);
		cap += c;
		full += fl;
		design += atoll(f[4]);
		if(strcmp(f[1], "mW") != 0 && strcmp(f[1], "mWh") != 0)
			energy = 0;	/* aux/acpi says mW for energy units */
		if(strcmp(f[11], "charging") == 0)
			batstate = Bcharge;
		else if((strcmp(f[11], "discharging") == 0 || strcmp(f[11], "critical") == 0)
		&& batstate != Bcharge)
			batstate = Bdischarge;
		/* its rate from its time: to empty, or to full charging */
		h = strtol(f[10], &e, 10);
		if(*e != ':')
			continue;
		m = strtol(e+1, &e, 10);
		if(*e != ':')
			continue;
		s = strtol(e+1, &e, 10);
		secs = h*3600+m*60+s;
		if(secs > 0)
			rate += (strcmp(f[11], "charging") == 0? fl-c : c)*3600/secs;
	}
	if(n == 0)
		return -1;
	if(full > 0){
		pct = cap*100/full;
		if(pct > 100)
			pct = 100;
	}
	if(!states)
		batstate = Bdischarge;	/* as before: not known */
	if(design > 0 && full > 0)
		bathealth = full*100/design;
	if(rate > 0 && batstate != Bmains){
		batmins = (batstate == Bcharge? full-cap : cap)*60/rate;
		if(energy)
			batmw = rate;
	}
	return pct;
}

/*
 * the wifi mark's coverage, for a bar h high: as drawn on a bar 29
 * high, 26 wide, three quarter arcs about (11, 19.3) of radii 3.4,
 * 6.4 and 9.4, 1.8 wide with round ends, and a dot of radius 1.3
 * at (11, 18.7); all scaled by h/29.  The dot and the inner n arcs
 * only, for a signal's level.
 */
static Image*
wifimask(int h, int n)
{
	static struct { int h, n; Image *m; } mask[8];	/* the bar's and the panel's */
	static int next;
	Image *m;
	uchar *buf;
	double s, cx, cy, dx, dy, l, d, a, e, r;
	int i, w, x, y;

	if(n < 0 || n > 3)
		n = 3;
	for(i=0; i<nelem(mask); i++)
		if(mask[i].m != nil && mask[i].h == h && mask[i].n == n)
			return mask[i].m;
	s = h/29.0;
	w = 26*s + 0.5;
	cx = 11*s;
	cy = 19.3*s;
	buf = emalloc(w*h);
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			dx = x+0.5 - cx;
			dy = cy - (y+0.5);
			l = sqrt(dx*dx + dy*dy);
			/* the dot */
			d = 1.3*s + 0.5 - sqrt(dx*dx + (dy-0.6*s)*(dy-0.6*s));
			a = d;
			for(i=0; i<n; i++){
				r = (3.4+3*i)*s;
				if(dy > 0 && fabs(dx) <= dy)
					d = fabs(l - r);
				else{
					/* past an end: from the nearer end, round */
					e = fabs(dx) - r*0.70710678;
					d = dy - r*0.70710678;
					d = sqrt(e*e + d*d);
				}
				d = 0.9*s + 0.5 - d;
				if(d > a)
					a = d;
			}
			if(a < 0)
				a = 0;
			if(a > 1)
				a = 1;
			buf[y*w+x] = a*255 + 0.5;
		}
	m = allocimage(display, Rect(0, 0, w, h), GREY8, 0, DBlack);
	if(m != nil)
		loadimage(m, m->r, buf, w*h);
	free(buf);
	if(m != nil){
		i = next++ % nelem(mask);
		freeimage(mask[i].m);
		mask[i].h = h;
		mask[i].n = n;
		mask[i].m = m;
	}
	return m;
}

/* the arcs lit for a signal in dBm: all three when it is unknown */
static int
wifilevel(int rssi)
{
	if(rssi == 0 || rssi >= -60)
		return 3;
	if(rssi >= -70)
		return 2;
	if(rssi >= -80)
		return 1;
	return 0;
}

/*
 * a padlock h high, about 3/4 h wide, as a mask: a body with
 * rounded corners and over it a shackle, half a ring; from 4×4
 * samples a pixel
 */
static Image*
lockmask(int h)
{
	static Image *ms[Maxmon];
	static int mhs[Maxmon];
	Image *m;
	uchar *buf;
	double s, px, py, qx, qy, cx, cy, r, l;
	int w, x, y, i, j, n, k;

	k = curmonn();
	m = ms[k];
	if(m != nil && mhs[k] == h)
		return m;
	freeimage(m);
	mhs[k] = h;
	s = h/12.0;
	w = 9*s + 0.5;
	buf = emalloc(w*h);
	cx = w/2.0;
	cy = 5.2*s;
	r = 2.6*s;
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			n = 0;
			for(j=0; j<4; j++)
				for(i=0; i<4; i++){
					px = x + (i+0.5)/4;
					py = y + (j+0.5)/4;
					/* the body, the lower 6.4 of the 12, corners of 1.2 */
					qx = fabs(px-cx) - (cx-1.2*s);
					qy = fabs(py-8.8*s) - 2.0*s;
					if(qx < 0)
						qx = 0;
					if(qy < 0)
						qy = 0;
					if(qx*qx + qy*qy <= 1.44*s*s){
						n++;
						continue;
					}
					/* the shackle: a ring 1.4 wide, its upper half, then straight down */
					l = sqrt((px-cx)*(px-cx) + (py-cy)*(py-cy));
					if(py > cy)
						l = fabs(px-cx);
					if(py < 7*s && fabs(l-r) <= 0.7*s)
						n++;
				}
			buf[y*w+x] = n*255/16;
		}
	m = allocimage(display, Rect(0, 0, w, h), GREY8, 0, DBlack);
	if(m != nil)
		loadimage(m, m->r, buf, w*h);
	free(buf);
	ms[k] = m;
	return m;
}

/* the driver of etherN, from the kernel's "#lN: type: ..." */
static void
wifidriver(int n)
{
	static char buf[16*1024];
	char tag[16], *p, *e;

	snprint(wifiname, sizeof wifiname, "wifi");
	if(readfile("/dev/kmesg", buf, sizeof buf) == nil)
		return;
	snprint(tag, sizeof tag, "#l%d: ", n);
	if((p = strstr(buf, tag)) == nil)
		return;
	p += strlen(tag);
	if((e = strchr(p, ':')) == nil || e-p >= sizeof wifiname)
		return;
	memmove(wifiname, p, e-p);
	wifiname[e-p] = 0;
}

/* the ssid of a node: line, from its rest */
static void
ssidof(char *d, char *s)
{
	char *e;

	while(*s == ' ')
		s++;
	if((e = strchr(s, '\n')) == nil)
		e = s+strlen(s);
	if(e-s > 32)
		e = s+32;
	memmove(d, s, e-s);
	d[e-s] = 0;
}

/*
 * the first etherN with wifi in its ifstats: "essid:", "status:" and
 * "bssid:" for the network, and a "node: bssid cap ms channel dBm
 * ssid" line for each one seen, the dBm 0 when the driver gives none
 */
static void
wifi(void)
{
	static char buf[8192];
	char name[64], bssid[16], ssid[33], *p, *s;
	Wnet w, net[Nwnet], join;
	int i, j, n, card, isjoined;
	ulong cap;

	card = -1;
	for(i=0; i<4; i++){
		snprint(name, sizeof name, "/net/ether%d/ifstats", i);
		if(readfile(name, buf, sizeof buf) != nil && strstr(buf, "essid:") != nil){
			card = i;
			break;
		}
	}
	n = 0;
	isjoined = 0;
	memset(&join, 0, sizeof join);
	bssid[0] = 0;
	for(p=buf; card >= 0 && *p; p = s+1){
		if(strncmp(p, "essid:", 6) == 0)
			ssidof(join.ssid, p+6);
		else if(strncmp(p, "status: associated", 18) == 0)
			isjoined = 1;
		else if(strncmp(p, "bssid: ", 7) == 0)
			snprint(bssid, sizeof bssid, "%.12s", p+7);
		else if(strncmp(p, "brsne:", 6) == 0)
			join.lock = 1;
		else if(strncmp(p, "node: ", 6) == 0){
			memset(&w, 0, sizeof w);
			s = p+6;
			cap = strtoul(s+12, &s, 16);
			w.lock = (cap & Cprivacy) != 0;
			w.age = strtol(s, &s, 10);
			w.chan = strtol(s, &s, 10);
			w.rssi = strtol(s, &s, 10);
			ssidof(ssid, s);
			snprint(w.ssid, sizeof w.ssid, "%s", ssid);
			if(strncmp(p+6, bssid, 12) == 0){
				join.chan = w.chan;
				join.lock |= w.lock;
				join.rssi = w.rssi;
			}
			/* one line a name, the newest; none for hidden ones */
			if(w.ssid[0] == 0)
				goto next;
			for(i=0; i<n; i++)
				if(strcmp(net[i].ssid, w.ssid) == 0)
					break;
			if(i < n){
				if(net[i].age <= w.age)
					goto next;
				memmove(&net[i], &net[i+1], (n-i-1)*sizeof net[0]);
				n--;
			}
			for(i=0; i<n && net[i].age <= w.age; i++)
				;
			if(i == Nwnet)
				goto next;
			if(n == Nwnet)
				n--;
			memmove(&net[i+1], &net[i], (n-i)*sizeof net[0]);
			net[i] = w;
			n++;
		}
	next:
		if((s = strchr(p, '\n')) == nil)
			break;
	}
	/* the joined one apart */
	for(i=j=0; i<n; i++)
		if(!isjoined || strcmp(net[i].ssid, join.ssid) != 0)
			net[j++] = net[i];
	lock(&wifilk);
	if(card != wifiif && card >= 0)
		wifidriver(card);
	wifiif = card;
	joined = isjoined && join.ssid[0] != 0;
	wjoin = join;
	memmove(wnet, net, j*sizeof net[0]);
	nwnet = j;
	unlock(&wifilk);
}

static void
itemproc(void*)
{
	static char buf[8192];
	int ncpu;
	char *p;

	threadsetname("itemproc");
	ncpu = 0;
	if(readfile("/dev/sysstat", buf, sizeof buf) != nil)
		for(p=buf; (p = strchr(p, '\n')) != nil; p++)
			ncpu++;
	if(ncpu == 0)
		ncpu = 1;
	for(;;){
		if(!quiet){
			sample(ncpu);
			wifi();
			barchanged();
		}
		sleep(Sample);
	}
}

void
iteminit(void)
{
	int i;

	for(i=0; i<Ngraph; i++)
		graphmenustr[i] = estrdup(graphstr[i]);
	layouts[nlayout++] = estrdup("us");
	layouts[nlayout++] = estrdup("ru");
	graphset(Gload, 1);
	graphset(Gmem, 1);
	proccreate(itemproc, nil, STACK);
	dispinit();
	volinit();
}

/*
 * stats(8)'s colours, a graph the pair stats gives the graph in its
 * place, pale and deep; on the bar a line on each column and under
 * it a fill fading down, each a colour mixed from the dim text. In
 * the dark theme the line is pale and the fill deep, faint; in the
 * light one the line is deep and the fill pale, stronger, as the
 * light back takes more to show
 */
static ulong	hue[] = {
	0xFFAAAAFF, DPalegreygreen, DDarkyellow, DMedgreen, 0x00AAFFFF, 0xCCCCCCFF,
};
static ulong	deep[] = {
	0xBB5D5DFF, DPurpleblue, DYellowgreen, DDarkgreen, 0x0088CCFF, 0x888888FF,
};
static Image	*hint[nelem(hue)], *fade[nelem(hue)];
static int	hintof = -1, fadeht;

/* the mix from the dim text and the fade's alpha, top and bottom, in % */
static int	look[2][4] = {
	/* line, fill, top, bottom */
	{ 0x70, 0x70, 85, 8 },	/* dark */
	{ 0xC0, 0xA0, 100, 35 },	/* light */
};

static void
hintcols(int ht)
{
	uchar *buf;
	ulong c, line, fill;
	int i, y, a, *k;

	if(hintof == theme && fadeht == ht)
		return;
	k = look[theme != 0];
	buf = emalloc(4*ht);
	for(i=0; i<nelem(hue); i++){
		line = theme == 0? hue[i] : deep[i];
		fill = theme == 0? deep[i] : hue[i];
		c = mixcol(rolecol(DTextdim), line, k[0], 0xFF);
		freeimage(hint[i]);
		hint[i] = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, c);
		freeimage(fade[i]);
		fade[i] = allocimage(display, Rect(0, 0, 1, ht), RGBA32, 0, DTransparent);
		if(fade[i] == nil)
			continue;
		/* from top to bottom alpha, premultiplied */
		c = mixcol(rolecol(DTextdim), fill, k[1], 0xFF);
		for(y=0; y<ht; y++){
			a = 0xFF*(k[2] - (k[2]-k[3])*y/(ht>1? ht-1 : 1))/100;
			buf[4*y] = a;	/* RGBA32: a, b, g, r */
			buf[4*y+1] = (c>>8 & 0xFF)*a/0xFF;
			buf[4*y+2] = (c>>16 & 0xFF)*a/0xFF;
			buf[4*y+3] = (c>>24 & 0xFF)*a/0xFF;
		}
		loadimage(fade[i], fade[i]->r, buf, 4*ht);
	}
	free(buf);
	hintof = theme;
	fadeht = ht;
}

/* a row n long, a quarter at its left up to all at 2/5 of it: the oldest samples fade, as stats' */
static Image*
agemask(int n)
{
	static Image *m;
	static int mlen;
	uchar *buf;
	int i, k;

	if(m != nil && mlen == n)
		return m;
	freeimage(m);
	m = nil;
	if(n <= 0)
		return nil;
	m = allocimage(display, Rect(0, 0, n, 1), GREY8, 1, DWhite);
	if(m == nil)
		return nil;
	buf = emalloc(n);
	k = 2*n/5;
	for(i=0; i<n; i++)
		buf[i] = i < k? 0xFF*(k+3*i)/(4*k) : 0xFF;
	loadimage(m, m->r, buf, n);
	free(buf);
	mlen = n;
	return m;
}

/* g's samples in r: as stats, a line from each value to the next, a fill under it or not */
static void
drawline(Image *b, Graph *g, Rectangle r, int col, int fill)
{
	Image *age;
	uvlong max, v;
	int i, h, n, x, ph, y0, y1;

	max = g->max;
	if(max == 0)
		for(i=0; i<Nhist; i++)
			if(g->v[i] > max)
				max = g->v[i];
	if(max == 0)
		max = 1;
	n = Dx(r);
	if(n > Nhist)
		n = Nhist;
	age = agemask(n);
	ph = -1;
	for(i=0; i<n; i++){
		v = g->v[Nhist-n+i];
		h = v * Dy(r) / max;
		if(h == 0 && v > 0)
			h = 1;
		if(h > Dy(r))
			h = Dy(r);
		if(ph < 0)
			ph = h;
		x = r.max.x-n+i;
		y0 = r.max.y - (h > ph? h : ph) - 1;
		y1 = r.max.y - (h < ph? h : ph);
		if(y0 < r.min.y)
			y0 = r.min.y;
		if(y1 > r.max.y)
			y1 = r.max.y;
		if(fill && fade[col] != nil && y1 < r.max.y)
			gendraw(b, Rect(x, y1, x+1, r.max.y), fade[col], Pt(0, y1-r.min.y), age, Pt(i, 0));
		/* one without a fill is seen only where it is over 0 */
		if(y0 < y1 && (fill || h > 0 || ph > 0))
			gendraw(b, Rect(x, y0, x+1, y1), hint[col] != nil? hint[col] : role[DTextdim], ZP, age, Pt(i, 0));
		ph = h;
	}
}

static void
drawgraph(Image *b, Graph *g, Rectangle r, int col)
{
	static Image *faint;
	static int faintof = -1;
	char name[16], *e;

	draw(b, r, role[DTextdim], role[DHint], ZP);
	/* its name under the samples, faint, as a watermark */
	if(faintof != theme){
		freeimage(faint);
		faint = allocimage(display, Rect(0, 0, 1, 1), RGBA32, 1, setalpha(rolecol(DTextdim), 0x60));
		faintof = theme;
	}
	snprint(name, sizeof name, "%s", graphstr[g-graph]+Opwid);
	for(e = name+strlen(name); e > name && e[-1] == ' '; e--)
		e[-1] = 0;
	if(faint != nil)
		string(b, Pt((r.min.x+r.max.x-stringwidth(font, name))/2, (r.min.y+r.max.y-font->height)/2),
			faint, ZP, font, name);
	drawline(b, g, r, col, 1);
	if(g == &graph[Ggpu])
		drawline(b, &graph[Gvideo], r, col == 4? 0 : 4, 0);	/* blue, or on blue red */
}

static char*
layoutname(void)
{
	static char buf[8];
	char *p;

	if(strcmp(layouts[layout], "us") == 0 || strcmp(layouts[layout], "uk") == 0)
		return "en";
	snprint(buf, sizeof buf, "%.2s", layouts[layout]);
	for(p=buf; *p; p++)
		if(*p >= 'A' && *p <= 'Z')
			*p += 'a'-'A';
	return buf;
}

/* the signed distance from (x, y) to a box about (cx, cy), half w by h, corners of radius r */
double
boxdist(double x, double y, double cx, double cy, double w, double h, double r)
{
	double qx, qy, o, i;

	qx = fabs(x-cx) - (w-r);
	qy = fabs(y-cy) - (h-r);
	i = qx > qy? qx : qy;
	if(i > 0)
		i = 0;
	if(qx < 0)
		qx = 0;
	if(qy < 0)
		qy = 0;
	o = sqrt(qx*qx + qy*qy);
	return o + i - r;
}

/* the signed distance from (x, y) to the polygon of n points p, x then y */
double
polydist(double x, double y, double *p, int n)
{
	double d, ex, ey, wx, wy, t, s;
	int i, j, a, b, c;

	d = (x-p[0])*(x-p[0]) + (y-p[1])*(y-p[1]);
	s = 1;
	for(i=0, j=n-1; i<n; j=i, i++){
		ex = p[2*j]-p[2*i];
		ey = p[2*j+1]-p[2*i+1];
		wx = x-p[2*i];
		wy = y-p[2*i+1];
		t = (wx*ex + wy*ey)/(ex*ex + ey*ey);
		if(t < 0)
			t = 0;
		if(t > 1)
			t = 1;
		wx -= ex*t;
		wy -= ey*t;
		if(wx*wx + wy*wy < d)
			d = wx*wx + wy*wy;
		a = y >= p[2*i+1];
		b = y < p[2*j+1];
		c = ex*(y-p[2*i+1]) > ey*(x-p[2*i]);
		if(a && b && c || !a && !b && !c)
			s = -s;
	}
	return s*sqrt(d);
}

/* coverage from a signed distance, in pixels */
double
cover(double d)
{
	d = 0.5 - d;
	if(d < 0)
		return 0;
	if(d > 1)
		return 1;
	return d;
}

/*
 * the battery's two masks, for a bar h high, the body's left at 0:
 * the icon's colour and the bolt's.  As drawn on a bar 29 high: a
 * body 25 by 14, corners of 3.5, an outline 1.5 wide; a nub 1 to
 * its right, 2 by 7, its outer corners of 1.5; the charge filled
 * in 2.75 from the body's edge, corners of 1.  Charging, a bolt
 * over it, a halo of 1.5 round it cut out; on mains, a plug cut out
 * of the fill and drawn where the fill is not.  Bolt and plug as
 * drawn on a body 12 high, scaled by 14/12 about its middle.
 */
static Image*
batmask(int h, int pc, int state, Image **bolt)
{
	typedef struct Bat Bat;
	struct Bat
	{
		int	h, pc, state;
		Image	*m, *bolt;
	};
	static Bat bats[Maxmon];
	Bat *t;
	Image *m, *mb;
	static double pbolt[] = {
		1.6, -7,  -3.2, 0.8,  -0.2, 0.8,  -1.6, 7,  3.2, -0.8,  0.2, -0.8,
	};
	double s, k, p[nelem(pbolt)], px, py, cx, cy, x0, y0, xl, ink, d, fill, pl, bd, a;
	uchar *buf, *bbuf;
	int i, w, x, y;

	t = &bats[curmonn()];
	if(t->m != nil && t->h == h && t->pc == pc && t->state == state){
		*bolt = t->bolt;
		return t->m;
	}
	freeimage(t->m);
	freeimage(t->bolt);
	mb = nil;
	t->h = h;
	t->pc = pc;
	t->state = state;
	s = h/29.0;
	k = s*14/12;
	w = 28*s + 1;
	x0 = 0;
	y0 = floor((h-14*s)/2 + 0.5);
	cx = x0 + 12.5*s;
	cy = y0 + 7*s;
	for(i=0; i<nelem(pbolt); i += 2){
		p[i] = cx + pbolt[i]*k;
		p[i+1] = cy + pbolt[i+1]*k;
	}
	/* the charge's right */
	xl = x0+2.75*s + (25-5.5)*s*pc/100;
	if(pc > 0 && xl < x0+4.25*s)
		xl = x0+4.25*s;
	buf = emalloc(w*h);
	bbuf = emalloc(w*h);
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			px = x+0.5;
			py = y+0.5;
			/* the outline */
			d = boxdist(px, py, cx, cy, 12.5*s, 7*s, 3.5*s);
			ink = cover(fabs(d + 0.75*s) - 0.75*s);
			/* the nub, round outside, square at the body */
			d = boxdist(px, py, x0+27*s, cy, 1*s, 3.5*s, 1.5*s);
			a = boxdist(px, py, x0+26.5*s, cy, 0.5*s, 3.5*s, 0);
			if(a < d)
				d = a;
			if(cover(d) > ink)
				ink = cover(d);
			/* the charge */
			d = boxdist(px, py, cx, cy, 9.75*s, 4.25*s, 1*s);
			fill = cover(d);
			if(cover(px - xl) < fill)
				fill = cover(px - xl);
			bd = 0;
			switch(state){
			case Bcharge:
				if(fill > ink)
					ink = fill;
				d = polydist(px, py, p, nelem(p)/2) - 0.15*k;
				bd = cover(d);
				ink *= 1 - cover(d - 1.5*s);
				break;
			case Bmains:
				/* the plug: body, prongs and cord */
				d = boxdist(px, py, cx-0.25*k, cy, 2.25*k, 3*k, 1.4*k);
				a = boxdist(px, py, cx+2.75*k, cy-1.35*k, 1.25*k, 0.65*k, 0.5*k);
				if(a < d)
					d = a;
				a = boxdist(px, py, cx+2.75*k, cy+1.35*k, 1.25*k, 0.65*k, 0.5*k);
				if(a < d)
					d = a;
				a = boxdist(px, py, cx-3.75*k, cy, 1.75*k, 0.65*k, 0.5*k);
				if(a < d)
					d = a;
				pl = cover(d);
				a = fill*(1-pl);
				if(pl*(1-fill) > a)
					a = pl*(1-fill);
				if(a > ink)
					ink = a;
				break;
			default:
				if(fill > ink)
					ink = fill;
			}
			buf[y*w+x] = ink*255 + 0.5;
			bbuf[y*w+x] = bd*255 + 0.5;
		}
	m = allocimage(display, Rect(0, 0, w, h), GREY8, 0, DBlack);
	if(m != nil)
		loadimage(m, m->r, buf, w*h);
	if(state == Bcharge){
		mb = allocimage(display, Rect(0, 0, w, h), GREY8, 0, DBlack);
		if(mb != nil)
			loadimage(mb, mb->r, bbuf, w*h);
	}
	free(buf);
	free(bbuf);
	t->m = m;
	t->bolt = mb;
	*bolt = mb;
	return m;
}

/*
 * the power button's mask, for a bar h high: as drawn on a bar 29
 * high, a ring of radius 6, 1.5 wide, open 40 degrees either side
 * of the top, its ends round; a stroke as wide from above the ring
 * down to 1.5 above its middle; the middle 0.75 below the bar's
 */
static Image*
powermask(int h)
{
	static struct { int h; Image *m; } mask[Maxmon];
	static int next;
	Image *m;
	uchar *buf;
	double s, t, rr, ga, cx, cy, dx, dy, l, d, e, ex, ey, ly;
	int i, w, x, y;

	for(i=0; i<nelem(mask); i++)
		if(mask[i].m != nil && mask[i].h == h)
			return mask[i].m;
	s = h/29.0;
	t = 0.75*s;
	rr = 6*s;
	ga = 40*PI/180;
	ex = rr*sin(ga);
	ey = -rr*cos(ga);
	w = 2*(rr+t) + 2.5;
	cx = w/2.0;
	cy = h/2.0 + 0.75*s;
	buf = emalloc(w*h);
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			dx = x+0.5 - cx;
			dy = y+0.5 - cy;
			l = sqrt(dx*dx + dy*dy);
			/* the ring, or past its ends in the gap */
			if(fabs(atan2(dx, -dy)) > ga)
				d = fabs(l - rr) - t;
			else
				d = sqrt((fabs(dx)-ex)*(fabs(dx)-ex) + (dy-ey)*(dy-ey)) - t;
			/* the stroke */
			ly = dy;
			if(ly < -rr-0.5*s)
				ly = -rr-0.5*s;
			if(ly > -1.5*s)
				ly = -1.5*s;
			e = sqrt(dx*dx + (dy-ly)*(dy-ly)) - t;
			if(e < d)
				d = e;
			buf[y*w+x] = cover(d)*255 + 0.5;
		}
	m = allocimage(display, Rect(0, 0, w, h), GREY8, 0, DBlack);
	if(m != nil)
		loadimage(m, m->r, buf, w*h);
	free(buf);
	i = next++ % nelem(mask);
	freeimage(mask[i].m);
	mask[i].h = h;
	mask[i].m = m;
	return m;
}

/*
 * the power button's menu: off, restart, and a fast restart into
 * the kernel file of the one running, /$objtype/ and its name, if
 * there is one to run.  Each asks first as Exit does, with
 * button 1; then fshalt(8) takes riva down and does it.
 */
static void
powermenu(void)
{
	static char *str[4];
	static Menu menu = { str };
	char k[128], cmd[160], *b, *o, *p;
	int n, i;

	n = 0;
	str[n++] = "off";
	str[n++] = "restart";
	k[0] = 0;
	b = getenv("bootfile");
	if((o = getenv("objtype")) == nil)
		o = getenv("cputype");
	if(b != nil && o != nil){
		p = b;
		for(i=0; b[i]; i++)
			if(b[i] == '/' || b[i] == '!')
				p = b+i+1;
		snprint(k, sizeof k, "/%s/%s", o, p);
		/* fshalt -r of a file that will not run leaves a dead machine */
		if(*p != 0 && strchr(k, '\'') == nil && access(k, AEXEC) == 0)
			str[n++] = "fast restart";
		else
			k[0] = 0;
	}
	free(b);
	free(o);
	str[n] = nil;
	/* a second tap anywhere on the button puts the menu away, off under it or not */
	menuaway = powr;
	i = rmenuhit(1, mousectl, &menu, wscreen, 0);
	menuaway = ZR;
	if(i < 0 || !confirmclick(1))
		return;
	switch(i){
	case 0:
		strcpy(cmd, "fshalt");
		break;
	case 1:
		strcpy(cmd, "fshalt -r");
		break;
	default:
		snprint(cmd, sizeof cmd, "fshalt -r '%s'", k);
		break;
	}
	proccreate(initcmd, estrdup(cmd), STACK);
}

/* the battery's panel under its item, in a menu's frame */
static void
batterypanel(void)
{
	Image *c;
	Rectangle r;
	char row[5][2][32], buf[32];
	int i, n, lw, vw, lh, y;

	n = 0;
	if(batmins >= 0){
		strcpy(row[n][0], batstate == Bcharge? "To full" : "Time left");
		snprint(row[n++][1], 32, "%d:%.2d", batmins/60, batmins%60);
	}
	if(batmw >= 0){
		strcpy(row[n][0], "Draw");
		snprint(row[n++][1], 32, "%d.%d W", batmw/1000, batmw%1000/100);
	}
	if(bathealth >= 0){
		strcpy(row[n][0], "Health");
		snprint(row[n++][1], 32, "%d%%", bathealth);
	}
	strcpy(row[n][0], "Source");
	strcpy(row[n++][1], batstate == Bdischarge? "battery" : "mains");
	lw = stringwidth(font, "Time left");
	vw = stringwidth(font, "battery");
	for(i=0; i<n; i++){
		if(stringwidth(font, row[i][0]) > lw)
			lw = stringwidth(font, row[i][0]);
		if(stringwidth(font, row[i][1]) > vw)
			vw = stringwidth(font, row[i][1]);
	}
	lh = font->height+8;
	r = Rect(0, 0, 16+lw+24+vw+16, 6+(n+1)*lh+9+6);
	r = rectaddpt(r, Pt(batr.max.x-Dx(r), curmon->r.min.y+barheight+4));
	if(r.min.x < curmon->r.min.x)
		r = rectaddpt(r, Pt(curmon->r.min.x-r.min.x, 0));
	c = allocwindow(wscreen, r, Refbackup, DNofill);
	if(c == nil)
		return;
	compmark(c, Kshadow);
	draw(c, r, role[DBackalt], nil, ZP);
	contour(c, r, 8, role[DBackalt]);
	y = r.min.y+6+4;
	string(c, Pt(r.min.x+16, y), role[DText], ZP, font, "Battery");
	snprint(buf, sizeof buf, "%d%%", battery);
	string(c, Pt(r.max.x-16-stringwidth(font, buf), y), role[battery < 15 && batstate == Bdischarge? DAlert : DText], ZP, font, buf);
	y += lh;
	draw(c, Rect(r.min.x+10, y, r.max.x-10, y+1), role[DBorder], nil, ZP);
	y += 9-4;
	for(i=0; i<n; i++){
		string(c, Pt(r.min.x+16, y), role[DTextdim], ZP, font, row[i][0]);
		string(c, Pt(r.max.x-16-stringwidth(font, row[i][1]), y), role[DText], ZP, font, row[i][1]);
		y += lh;
	}
	flushimage(display, 1);
	popwait(r);
	freeimage(c);
	flushimage(display, 1);
}

/* the unlit arcs: the dim text two fifths of the way out of the bar */
static Image*
wifioff(void)
{
	static Image *off;
	static ulong offc;
	ulong c;

	c = mixcol(rolecol(DBar), rolecol(DTextdim), 2, 5);
	if(off == nil || offc != c){
		freeimage(off);
		off = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, c);
		offc = c;
	}
	return off;
}

/*
 * a network's row from y in r: its name, its signal's arcs if the
 * driver gives it, a lock if it has one, its channel; off for the
 * unlit arcs
 */
static void
wifirow(Image *c, Rectangle r, int y, Wnet *w, Image *lk, Image *off)
{
	char buf[16];
	Image *m;
	Rectangle a;
	int x;

	string(c, Pt(r.min.x+16, y), role[DText], ZP, font, w->ssid);
	x = r.max.x-16;
	if(w->chan > 0){
		snprint(buf, sizeof buf, "ch %d", w->chan);
		x -= stringwidth(font, "ch 000");
		string(c, Pt(x, y), role[DTextdim], ZP, font, buf);
	}
	if(lk != nil){
		x -= 10+Dx(lk->r);
		if(w->lock)
			draw(c, rectaddpt(lk->r, Pt(x, y+(font->height-Dy(lk->r))/2)), role[DTextdim], lk, ZP);
	}
	/* as on the bar, a row high */
	if(w->rssi != 0 && off != nil && (m = wifimask(font->height+8, 3)) != nil){
		a = rectaddpt(m->r, Pt(x-6-Dx(m->r), y-4));
		draw(c, a, off, m, ZP);
		if((m = wifimask(font->height+8, wifilevel(w->rssi))) != nil)
			draw(c, a, role[DTextdim], m, ZP);
	}
}

/*
 * the wifi panel under its item, in a menu's frame: the card and
 * its interface, the joined network in the current outline, then
 * those seen, newest first
 */
static void
wifipanel(void)
{
	Image *c, *lk, *off, *m;
	Rectangle r, j;
	Wnet join, net[Nwnet];
	char card[32], ifc[16];
	int i, n, isjoined, w, lh, y;

	lock(&wifilk);
	snprint(card, sizeof card, "%s", wifiname);
	snprint(ifc, sizeof ifc, "ether%d", wifiif);
	isjoined = joined;
	join = wjoin;
	n = nwnet;
	memmove(net, wnet, n*sizeof net[0]);
	unlock(&wifilk);

	lh = font->height+8;
	lk = lockmask(font->height*3/4);
	w = stringwidth(font, card)+24+stringwidth(font, ifc);
	for(i=0; i<n+1; i++){
		y = stringwidth(font, i<n? net[i].ssid : join.ssid);
		if(y > w)
			w = y;
	}
	w += 24+(lk != nil? Dx(lk->r)+10 : 0)+stringwidth(font, "ch 000");
	if((m = wifimask(lh, 3)) != nil)
		w += Dx(m->r)+6;
	if(w < 200)
		w = 200;
	r = Rect(0, 0, 16+w+16, 6+lh+9+(isjoined? lh+6 : 0)+(n>0? n : !isjoined)*lh+6);
	r = rectaddpt(r, Pt(wifir.max.x-Dx(r), curmon->r.min.y+barheight+4));
	if(r.min.x < curmon->r.min.x)
		r = rectaddpt(r, Pt(curmon->r.min.x-r.min.x, 0));
	c = allocwindow(wscreen, r, Refbackup, DNofill);
	if(c == nil)
		return;
	/* the unlit arcs as on the bar, out of the panel's colour */
	off = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1,
		mixcol(rolecol(DBackalt), rolecol(DTextdim), 2, 5));
	compmark(c, Kshadow);
	draw(c, r, role[DBackalt], nil, ZP);
	contour(c, r, 8, role[DBackalt]);
	y = r.min.y+6+4;
	string(c, Pt(r.min.x+16, y), role[DText], ZP, font, card);
	string(c, Pt(r.max.x-16-stringwidth(font, ifc), y), role[DTextdim], ZP, font, ifc);
	y += lh;
	draw(c, Rect(r.min.x+10, y, r.max.x-10, y+1), role[DBorder], nil, ZP);
	y += 9-4;
	if(isjoined){
		/* in the current's outline, rounded as a chip */
		j = Rect(r.min.x+8, y-4, r.max.x-8, y-4+lh);
		roundfill(c, j, lh/4, role[DFocus], ZP);
		roundfill(c, insetrect(j, 1), lh/4-1, role[DBackalt], ZP);
		wifirow(c, r, y, &join, lk, off);
		y += lh+6;
	}
	for(i=0; i<n; i++){
		wifirow(c, r, y, &net[i], lk, off);
		y += lh;
	}
	if(n == 0 && !isjoined)
		string(c, Pt(r.min.x+16, y), role[DTextdim], ZP, font, "no networks seen");
	flushimage(display, 1);
	popwait(r);
	freeimage(off);
	freeimage(c);
	flushimage(display, 1);
}

/*
 * draw the items right to left from x, the clock's left; y is the
 * bar's middle; the left end
 */
int
drawitems(Image *b, int x, int, Rectangle clock)
{
	char buf[64], *s;
	int i, k, n, v[Ngraph];
	Rectangle r;
	Image *col, *m, *bolt;

	clockr = clock;
	/* the power button, nearest the clock */
	if((m = powermask(Dy(bar->r))) != nil){
		r = rectaddpt(m->r, Pt(x-Dx(m->r), bar->r.min.y));
		draw(b, r, role[DTextdim], m, ZP);
		powr = Rect(r.min.x-4, bar->r.min.y, r.max.x+4, bar->r.max.y);
		x = r.min.x - 14;
	}
	if(battery >= 0){
		/* low: the fill and the number red, on the battery only */
		col = role[battery < 15 && batstate == Bdischarge? DAlert : DTextdim];
		snprint(buf, sizeof buf, "%d%%", battery);
		batr = Rect(x-stringwidth(font, buf), bar->r.min.y, x, bar->r.max.y);
		x = batr.min.x;
		string(b, Pt(x, bartexty()), col, ZP, font, buf);
		/* the body 6 left of the number, its nub in the gap */
		if((m = batmask(Dy(bar->r), battery, batstate, &bolt)) != nil){
			n = 25*Dy(bar->r)/29;
			r = rectaddpt(m->r, Pt(x-6*Dy(bar->r)/29-n, bar->r.min.y));
			draw(b, r, col, m, ZP);
			if(bolt != nil)
				draw(b, r, role[DGood], bolt, ZP);
			x = r.min.x;
		}
		batr.min.x = x-4;
		x -= 14;
	}
	/*
	 * three arcs and a dot, unlit with no network; joined, the dot
	 * and as many arcs lit as the signal is strong, all of them
	 * with no signal from the driver
	 */
	if(wifiif >= 0 && (m = wifimask(Dy(bar->r), 3)) != nil){
		r = rectaddpt(m->r, Pt(x-4-Dx(m->r), bar->r.min.y));
		draw(b, r, wifioff(), m, ZP);
		if(joined && (m = wifimask(Dy(bar->r), wifilevel(wjoin.rssi))) != nil)
			draw(b, r, role[DTextdim], m, ZP);
		wifir = Rect(r.min.x, bar->r.min.y, r.max.x, bar->r.max.y);
		x = r.min.x - 6;
	}
	x = voldraw(b, x, wifioff());
	x = dispdraw(b, x);
	s = layoutname();
	n = stringwidth(font, s) + 2*(chipht/5);
	if(n < chipht*16/10)
		n = chipht*16/10;
	/* a thin inactive window round it in the band, the name clear of it */
	layoutr = barband(x-n, x);
	chip(b, layoutr);
	string(b, Pt((layoutr.min.x+layoutr.max.x-stringwidth(font, s))/2, bartexty()), role[DTextdim], ZP, font, s);
	x = layoutr.min.x - 14;
	for(k=graphsshown(v)-1; k>=0; k--){
		i = v[k];
		hintcols(Dy(barband(0, 0))-4);
		/* each graph in a thin frame of its own, as the layout's */
		x -= chipht*23/10;
		graph[i].r = barband(x, x+chipht*23/10);
		chip(b, graph[i].r);
		drawgraph(b, &graph[i], insetrect(graph[i].r, 2), k%nelem(hue));
		x -= 4;
	}
	return x - 10;
}

/* the next keyboard layout: its /sys/lib/kbmap file into /dev/kbmap */
static void
nextlayout(void)
{
	char name[64], buf[1024];
	int in, out, n;

	layout = (layout+1) % nlayout;
	snprint(name, sizeof name, "/sys/lib/kbmap/%s", layouts[layout]);
	in = open(name, OREAD);
	if(in < 0){
		fprint(2, "riva: %r\n");
		return;
	}
	out = open("/dev/kbmap", OWRITE);
	if(out >= 0){
		while((n = read(in, buf, sizeof buf)) > 0)
			if(write(out, buf, n) != n){
				fprint(2, "riva: kbmap: %r\n");
				break;
			}
		close(out);
	}
	close(in);
}

static void
graphmenu3(void)
{
	int i, n;

	for(i=0; i<Ngraph; i++)
		memmove(graphmenustr[i], graph[i].on? "drop " : "add  ", Opwid);
	n = rmenuhit(3, mousectl, &graphmenu, wscreen, 0);
	if(n >= 0 && n < Ngraph)
		graphset(n, !graph[n].on);
}

static char *wdays[] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
static char *mnames[] = { "January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December" };

/* the month calendar, dropped under the clock until a click elsewhere or Esc */
static void
calendar(void)
{
	Image *c;
	Rectangle r;
	Tm *tm;
	char buf[64];
	int cw, lh, x, y, d, wd, ndays, mday, mon, year, i;
	static int mlen[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	tm = localtime(time(0));
	mday = tm->mday;
	mon = tm->mon;
	year = tm->year+1900;
	ndays = mlen[mon];
	if(mon == 1 && (year%4 == 0 && (year%100 != 0 || year%400 == 0)))
		ndays = 29;
	wd = (tm->wday - (mday-1)%7 + 7) % 7;	/* of the 1st */
	cw = stringwidth(font, "000");
	lh = font->height+4;
	r = Rect(0, 0, 7*cw+16, 8*lh+16);
	r = rectaddpt(r, Pt(clockr.max.x-Dx(r), curmon->r.min.y+barheight+4));
	if(r.min.x < curmon->r.min.x)
		r = rectaddpt(r, Pt(curmon->r.min.x-r.min.x, 0));
	c = allocwindow(wscreen, r, Refbackup, DNofill);
	if(c == nil)
		return;
	compmark(c, Kshadow);
	draw(c, r, role[DBackalt], nil, ZP);
	border(c, r, 1, role[DBorder], ZP);
	snprint(buf, sizeof buf, "%s %d", mnames[mon], year);
	string(c, Pt(r.min.x+(Dx(r)-stringwidth(font, buf))/2, r.min.y+8), role[DText], ZP, font, buf);
	y = r.min.y+8+lh;
	for(i=0; i<7; i++)
		string(c, Pt(r.min.x+8+i*cw+(cw-stringwidth(font, wdays[i]))/2, y), role[DTextdim], ZP, font, wdays[i]);
	y += lh;
	for(d=1; d<=ndays; d++){
		i = (wd+d-1)%7;
		x = r.min.x+8+i*cw;
		snprint(buf, sizeof buf, "%d", d);
		if(d == mday){
			draw(c, Rect(x, y-1, x+cw-2, y+font->height+1), role[DSelect], nil, ZP);
			border(c, Rect(x, y-1, x+cw-2, y+font->height+1), 1, role[DFocus], ZP);
		}
		string(c, Pt(x+cw-4-stringwidth(font, buf), y), role[DText], ZP, font, buf);
		if(i == 6)
			y += lh;
	}
	flushimage(display, 1);
	popwait(r);
	freeimage(c);
	flushimage(display, 1);
}

/* a panel up in r until a click outside it or Escape */
static void
popwait(Rectangle r)
{
	Channel *k;
	char *s;
	Rune ch;
	Alt alts[3];

	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	for(;;){
		if(alt(alts) == 1){
			ch = 0;
			if(*s == 'c')
				chartorune(&ch, s+1);
			free(s);
			if(ch == Kesc)
				break;
			continue;
		}
		if((mouse->buttons & 1) && !ptinrect(mouse->xy, r))
			break;
	}
	kbdgrab = nil;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	while(mouse->buttons)
		readmouse(mousectl);
}

/* the graph shown on the bar at p, -1 if none */
int
graphat(Point p)
{
	int i;

	for(i=0; i<Ngraph; i++)
		if(graph[i].on && ptinrect(p, graph[i].r))
			return i;
	return -1;
}

/* graph k off the bar, as its menu's drop */
void
graphdrop(int k)
{
	graphset(k, 0);
}

/* a button on the bar at an item: 1 if it was one */
int
itemclick(Mouse *m)
{
	int i;

	if(ptinrect(m->xy, powr)){
		if(m->buttons & 1)
			powermenu();
		return 1;
	}
	if(battery >= 0 && ptinrect(m->xy, batr)){
		if(m->buttons & 1)
			batterypanel();
		return 1;
	}
	if(wifiif >= 0 && ptinrect(m->xy, wifir)){
		if(m->buttons & 1)
			wifipanel();
		return 1;
	}
	if(volat(m->xy)){
		volclick(m);
		return 1;
	}
	if(dispat(m->xy)){
		if(m->buttons & 1)
			dispanel();
		return 1;
	}
	if(ptinrect(m->xy, clockr)){
		if(m->buttons & 1)
			calendar();
		else if(m->buttons & 2){
			clockshort = !clockshort;
			barchanged();
		}
		return 1;
	}
	if(ptinrect(m->xy, layoutr)){
		if(m->buttons & 1){
			nextlayout();
			barchanged();
		}
		return 1;
	}
	for(i=0; i<Ngraph; i++)
		if(graph[i].on && ptinrect(m->xy, graph[i].r)){
			if(m->buttons & 4){
				graphmenu3();
				barchanged();
			}
			return 1;
		}
	return 0;
}

/*
 * The items as files, /dev/wsys/bar/name/ctl.  Reading gives an
 * item's state; writing changes it, for those that can change:
 *	layout	layouts us ru ...	the cycle, from its first
 *		next
 *	load	add temp, drop mem	a graph, by stats(1)'s name
 *	theme	dark, light, toggle
 *	displays	mirror, extend [left|right|above|below], only, panel
 *	brightness	up [n], down [n], set n
 *	volume	up [n], down [n], set n, mute, unmute, toggle, panel
 */
char *baritems[] = {
	[Bbattery]	"battery",
	[Bbrightness]	"brightness",
	[Bclock]	"clock",
	[Bdisplays]	"displays",
	[Blayout]	"layout",
	[Bload]	"load",
	[Btheme]	"theme",
	[Bvolume]	"volume",
	[Bwifi]	"wifi",
	nil
};

/* graph g's name, as in stats(1)'s menu */
static char*
graphname(int g)
{
	static char buf[16];
	char *p;

	snprint(buf, sizeof buf, "%s", graphstr[g]+Opwid);
	if((p = strchr(buf, ' ')) != nil)
		*p = 0;
	return buf;
}

char*
itemread(int i)
{
	Fmt f;
	int k, n, v[Ngraph];
	char *sep;

	fmtstrinit(&f);
	switch(i){
	case Bbattery:
		if(battery >= 0)
			fmtprint(&f, "%d\n", battery);
		break;
	case Bclock:
		fmtprint(&f, "%s%s\n", ctime(time(0)), clockshort? "short" : "long");
		break;
	case Blayout:
		fmtprint(&f, "layouts");
		for(k=0; k<nlayout; k++)
			fmtprint(&f, " %s", layouts[k]);
		fmtprint(&f, "\ncurrent %s\n", layouts[layout]);
		break;
	case Bload:
		sep = "";
		n = graphsshown(v);
		for(k=0; k<n; k++){
			fmtprint(&f, "%s%s", sep, graphname(v[k]));
			sep = " ";
		}
		fmtprint(&f, "\n");
		break;
	case Btheme:
		fmtprint(&f, "%s\n", themes[theme]);
		break;
	case Bdisplays:
		free(fmtstrflush(&f));
		return dispread();
	case Bbrightness:
		free(fmtstrflush(&f));
		return lightread();
	case Bvolume:
		free(fmtstrflush(&f));
		return volread();
	case Bwifi:
		lock(&wifilk);
		if(joined)
			fmtprint(&f, "%s\n", wjoin.ssid);
		unlock(&wifilk);
		break;
	}
	return fmtstrflush(&f);
}

/* change item i as s says: nil, or what went wrong */
char*
itemwrite(int i, char *s)
{
	char *f[nelem(layouts)+2], name[64];
	int nf, k, on;

	nf = tokenize(s, f, nelem(f));
	if(nf == 0)
		return "empty control message";
	switch(i){
	default:
		return "read only";
	case Bdisplays:
		if(nf != 1 && nf != 2)
			return "bad displays control";
		return dispwrite(f[0], nf > 1? f[1] : nil);
	case Bbrightness:
		if(nf > 2)
			return "bad brightness control";
		return lightwrite(f, nf);
	case Bvolume:
		if(nf > 2)
			return "bad volume control";
		return volwrite(f, nf);
	case Bclock:
		if(nf != 1 || strcmp(f[0], "long") != 0 && strcmp(f[0], "short") != 0)
			return "bad clock control";
		clockshort = f[0][0] == 's';
		break;
	case Blayout:
		if(strcmp(f[0], "next") == 0 && nf == 1){
			nextlayout();
			break;
		}
		if(strcmp(f[0], "layouts") != 0 || nf < 2 || nf-1 > nelem(layouts))
			return "bad layout control";
		for(k=1; k<nf; k++){
			snprint(name, sizeof name, "/sys/lib/kbmap/%s", f[k]);
			if(access(name, AREAD) < 0)
				return "no such layout";
		}
		for(k=0; k<nlayout; k++)
			free(layouts[k]);
		for(nlayout=0; nlayout<nf-1; nlayout++)
			layouts[nlayout] = estrdup(f[nlayout+1]);
		layout = nlayout-1;
		nextlayout();	/* to the first */
		break;
	case Bload:
		if(nf != 2 || (on = strcmp(f[0], "add") == 0) == 0 && strcmp(f[0], "drop") != 0)
			return "bad load control";
		for(k=0; k<Ngraph; k++)
			if(strcmp(f[1], graphname(k)) == 0)
				break;
		if(k == Ngraph)
			return "no such graph";
		graphset(k, on);
		break;
	case Btheme:
		for(k=0; themes[k] != nil; k++)
			if(strcmp(f[0], themes[k]) == 0)
				break;
		if(strcmp(f[0], "toggle") == 0)
			k = !theme;
		else if(themes[k] == nil || nf != 1)
			return "bad theme control";
		if(k != theme)
			themeswitch();
		break;
	}
	barchanged();
	return nil;
}
