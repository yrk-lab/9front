#include <u.h>
#include <libc.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>
#include <aml.h>
#include <keyboard.h>

typedef struct Batstat Batstat;
typedef struct Bat Bat;
typedef struct Tbl Tbl;
typedef struct Therm Therm;
typedef struct FACP FACP;

struct Batstat {
	int rate;
	int capacity;
	int state;
	int voltage;
};

struct Bat {
	char *unit;
	void *bst;
	int fullcharge;
	int capacity;
	int capacitywarn;
	int capacitylow;
	int voltage;
	int chargestart;
	int chargestop;
};

struct Tbl {
	uchar sig[4];
	uchar len[4];
	uchar rev;
	uchar csum;
	uchar oemid[6];
	uchar oemtid[8];
	uchar oemrev[4];
	uchar cid[4];
	uchar crev[4];
	uchar data[];
};

struct Therm {
	uint cpus;
	void *tmp;
};

struct FACP {
	int ok;

	uvlong pm1a;
	int pm1aspace;
	int pm1awid;

	uvlong pm1b;
	int pm1bspace;
	int pm1bwid;

	uvlong gpe0;
	ulong gpe0len;
	int gpe0space;
	int gpe0wid;

	uvlong gpe1;
	ulong gpe1len;
	int gpe1space;
	int gpe1wid;

	ulong slpa;
	ulong slpb;

	ulong smicmd;
	int acpienable;
	ulong pm1sts;
	ulong pm1en;
};

enum {
	Tblsz = 4+4+1+1+6+8+4+4+4,

	Temp = 1,
	Battery,
	Pmctl,
	Light,

	PWRBTN = 0x0100,
	SCI_EN = 0x0001,
	SLP_EN = 0x2000,
	SLP_TM = 0x1c00,
};

static int ec, mem, iofd[5], nbats, ntherms, brightkeys, powerkey, lightwait;
static char *uid = "pm", *units[] = {"mW", "mA"};
static Therm therms[16];
static Bat bats[4];
static void *bccs, *bcss;
static void *lightlevel, *lightup, *lightdown;
static int brighter = 0x14, darker = 0x15;	/* the brightness keys' events */
static FACP facp;

static int
enumec(void *dot, void *)
{
	void *p;
	char *id;

	p = amlval(amlwalk(dot, "^_HID"));
	id = amleisaid(p);
	if(id == nil || strcmp(id, "PNP0C09") != 0)
		return 1;
	p = amlwalk(dot, "^_REG");
	if(p != nil)
		amleval(p, "ii", 0x3, 1, nil);

	/*
	 * Fujitsu-Siemens: the controller sets the light by its BRLV,
	 * 0 the darkest and 9 the brightest, which these methods step.
	 */
	if((lightlevel = amlwalk(dot, "^BRLV")) != nil
	&& (lightup = amlwalk(dot, "^_Q90")) != nil
	&& (lightdown = amlwalk(dot, "^_Q91")) != nil){
		brighter = 0x90;
		darker = 0x91;
		brightkeys = 1;
	}else
		lightlevel = nil;
	return 1;
}

static int
getlight(void)
{
	/* the name's field, and what is in it */
	return 10 + 10*amlint(amlval(amlval(lightlevel)));
}

/* percent, or by how much with a sign: at least a level then */
static void
setlight(char *s)
{
	int n, v, w;

	v = getlight()/10;
	n = atoi(s);
	if(*s == '+' || *s == '-'){
		w = n/10;
		if(w == 0 && n != 0)
			w = n > 0 ? 1 : -1;
		w += v;
	}else
		w = (n+5)/10;
	if(w < 1)
		w = 1;
	if(w > 10)
		w = 10;
	for(; v < w; v++)
		amleval(lightup, "", nil);
	for(; v > w; v--)
		amleval(lightdown, "", nil);
}

static int
enumbat(void *dot, void *)
{
	void *p, *r, **rr;
	Bat *b;
	int n;

	if(nbats >= nelem(bats))
		return 1;

	if((p = amlwalk(dot, "^_STA")) == nil)
		return 1;
	if(amleval(p, "", &r) < 0 || (amlint(r)&3) != 3)
		return 1;
	if(amleval(dot, "", &r) < 0) /* _BIF */
		return 1;
	if(r == nil || amltag(r) != 'p' || amllen(r) < 7)
		return 1;

	rr = amlval(r);
	b = &bats[nbats];
	if((n = amlint(rr[0])) >= nelem(units) || n < 0)
		b->unit = "??";
	else
		b->unit = units[n];
	b->capacity = amlint(rr[1]);
	if(b->capacity < 0) /* even though _STA tells it's there */
		return 1;
	b->fullcharge = amlint(rr[2]);
	b->voltage = amlint(rr[4]);
	b->capacitywarn = amlint(rr[5]);
	b->capacitylow = amlint(rr[6]);
	b->chargestart = 0;
	b->chargestop = 100;

	b->bst = amlwalk(dot, "^_BST");
	if(b->bst != nil){
		amltake(b->bst);
		nbats++;
	}

	return 1;
}

static int
enumtmp(void *dot, void *)
{
	void *r, **rr;
	char s[64];
	uint cpus;
	int i, n;

	cpus = 0;
	if(ntherms < nelem(therms) && amleval(dot, "", &r) >= 0 && amllen(r) > 0 && (rr = amlval(r)) != nil){
		for(i = 0; i < amllen(r); i++){
			snprint(s, sizeof(s), "%N", amlval(rr[i]));
			for(n = strlen(s)-1; n > 3; n--){
				if(s[n-2] == 'C' && s[n-1] == 'P' && s[n] == 'U' && s[n+1] >= '0' && s[n+1] <= '9'){
					cpus |= 1 << atoi(&s[n+1]);
					break;
				}
			}
		}
	}

	if(cpus != 0 && (dot = amlwalk(dot, "^_TMP")) != nil){
		therms[ntherms].cpus = cpus;
		therms[ntherms].tmp = dot;
		ntherms++;
	}

	return 1;
}

/* can the display driver set the panel's light? */
static int
lightctl(void)
{
	char buf[2048];
	int fd, n;

	if((fd = open("#v/vgactl", OREAD)) < 0)
		return 0;
	n = read(fd, buf, sizeof(buf)-1);
	close(fd);
	if(n <= 0)
		return 0;
	buf[n] = 0;
	return strstr(buf, "\nbrightness ") != nil;
}

static int
enumtp(void *dot, void *)
{
	void *p, *r;
	char *id;
	int i;
	uvlong v;
	static char *compat[] = { "IBM0068", "LEN0068", "LEN0268" };

	if(ec < 0)
		return 1;

	p = amlval(amlwalk(dot, "^_HID"));
	id = amleisaid(p);

	if(id == nil)
		return 1;

	for(i = 0; i < nelem(compat); i++)
		if(strcmp(id, compat[i]) == 0)
			break;

	if(i >= nelem(compat))
		return 1;

	if((p = amlwalk(dot, "^MHKV")) == nil)
		return 1;
	if(amleval(p, "", &r) < 0)
		return 1;

	switch((uint)amlint(r) >> 8){
	case 2:
		brightkeys = 1;
		break;
	case 1:
		/* the firmware sets the light, but not in ACPI mode */
		lightwait = 1;
		break;
	default:
		return 1;
	}

	if((p = amlwalk(dot, "^BCTG")) != nil){
		for(i = 0; i < nbats; i++){
			if(amleval(p, "i", i+1, &r) < 0)
				continue;
			v = amlint(r);
			if((v & 0x80000000) == 0 && (v & 0x100) != 0)
				bats[i].chargestart = v & 0xff;
		}
		if((bccs = amlwalk(dot, "^BCCS")) != nil)
			amltake(bccs);
	}

	if((p = amlwalk(dot, "^BCSG")) != nil){
		for(i = 0; i < nbats; i++){
			if(amleval(p, "i", i+1, &r) < 0)
				continue;
			v = amlint(r);
			if((v & 0x80000000) == 0 && (v & 0x100) != 0)
				bats[i].chargestop = (v&0xff)!=0?(v&0xff):100;
		}
		if((bcss = amlwalk(dot, "^BCSS")) != nil)
			amltake(bcss);
	}

	return 1;
}

static int
batstat(Bat *b, Batstat *s)
{
	void *r, **rr;

	if(amleval(b->bst, "", &r) < 0)
		return -1;
	if(r == nil || amltag(r) != 'p' || amllen(r) < 4)
		return -1;
	rr = amlval(r);
	s->state = amlint(rr[0]);
	s->rate = amlint(rr[1]);
	s->capacity = amlint(rr[2]);
	s->voltage = amlint(rr[3]);
	return 0;
}

static void
batteryread(char *s, char *e)
{
	int n, x, hh, mm, ss;
	char *state;
	Batstat st;
	Bat *b;

	for(n = 0; n < nbats; n++){
		b = &bats[n];

		state = "unknown";
		ss = x = 0;

		if(batstat(b, &st) == 0){
			if(st.state & 4)
				state = "critical";
			else if(st.state & 1)
				state = "discharging";
			else if(st.state & 2)
				state = "charging";
			if(st.rate > 0 && (st.state & 2) == 0)
				ss = st.capacity * 3600 / st.rate;
			if(bats[n].fullcharge > 0){
				x = st.capacity * 100 / bats[n].fullcharge;
				if(st.rate > 0 && (st.state & 2) != 0)
					ss = (bats[n].fullcharge - st.capacity) * 3600 / st.rate;
			}
		}else{
			memset(&st, 0, sizeof(st));
		}

		hh = ss / 3600;
		ss -= 3600 * (ss / 3600);
		mm = ss / 60;
		ss -= 60 * (ss / 60);
		s = seprint(s, e, "%d %s %d %d %d %d %d %s %d %d %02d:%02d:%02d %s %d %d\n",
			x,
			bats[n].unit, st.capacity, b->fullcharge, b->capacity, b->capacitywarn, b->capacitylow,
			"mV", st.voltage, b->voltage,
			hh, mm, ss,
			state, b->chargestart, b->chargestop
		);
	}
}

static int
tpclampcharge(char *bat, int start, int stop)
{
	int i, s, lo, hi;
	void *r;
	Bat *b;

	if(bcss == nil || bccs == nil){
		werrstr("charge control not supported");
		return -1;
	}
	if(strcmp(bat, "all") == 0){
		lo = 0;
		hi = nbats;
	}else{
		lo = atoi(bat);
		hi = lo + 1;
	}
	if(lo < 0 || lo >= nbats){
		werrstr("battery out of range");
		return -1;
	}
	if(stop < 1 || stop > 100
	|| start < 0 || start > 99
	|| stop < start){
		werrstr("out of range");
		return -1;
	}
	for(i = lo; i < hi; i++){
		b = &bats[i];
		if(b->chargestart != start){
			if(amleval(bccs, "i", ((i + 1) << 8) | start, &r) < 0 || (amlint(r) & 0x80000000) != 0){
				werrstr("charge start");
				return -1;
			}
			b->chargestart = start;
		}
		if(b->chargestop != stop){
			s = (stop < 100) ? stop : 0;
			if(amleval(bcss, "i", ((i + 1) << 8) | s, &r) < 0 || (amlint(r) & 0x80000000) != 0){
				werrstr("charge stop");
				return -1;
			}
			b->chargestop = stop;
		}
	}
	return 0;
}

static void
tmpread(char *s, char *e)
{
	void *er;
	int n, t;

	for(n = 0; n < ntherms; n++){
		t = 2732;
		if(amleval(therms[n].tmp, "", &er) >= 0)
			t = amlint(er);
		s = seprint(s, e, "%d.0\n", (t - 2732)/10);
	}
}

static void
wirecpu0(void)
{
	char buf[32];
	int ctl;

	snprint(buf, sizeof(buf), "/proc/%d/ctl", getpid());
	if((ctl = open(buf, OWRITE)) < 0)
		return;
	write(ctl, "wired 0", 7);
	close(ctl);
}

static ulong
get32(uchar *p)
{
	return p[3]<<24 | p[2]<<16 | p[1]<<8 | p[0];
}

static uvlong
get64(uchar *p)
{
	return ((uvlong)p[7]<<56) | ((uvlong)p[6]<<48)
			| ((uvlong)p[5]<<40) | ((uvlong)p[4]<<32)
			| ((uvlong)p[3]<<24) | ((uvlong)p[2]<<16)
			| ((uvlong)p[1]<<8) | ((uvlong)p[0]);
}

static void
amlwrite(Amlio *io, int addr, int wid, uvlong v)
{
	uchar b[8];

	b[0] = v; b[1] = v >> 8;
	b[2] = v >> 16; b[3] = v >> 24;
	b[4] = v >> 32; b[5] = v >> 40;
	b[6] = v >> 48; b[7] = v >> 56;

	(*io->write)(io, b, 1<<(wid-1), addr);
}

/*
 * Until the system takes over with ACPI mode, the firmware picks up
 * the embedded controller's events itself.
 */
static int
acpimode(void)
{
	uchar b[2];
	int i;

	if(!facp.ok || facp.pm1aspace != IoSpace)
		return -1;
	for(i = 0; i < 100; i++){
		if(pread(iofd[2], b, 2, facp.pm1a) != 2)
			return -1;
		if(b[0] & SCI_EN)
			return 0;
		if(i == 0){
			if(facp.smicmd == 0 || facp.acpienable == 0)
				return -1;
			b[0] = facp.acpienable;
			if(pwrite(iofd[1], b, 1, facp.smicmd) != 1)
				return -1;
		}
		sleep(10);
	}
	return -1;
}

/*
 * Sleep type first, then the enable bit, all else in the register as
 * it was: firmware that traps the enable bit may look at both.
 */
static void
sleepctl(Amlio *io, int wid, int type)
{
	uchar b[8];
	uint v;

	memset(b, 0, sizeof(b));
	(*io->read)(io, b, 1<<(wid-1), 0);
	v = b[0] | b[1]<<8;
	v = (v & ~(SLP_TM|SLP_EN)) | ((type << 10) & SLP_TM);
	amlwrite(io, 0, wid, v);
	amlwrite(io, 0, wid, v | SLP_EN);
}

static int
poweroff(void)
{
	int n;
	uchar b[2];
	void *tts, *pts;
	Amlio ioa, iob;

	if(facp.ok == 0){
		werrstr("no FACP");
		return -1;
	}

	wirecpu0();

	/* some firmware powers off only from ACPI mode */
	acpimode();

	/* The ACPI spec requires we call _TTS and _PTS to prepare
	 * the system to go to _S5 state. If they fail, too bad,
	 * try to go to _S5 state anyway. */
	pts = amlwalk(amlroot, "_PTS");
	if(pts)
		amleval(pts, "i", 5, nil);
	tts = amlwalk(amlroot, "_TTS");
	if(tts)
		amleval(tts, "i", 5, nil);

	/* disable GPEs, or one that is pending starts the machine again */
	ioa.space = facp.gpe0space;
	iob.space = facp.gpe1space;
	ioa.off = facp.gpe0;
	iob.off = facp.gpe1;
	amlmapio(&ioa);
	amlmapio(&iob);

	for(n = 0; facp.gpe0 > 0 && n < facp.gpe0len/2; n += 1<<(facp.gpe0wid-1)){
		amlwrite(&ioa, facp.gpe0len/2 + n, facp.gpe0wid, 0);
		amlwrite(&ioa, n, facp.gpe0wid, ~0);
	}

	for(n = 0; facp.gpe1 > 0 && n < facp.gpe1len/2; n += 1<<(facp.gpe1wid-1)){
		amlwrite(&iob, facp.gpe1len/2 + n, facp.gpe1wid, 0);
		amlwrite(&iob, n, facp.gpe1wid, ~0);
	}

	/* what woke the machine before */
	if(facp.pm1sts != 0 && facp.pm1aspace == IoSpace){
		b[0] = b[1] = 0xff;
		pwrite(iofd[2], b, 2, facp.pm1sts);
	}

	ioa.space = facp.pm1aspace;
	iob.space = facp.pm1bspace;
	ioa.off = facp.pm1a;
	iob.off = facp.pm1b;
	amlmapio(&ioa);
	if(facp.pm1b != 0)
		amlmapio(&iob);

	sleepctl(&ioa, facp.pm1awid, facp.slpa);
	if(facp.pm1b != 0)
		sleepctl(&iob, facp.pm1bwid, facp.slpb);
	sleep(100);

	/*
	 * The SetSystemSleeping() example from the ACPI spec 
	 * writes the same value in both registers. But Linux/BSD
	 * write distinct values from the _Sx package (like the
	 * code above). The _S5 package on a HP DC5700 is
	 * Package(0x2){0x0, 0x7} and writing SLP_TYPa of 0 to
	 * PM1a_CNT_BLK seems to have no effect but 0x7 seems
	 * to work fine. So trying the following as a last effort.
	 */

	facp.slpa |= facp.slpb;
	sleepctl(&ioa, facp.pm1awid, facp.slpa);
	if(facp.pm1b != 0)
		sleepctl(&iob, facp.pm1bwid, facp.slpa);
	sleep(100);

	werrstr("acpi failed");
	return -1;
}

static void
pmctlread(char *s, char *e)
{
	USED(s, e);
}

static void
fsread(Req *r)
{
	char msg[512], *s, *e;
	void *aux;

	s = msg;
	e = s + sizeof(msg);
	*s = 0;
	aux = r->fid->file->aux;
	if(r->ifcall.offset == 0){
		if(aux == (void*)Temp)
			tmpread(s, e);
		else if(aux == (void*)Battery)
			batteryread(s, e);
		else if(aux == (void*)Pmctl)
			pmctlread(s, e);
		else if(aux == (void*)Light)
			snprint(msg, sizeof(msg), "lcd %d\n", getlight());
	}

	readstr(r, msg);
	respond(r, nil);
}

static void
fswrite(Req *r)
{
	char msg[256], *f[4];
	void *aux;
	int nf;

	snprint(msg, sizeof(msg), "%.*s",
		utfnlen((char*)r->ifcall.data, r->ifcall.count), (char*)r->ifcall.data);
	nf = tokenize(msg, f, nelem(f));
	aux = r->fid->file->aux;
	if(aux == (void*)Pmctl){
		if(nf == 2 && strcmp(f[0], "power") == 0 && strcmp(f[1], "off") == 0){
			if(poweroff() < 0){
				 /* should not go any further here */
				responderror(r);
				return;
			}
		}else if(nf == 4 && strcmp(f[0], "charge") == 0){
			if(tpclampcharge(f[1], atoi(f[2]), atoi(f[3])) < 0){
				responderror(r);
				return;
			}
		}else{
			respond(r, "invalid ctl message");
			return;
		}
	}else if(aux == (void*)Light){
		if(nf != 2 || strcmp(f[0], "lcd") != 0){
			respond(r, "invalid ctl message");
			return;
		}
		setlight(f[1]);
	}
	r->ofcall.count = r->ifcall.count;
	respond(r, nil);
}

static void
sendkey(int fd, Rune r)
{
	char buf[16];
	int n;

	/* down and up */
	n = snprint(buf, sizeof(buf), "r%C", r) + 1;
	write(fd, buf, n);
	buf[0] = 'R';
	write(fd, buf, n);
}

/*
 * Thinkpads report the brightness keys as events of the embedded
 * controller, not as scan codes: make keys of them. Before about 2016
 * (version 2 of their hot key interface) the firmware takes them and
 * sets the light, until ACPI mode.
 */
static void
ecproc(void *a)
{
	char buf[16];
	int fd, kfd, n;

	threadsetname("ecproc");
	kfd = (int)(uintptr)a;
	if((fd = open("/dev/ecevent", OREAD)) < 0
	&& (fd = open("#P/ecevent", OREAD)) < 0)
		threadexits(nil);
	while((n = read(fd, buf, sizeof(buf)-1)) > 0){
		buf[n] = 0;
		n = strtol(buf, nil, 16);
		if(n == brighter)
			sendkey(kfd, Kbrtup);
		else if(n == darker)
			sendkey(kfd, Kbrtdn);
	}
	threadexits(nil);
}

/*
 * In ACPI mode the power button only sets a status bit: make a key
 * of that too.  A one written clears the bit.  Some machines set it
 * only while the button is enabled.
 */
static void
powerproc(void *a)
{
	uchar b[2];
	int kfd, first;

	threadsetname("powerproc");
	kfd = (int)(uintptr)a;
	if(facp.pm1en != facp.pm1sts && pread(iofd[2], b, 2, facp.pm1en) == 2){
		b[1] |= PWRBTN>>8;
		pwrite(iofd[2], b, 2, facp.pm1en);
	}
	for(first = 1; pread(iofd[2], b, 2, facp.pm1sts) == 2; first = 0){
		if(b[1] & PWRBTN>>8){
			b[0] = 0;
			b[1] = PWRBTN>>8;
			if(pwrite(iofd[2], b, 2, facp.pm1sts) != 2)
				break;
			/* what was there at the start is an old press */
			if(!first)
				sendkey(kfd, Kpower);
		}
		sleep(250);
	}
	threadexits(nil);
}

static void
buttonproc(void *)
{
	int fd, i;

	threadsetname("buttonproc");
	/* the display may be set up only after this has started */
	for(i = 0; lightwait && i < 120; i++){
		if(lightctl()){
			brightkeys = 1;
			break;
		}
		sleep(1000);
	}
	if(!brightkeys && !powerkey)
		return;
	if((fd = open("/dev/kbdin", OWRITE)) < 0)
		return;
	if(acpimode() < 0){
		close(fd);
		return;
	}
	if(brightkeys)
		proccreate(ecproc, (void*)(uintptr)fd, 8192);
	if(facp.pm1sts != 0)
		proccreate(powerproc, (void*)(uintptr)fd, 8192);
}

static void
usage(void)
{
	fprint(2, "usage: aux/acpi [-DHbp] [-m mountpoint] [-s service]\n");
	exits("usage");
}

static Srv fs = {
	.read = fsread,
	.write = fswrite,
};



void
threadmain(int argc, char **argv)
{
	char *mtpt, *srv;
	void *r, **rr;
	int fd, n, l, halt;
	Tbl *t;

	mtpt = "/dev";
	srv = nil;
	halt = 0;
	ARGBEGIN{
	case 'D':
		chatty9p = 1;
		break;
	case 'b':
		powerkey = 1;
		break;
	case 'm':
		mtpt = EARGF(usage());
		break;
	case 's':
		srv = EARGF(usage());
		break;
	case 'p':
		amldebug++;
		break;
	case 'H':
		halt = 1;
		break;
	default:
		usage();
	}ARGEND

	if((ec = open("/dev/ec", ORDWR)) < 0)
		ec = open("#P/ec", ORDWR);
	if((mem = open("/dev/acpimem", ORDWR)) < 0)
		mem = open("#P/acpimem", ORDWR);
	if((iofd[1] = open("/dev/iob", ORDWR)) < 0)
		if((iofd[1] = open("#P/iob", ORDWR)) < 0)
			goto fail;
	if((iofd[2] = open("/dev/iow", ORDWR)) < 0)
		if((iofd[2] = open("#P/iow", ORDWR)) < 0)
			goto fail;
	if((iofd[4] = open("/dev/iol", ORDWR)) < 0)
		if((iofd[4] = open("#P/iol", ORDWR)) < 0)
			goto fail;
	if((fd = open("/dev/acpitbls", OREAD)) < 0)
		if((fd = open("#P/acpitbls", OREAD)) < 0)
			goto fail;

	amlinit();
	for(;;){
		t = emalloc9p(sizeof(*t));
		if((n = readn(fd, t, Tblsz)) <= 0){
			free(t);
			break;
		}
		if(n != Tblsz)
			goto fail;
		l = get32(t->len);
		if(l < Tblsz)
			goto fail;
		l -= Tblsz;
		t = erealloc9p(t, sizeof(*t) + l);
		if(readn(fd, t->data, l) != l)
			goto fail;
		if(memcmp("DSDT", t->sig, 4) == 0){
			amlintmask = (~0ULL) >> (t->rev <= 1)*32;
			/* amlload keeps pointers from t, so don't free it */
			amlload(t->data, l);
		}else if(memcmp("SSDT", t->sig, 4) == 0){
			/* amlload keeps pointers from t, so don't free it */
			amlload(t->data, l);
		}else if(memcmp("FACP", t->sig, 4) == 0){
			facp.ok = 1;
			facp.pm1sts = get32(((uchar*)t) + 56);
			facp.pm1en = facp.pm1sts + *(((uchar*)t) + 88)/2;
			facp.smicmd = get32(((uchar*)t) + 48);
			facp.acpienable = *(((uchar*)t) + 52);
			if(t->rev >= 3) {
				/* try the ACPI 2.0 method */
				facp.pm1aspace = *(((uchar*)t) + 172);
				facp.pm1awid = *(((uchar*)t) + 175);
				facp.pm1a = get64(((uchar*)t) + 176);

				facp.pm1bspace = *(((uchar*)t) + 184);
				facp.pm1bwid = *(((uchar*)t) + 187);
				facp.pm1b = get64(((uchar*)t) + 188);

				facp.gpe0space = *(((uchar*)t) + 220);
				facp.gpe0wid = *(((uchar*)t) + 223);
				facp.gpe0 = get64(((uchar*)t) + 224);
				facp.gpe0len = *(((uchar*)t) + 92);

				facp.gpe1space = *(((uchar*)t) + 232);
				facp.gpe1wid = *(((uchar*)t) + 235);
				facp.gpe1 = get64(((uchar*)t) + 236);
				facp.gpe1len = *(((uchar*)t) + 93);
			}

			/* fall back to the ACPI 1.0 io port method */
			if(facp.pm1a == 0 || facp.pm1awid == 0) {
				facp.pm1aspace = IoSpace;
				facp.pm1awid = 2;
				facp.pm1a = get32(((uchar*)t) + 64);
			}

			if(facp.pm1b == 0 || facp.pm1bwid == 0) {
				facp.pm1bspace = IoSpace;
				facp.pm1bwid = 2;
				facp.pm1b = get32(((uchar*)t) + 68);
			}

			if(facp.gpe0 == 0 || facp.gpe0wid == 0) {
				facp.gpe0space = IoSpace;
				facp.gpe0wid = 2;
				facp.gpe0 = get32(((uchar*)t) + 80);
				facp.gpe0len = *(((uchar*)t) + 92);
			}

			if(facp.gpe1 == 0 || facp.gpe1wid == 0) {
				facp.gpe1space = IoSpace;
				facp.gpe1wid = 2;
				facp.gpe1 = get32(((uchar*)t) + 84);
				facp.gpe1len = *(((uchar*)t) + 93);
			}
			free(t);
		}else{
			free(t);
		}
	}
	if(amleval(amlwalk(amlroot, "_S5"), "", &r) >= 0 && amltag(r) == 'p' && amllen(r) >= 2){
		rr = amlval(r);
		facp.slpa = amlint(rr[0]);
		facp.slpb = amlint(rr[1]);
	}
	close(fd);

	if(halt && poweroff() < 0)
		sysfatal("%r");

	amlenum(amlroot, "_HID", enumec, nil);
	amlenum(amlroot, "_BIF", enumbat, nil);
	amlenum(amlroot, "_PSL", enumtmp, nil);
	amlenum(amlroot, "_HID", enumtp, nil);

	fs.tree = alloctree(uid, uid, DMDIR|0555, nil);
	if(nbats > 0)
		createfile(fs.tree->root, "battery", uid, 0444, (void*)Battery);
	if(ntherms > 0)
		createfile(fs.tree->root, "cputemp", uid, 0444, (void*)Temp);
	createfile(fs.tree->root, "pmctl", uid, 0666, (void*)Pmctl);
	if(lightlevel != nil)
		createfile(fs.tree->root, "light", uid, 0666, (void*)Light);

	if(brightkeys || powerkey || lightwait)
		proccreate(buttonproc, nil, 8192);

	threadpostmountsrv(&fs, srv, mtpt, MAFTER);
	threadexits(nil);

fail:
	sysfatal("%r");
}

static int
readec(Amlio *, void *data, int len, int off)
{
	return pread(ec, data, len, off);
}

static int
writeec(Amlio *, void *data, int len, int off)
{
	return pwrite(ec, data, len, off);
}

static int
readio(Amlio *io, void *data, int len, int port)
{
	assert(len == 1 || len == 2 || len == 4);
	return pread(iofd[len], data, len, io->off+port);
}

static int
writeio(Amlio *io, void *data, int len, int port)
{
	assert(len == 1 || len == 2 || len == 4);
	return pwrite(iofd[len], data, len, io->off+port);
}

static int
memread(Amlio *io, void *data, int len, int addr)
{
	return pread(mem, data, len, io->off+addr);
}

static int
memwrite(Amlio *io, void *data, int len, int addr)
{
	return pwrite(mem, data, len, io->off+addr);
}

static int
dummy(Amlio *, void *, int len, int)
{
	return len;
}

int
amlmapio(Amlio *io)
{
	switch(io->space){
	case EbctlSpace:
		io->read = ec >= 0 ? readec : dummy;
		io->write = ec >= 0 ? writeec : dummy;
		break;
	case IoSpace:
		io->read = readio;
		io->write = writeio;
		break;
	case MemSpace:
		io->read = mem >= 0 ? memread : dummy;
		io->write = mem >= 0 ? memwrite : dummy;
		break;
	default:
		io->read = dummy;
		io->write = dummy;
		break;
	}
	return 0;
}

void
amlunmapio(Amlio *)
{
}

void
amldelay(uvlong us)
{
	sleep(us/1000);
}

uvlong
amltime(void)
{
	return nsec()/100;
}
