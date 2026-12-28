/*
 * serve the nvram as a plain file, and keep it sealed by the tpm
 */
#include <u.h>
#include <libc.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>
#include <authsrv.h>
#include <tpm.h>

/*
 * a sealed Nvrsafe on the device
 */
typedef struct Sealed Sealed;
struct Sealed
{
	char	magic[8];
	uchar	vers;
	uchar	flag;
	uchar	len[2];		/* of blob, low byte first */
	uchar	blob[Tpmmaxblob];
};

enum {
	Sealedhdr	= 8+1+1+2,
	Needpin		= 1<<0,

	Npin		= 64,
};

static char magic[8] = "tpmnvram";

int	dev;
vlong	devoff;
int	devlen;
char	pin[Npin];		/* empty when none is needed or known */
int	plain;			/* $nvrseal=no */

File	*nvramfile;
File	*ctlfile;
extern	Srv	fs;

/* read the sector; returns 0 if it is plain, 1 if sealed, -1 on error */
static int
getsector(uchar *buf)
{
	int n;

	memset(buf, 0, 512);
	n = pread(dev, buf, devlen, devoff);
	if(n < 0)
		return -1;
	return n >= Sealedhdr && memcmp(buf, magic, sizeof magic) == 0;
}

static int
unseal(Sealed *s, char *p, Nvrsafe *safe)
{
	Tpm *t;
	int n, len;

	len = s->len[0] | s->len[1]<<8;
	if(s->vers != 1 || len > sizeof s->blob || Sealedhdr+len > devlen){
		werrstr("sealed nvram in an unknown format");
		return -1;
	}
	if((s->flag & Needpin) && *p == '\0'){
		werrstr("nvram needs a tpm pin");
		return -1;
	}
	if((t = tpmopen()) == nil)
		return -1;
	n = tpmunseal(t, p, s->blob, len, safe, sizeof *safe);
	tpmclose(t);
	if(n >= 0 && n != sizeof *safe){
		werrstr("sealed nvram of a bad length");
		n = -1;
	}
	return n < 0? -1: 0;
}

static int
getnvram(char *p, Nvrsafe *safe)
{
	uchar buf[512];

	switch(getsector(buf)){
	case -1:
		return -1;
	case 0:
		memmove(safe, buf, sizeof *safe);
		memset(buf, 0, sizeof buf);
		return 0;
	}
	return unseal((Sealed*)buf, p, safe);
}

static int
putplain(Nvrsafe *safe)
{
	if(pwrite(dev, safe, sizeof *safe, devoff) != sizeof *safe)
		return -1;
	return 0;
}

static int
putsealed(char *p, Nvrsafe *safe)
{
	uchar buf[512];
	Sealed *s;
	Tpm *t;
	int n;

	memset(buf, 0, sizeof buf);
	s = (Sealed*)buf;
	if((t = tpmopen()) == nil)
		return -1;
	n = tpmseal(t, p, safe, sizeof *safe, s->blob, devlen-Sealedhdr);
	tpmclose(t);
	if(n < 0){
		werrstr("not sealed: %r");
		return -1;
	}
	memmove(s->magic, magic, sizeof magic);
	s->vers = 1;
	s->flag = *p != '\0'? Needpin: 0;
	s->len[0] = n;
	s->len[1] = n>>8;
	if(pwrite(dev, buf, devlen, devoff) != devlen)
		return -1;
	return 0;
}

/* a pin that opens the nvram is remembered until the machine restarts */
static int
trypin(char *p)
{
	Nvrsafe safe;

	if(strlen(p) >= sizeof pin){
		werrstr("pin too long");
		return -1;
	}
	if(getnvram(p, &safe) < 0)
		return -1;
	memset(&safe, 0, sizeof safe);
	strcpy(pin, p);
	return 0;
}

static int
reseal(char *p)
{
	Nvrsafe safe;
	int r;

	if(strlen(p) >= sizeof pin){
		werrstr("pin too long");
		return -1;
	}
	if(getnvram(pin, &safe) < 0)
		return -1;
	r = putsealed(p, &safe);
	memset(&safe, 0, sizeof safe);
	if(r == 0){
		memset(pin, 0, sizeof pin);
		strcpy(pin, p);
	}
	return r;
}

static int
unsealed(void)
{
	Nvrsafe safe;
	int r;

	if(getnvram(pin, &safe) < 0)
		return -1;
	r = putplain(&safe);
	memset(&safe, 0, sizeof safe);
	return r;
}

/* ask for the pin while booting; an empty answer gives up */
static void
askpin(void)
{
	uchar buf[512];
	char *p, err[ERRMAX];
	int r;

	if(getsector(buf) != 1 || (((Sealed*)buf)->flag & Needpin) == 0)
		return;
	while((p = readcons("tpm pin", nil, 1)) != nil && *p != '\0'){
		r = trypin(p);
		memset(p, 0, strlen(p));
		free(p);
		if(r == 0)
			return;
		rerrstr(err, sizeof err);
		fprint(2, "%s\n", err);
		if(strcmp(err, Etpmpin) != 0)
			return;
	}
	free(p);
}

/*
 * the machine gets its owner's name after this has started.
 * only the owner can open the file in /srv, so it is whoever attaches.
 */
static void
fsattach(Req *r)
{
	File *f[3];
	int i;

	f[0] = fs.tree->root;
	f[1] = nvramfile;
	f[2] = ctlfile;
	for(i = 0; i < nelem(f); i++){
		free(f[i]->uid);
		f[i]->uid = estrdup9p(r->ifcall.uname);
	}
	respond(r, nil);
}

static void
state(char *s, char *e)
{
	uchar buf[512];
	Tpm *t;

	if((t = tpmopen()) == nil)
		s = seprint(s, e, "state %r\n");
	else{
		s = tpmstate(t, s, e);
		tpmclose(t);
	}
	switch(getsector(buf)){
	case -1:
		seprint(s, e, "nvram %r\n");
		break;
	case 0:
		seprint(s, e, "nvram plain\n");
		break;
	default:
		if((((Sealed*)buf)->flag & Needpin) == 0)
			seprint(s, e, "nvram sealed\n");
		else
			seprint(s, e, "nvram sealed, pin %s\n", pin[0] != '\0'? "known": "needed");
	}
}

static void
fsread(Req *r)
{
	char buf[512];
	Nvrsafe safe;

	if(r->fid->file == ctlfile){
		state(buf, buf+sizeof buf);
		readstr(r, buf);
		respond(r, nil);
		return;
	}
	if(getnvram(pin, &safe) < 0){
		responderror(r);
		return;
	}
	readbuf(r, &safe, sizeof safe);
	memset(&safe, 0, sizeof safe);
	respond(r, nil);
}

static int
ctl(char *s)
{
	if(strcmp(s, "seal") == 0)
		return reseal("");
	if(strncmp(s, "seal ", 5) == 0)
		return reseal(s+5);
	if(strcmp(s, "unseal") == 0)
		return unsealed();
	if(strncmp(s, "pin ", 4) == 0)
		return trypin(s+4);
	werrstr("unknown control message");
	return -1;
}

static void
fswrite(Req *r)
{
	char buf[128];
	uchar old[512];
	Nvrsafe safe;
	int n, ok, lostpin;

	n = r->ifcall.count;
	if(r->fid->file == ctlfile){
		if(n >= sizeof buf){
			respond(r, "control message too long");
			return;
		}
		memmove(buf, r->ifcall.data, n);
		buf[n] = '\0';
		if(n > 0 && buf[n-1] == '\n')
			buf[n-1] = '\0';
		ok = ctl(buf);
		memset(buf, 0, sizeof buf);
	}else{
		/* as readnvram writes it */
		if(r->ifcall.offset != 0 || n != sizeof safe){
			respond(r, "nvram is written whole");
			return;
		}
		memmove(&safe, r->ifcall.data, sizeof safe);
		if(plain)
			ok = putplain(&safe);
		else{
			lostpin = pin[0] == '\0' && getsector(old) == 1
				&& (((Sealed*)old)->flag & Needpin);
			ok = putsealed(pin, &safe);
			if(ok == 0 && lostpin)
				fprint(2, "nvram no longer needs a tpm pin\n");
		}
		memset(&safe, 0, sizeof safe);
	}
	if(ok < 0){
		responderror(r);
		return;
	}
	r->ofcall.count = n;
	respond(r, nil);
}

/* the pin is in here */
static void
fsstart(Srv*)
{
	char buf[32];
	int fd;

	snprint(buf, sizeof buf, "#p/%d/ctl", getpid());
	fd = open(buf, OWRITE|OCEXEC);
	if(fd < 0 || fprint(fd, "noswap") < 0 || fprint(fd, "private") < 0)
		fprint(2, "%s: can't hide my memory: %r\n", argv0);
	close(fd);
}

Srv fs = {
.start=	fsstart,
.attach= fsattach,
.read=	fsread,
.write=	fswrite,
};

void
usage(void)
{
	fprint(2, "usage: %s [-Dp] [-m mtpt] [-s srv]\n", argv0);
	exits("usage");
}

void
main(int argc, char **argv)
{
	char *mtpt, *srv, *s, *user;
	int pflag;

	pflag = 0;
	srv = "nvram";
	mtpt = "/mnt/nvram";
	ARGBEGIN{
	case 'D':
		chatty9p++;
		break;
	case 'm':
		mtpt = EARGF(usage());
		break;
	case 'p':
		pflag = 1;
		break;
	case 's':
		srv = EARGF(usage());
		break;
	default:
		usage();
	}ARGEND
	if(argc != 0)
		usage();

	if((dev = nvramdev(&devoff, &devlen)) < 0)
		sysfatal("%r");
	if(devlen > 512)
		devlen = 512;
	if(devlen < sizeof(Nvrsafe))
		sysfatal("nvram too short");
	if((s = getenv("nvrseal")) != nil){
		plain = strcmp(s, "no") == 0;
		free(s);
	}
	if(pflag)
		askpin();

	user = getuser();
	fs.tree = alloctree(user, user, DMDIR|0555, nil);
	nvramfile = createfile(fs.tree->root, "nvram", user, 0600, nil);
	nvramfile->length = sizeof(Nvrsafe);
	ctlfile = createfile(fs.tree->root, "ctl", user, 0600, nil);
	postmountsrv(&fs, srv, mtpt, MREPL);
	exits(nil);
}
