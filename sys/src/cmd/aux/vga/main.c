#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>

#include "pci.h"
#include "vga.h"

Biobuf stdout;

static int iflag, lflag, pflag, rflag, Dflag;

static char *dbname = "/lib/vgadb";
static char monitordb[128];

static void
dump(Vga* vga)
{
	Ctlr *ctlr;
	Attr *attr;
	int i;
	
	if(vga->mode)
		dbdumpmode(vga->mode);

	for(attr = vga->attr; attr; attr = attr->next)
		Bprint(&stdout, "vga->attr: %s=%s\n", attr->attr, attr->val);

	for(ctlr = vga->link; ctlr; ctlr = ctlr->link){
		if(ctlr->dump == 0)
			continue;

		trace("%s->dump\n", ctlr->name);
		if(ctlr->flag && ctlr->flag != Fsnarf){
			printitem(ctlr->name, "flag");
			printflag(ctlr->flag);
			Bprint(&stdout, "\n");
		}
		(*ctlr->dump)(vga, ctlr);
		ctlr->flag |= Fdump;
	}

	for(i=0; i < nelem(vga->edid); i++){
		if(vga->edid[i])
			printedid(vga->edid[i]);
	}

	Bprint(&stdout, "\n");
}

void
resyncinit(Vga* vga, Ctlr* ctlr, ulong on, ulong off)
{
	Ctlr *link;

	trace("%s->resyncinit on 0x%8.8luX off 0x%8.8luX\n",
		ctlr->name, on, off);

	for(link = vga->link; link; link = link->link){
		link->flag |= on;
		link->flag &= ~off;
		if(link == ctlr)
			continue;

		if(link->init == 0 || (link->flag & Finit) == 0)
			continue;
		link->flag &= ~Finit;
		trace("%s->init 0x%8.8luX\n", link->name, link->flag);
		(*link->init)(vga, link);
	}
}

void
sequencer(Vga* vga, int on)
{
	static uchar seq01;
	static int state = 1;
	char *s;

	if(on)
		s = "on";
	else
		s = "off";
	trace("sequencer->enter %s\n", s);
	if(on){
		if(vga)
			seq01 = vga->sequencer[0x01];
		if(state == 0){
			seq01 |= 0x01;
			vgaxo(Seqx, 0x01, seq01);
			vgaxo(Seqx, 0x00, 0x03);
		}
	}
	else{
		vgaxo(Seqx, 0x00, 0x01);
		seq01 = vgaxi(Seqx, 0x01);
		vgaxo(Seqx, 0x01, seq01|0x20);
	}
	state = on;
	trace("sequencer->leave %s\n", s);
}

static void
linear(Vga* vga)
{
	char buf[256];
	char *p;

	/*
	 * Set up for linear addressing: try to allocate the
	 * kernel memory map then read the base-address back.
	 * vga->linear is a compatibility hack.
	 */
	if(vga->linear == 0){
		vga->ctlr->flag &= ~Ulinear;
		return;
	}
	if(vga->ctlr->flag & Ulinear){
		/*
		 * If there's already an aperture don't bother trying
		 * to set up a new one.
		 */
		vgactlr("addr", buf);
		if(strtoul(buf, 0, 0)==0 && (buf[0]!='p' || buf[1]!=' ' || strtoul(buf+2, 0, 0)==0)){
			sprint(buf, "0x%lux 0x%lux", vga->apz ? vga->apz : vga->vmz, vga->vma);
			vgactlw("linear", buf);
			vgactlr("addr", buf);
		}
		trace("linear->addr %s\n", buf);
		/*
		 * old: addr 0x12345678
		 * new: addr p 0x12345678 v 0x82345678 size 0x123
		 */
		if(buf[0]=='p' && buf[1]==' '){
			vga->vmb = strtoull(buf+2, 0, 0);
			p = strstr(buf, "size");
			if(p)
				vga->apz = strtoul(p+4, 0, 0);
		}else
			vga->vmb = strtoull(buf, 0, 0);
	}
	else
		vgactlw("linear", "0");
}

/*
 * the dpi of display d (from 1; 0: the first that gives its size)
 * at x pixels across, from its EDID's size; 0 if not known
 */
static int
edpi(Vga *vga, int d, int x)
{
	int i, dx, dpi;
	Edid *e;

	for(i=0; i<nelem(vga->edid); i++){
		if((e = vga->edid[i]) == nil || d != 0 && i != d-1)
			continue;
		dx = e->dxmm;
		if(dx == 0)
			dx = e->dxcm*10;
		if(dx == 0)
			continue;
		dpi = (x*254 + dx*5) / (dx*10);
		if(dpi < 50 || dpi > 1000)	/* a projector, or nonsense */
			continue;
		return dpi;
	}
	return 0;
}

/*
 * a boot setting, "*name" in plan9.ini.  Only the kernel has it:
 * a session's /env leaves it out, as when run by vgawatch or by hand
 */
static char*
bootenv(char *name)
{
	char buf[256], file[64];
	int fd, n;

	snprint(file, sizeof file, "#ec/%s", name);
	if((fd = open(file, OREAD)) < 0)
		return nil;
	n = read(fd, buf, sizeof buf-1);
	close(fd);
	if(n <= 0)
		return nil;
	buf[n] = 0;
	return strdup(buf);
}

/*
 * the screen's dpi from the chosen monitor, or else the first
 * that gives its size,
 * for the mode's width; *dpi in plan9.ini wins
 */
static void
setdpi(Vga *vga)
{
	char buf[16], *p;
	int dpi;

	if((p = bootenv("*dpi")) != nil){
		free(p);
		return;
	}
	if((dpi = edpi(vga, vga->display, vga->mode->x)) > 0){
		snprint(buf, sizeof buf, "%d", dpi);
		vgactlw("dpi", buf);
	}
}

/*
 * vgasize=auto with no selector: a built-in panel with a monitor
 * connected beside it shows on both, the panel's mode mirrored.
 * Only drivers that name their connectors (dspname) get here.
 */
static void
automirror(Vga *vga)
{
	int i, p, o;
	char *n;

	p = o = -1;
	for(i=0; i<nelem(vga->edid); i++){
		if((n = vga->dspname[i]) == nil)
			continue;
		if(vga->edid[i] == nil && (vga->dspfound & 1<<i) == 0)
			continue;
		if(strcmp(n, "lvds") == 0 || strcmp(n, "edp") == 0){
			if(p < 0)
				p = i;
		}else if(o < 0)
			o = i;
	}
	if(p < 0 || o < 0)
		return;
	vga->display = p+1;
	vga->mirror = o+1;
	vga->automirror = 1;
}

/*
 * The mode of the display extending the screen: the monitor's
 * preferred timing from its EDID (the first, heading the list),
 * at the screen's depth.
 */
static Mode*
extendmode(Vga *vga)
{
	Edid *e;
	Mode *m;

	e = vga->edid[vga->extend-1];
	if(e == nil || e->modelist == nil)
		error("main: display #%d has no EDID mode to extend to\n", vga->extend);
	m = alloc(sizeof *m);
	*m = e->modelist->Mode;
	m->z = vga->mode->z;
	if(m->shs == 0)
		m->shs = m->shb;
	if(m->ehs == 0)
		m->ehs = m->ehb;
	return m;
}

/*
 * vgasize=auto: the monitor's own mode from its EDID, the preferred
 * timing or else the largest it lists, at 32 bits; nil if none.
 * The chosen monitor's (auto,#N), or else the first that has one.
 */
static char*
automode(Vga *vga)
{
	static char buf[32];
	Modelist *l, *b;
	Edid *e;
	int i;

	for(i=0; i<nelem(vga->edid); i++){
		if((e = vga->edid[i]) == nil || e->modelist == nil)
			continue;
		if(vga->display != 0 && i != vga->display-1)
			continue;
		b = e->modelist;
		if(!e->haspref)
			for(l=e->modelist; l!=nil; l=l->next)
				if(l->x*l->y > b->x*b->y)
					b = l;
		if(b->x <= 0 || b->y <= 0)
			continue;
		snprint(buf, sizeof buf, "%dx%dx32", b->x, b->y);
		return buf;
	}
	return nil;
}

static Mode*
dbedidmode(Vga *vga, char *type, char *size)
{
	char buf[32], *p;
	int i, x, y, z;
	Modelist *l;
	Mode *m;

	z = 32;
	x = y = 0;
	snprint(buf, sizeof(buf), "%s", size);
	if((p = strchr(buf, 'x')) != nil){
		*p++ = 0;
		x = atoi(buf);
		y = atoi(p);
		if((p = strchr(p, 'x')) != nil){
			*p++ = 0;
			z = atoi(p);
		}
	}

	for(i=0; i<nelem(vga->edid); i++){
		if(vga->edid[i] == nil || vga->display != 0 && i != vga->display-1)
			continue;
		for(l = vga->edid[i]->modelist; l != nil; l = l->next)
			if(strcmp(l->name, type) == 0)
				goto found;
	}
	for(i=0; i<nelem(vga->edid); i++){
		if(vga->edid[i] == nil || vga->display != 0 && i != vga->display-1)
			continue;
		for(l = vga->edid[i]->modelist; l != nil; l = l->next)
			if((x == 0 || l->x == x) && (y == 0 || l->y == y))
				goto found;
	}
	return nil;

found:
	m = alloc(sizeof(Mode));
	*m = *((Mode*)l);
	m->z = z;
	x = m->x;
	y = m->y;
	snprint(m->type, sizeof(m->type), "%s", type);
	snprint(m->size, sizeof(m->size), "%dx%dx%d", x, y, z);
	return m;
}

/*
 * One line per connector: its number, name, whether a monitor
 * answers on it, whether it is lit now, then the monitor's own
 * mode, its size and its name, if its EDID gives them.
 */
static void
listdisplays(Vga *vga)
{
	Modelist *l;
	Edid *e;
	int i;

	for(i=0; i<nelem(vga->edid); i++){
		e = vga->edid[i];
		if(vga->dspname[i] == nil && e == nil)
			continue;
		Bprint(&stdout, "%d %s %s %s", i+1,
			vga->dspname[i] != nil ? vga->dspname[i] : "-",
			e != nil || vga->dspfound & 1<<i ? "connected" : "none",
			vga->dspon & 1<<i ? "on" : "off");
		if(e != nil){
			if((l = e->modelist) != nil)
				Bprint(&stdout, " %dx%d", l->x, l->y);
			if(e->dxcm != 0 && e->dycm != 0)
				Bprint(&stdout, " %dx%dcm", e->dxcm, e->dycm);
			if(e->name[0] != 0)
				Bprint(&stdout, " %s", e->name);
		}
		Bprint(&stdout, "\n");
	}
}

/*
 * Take the display selector off a mode: the first field after
 * a comma that is a number with a # in front ("#1", "#1+2", as
 * vesa has it) or a name without ("lvds", "vga+lvds"); nil if
 * it has none.
 */
static char*
cutdisplay(char **size)
{
	char *s, *p, *q, *f, *sel;
	int n;

	s = alloc(strlen(*size)+1);
	strcpy(s, *size);
	for(p = strchr(s, ','); p != nil; p = q){
		f = p+1;
		q = strchr(f, ',');
		n = q != nil ? q-f : strlen(f);
		if(n > 0 && *f == '#'){
			if(f[1] < '0' || f[1] > '9')
				error("main: display names take no #: %s\n", f);
			f++;
			n--;
			break;
		}
		/* a bare number is no selector: displays by number take # */
		if(n > 0 && strncmp(f, "scale", 5) != 0 && (*f < '0' || *f > '9'))
			break;
	}
	if(p == nil){
		free(s);
		return nil;
	}
	sel = alloc(n+1);
	memmove(sel, f, n);
	if(q != nil)
		memmove(p, q, strlen(q)+1);
	else
		*p = 0;
	*size = s;
	return sel;
}

/*
 * Whether a monitor's EDID name is sel, case, blanks and dashes
 * aside (a selector has no blanks: "DELL U2410" is dellu2410).
 */
static int
monname(char *name, char *sel)
{
	if(*name == 0)
		return 0;
	for(;;){
		while(*name == ' ' || *name == '-')
			name++;
		while(*sel == '-')
			sel++;
		if(*name == 0 || *sel == 0)
			return *name == *sel;
		if(tolower(*name) != tolower(*sel))
			return 0;
		name++;
		sel++;
	}
}

/*
 * The connector a selector names, + 1: its number, its name,
 * or for a port that may be DP or HDMI, either name or just
 * the port's letter (dp-b, hdmi-b, b); else the connector of
 * the monitor whose EDID gives that name; 0 if none.
 */
static int
finddisplay(Vga *vga, char *sel)
{
	char *n, *p, *q;
	int i;

	i = strtol(sel, &p, 10);
	if(*p == 0)
		return i >= 1 && i <= nelem(vga->edid) ? i : 0;
	for(i=0; i<nelem(vga->dspname); i++){
		if((n = vga->dspname[i]) == nil)
			continue;
		if(strcmp(n, sel) == 0)
			return i+1;
		if((p = strchr(n, '-')) == nil)
			continue;
		p++;
		if((q = strchr(sel, '-')) != nil)
			q++;
		else
			q = sel;
		if(strcmp(p, q) == 0)
			return i+1;
	}
	for(i=0; i<nelem(vga->edid); i++)
		if(vga->edid[i] != nil && monname(vga->edid[i]->name, sel))
			return i+1;
	return 0;
}

static int
builtin(Vga *vga, int d)
{
	char *n;

	n = vga->dspname[d-1];
	return n != nil && (strcmp(n, "lvds") == 0 || strcmp(n, "edp") == 0);
}

/*
 * The order of display d's stripes, for text smoothed by them: rgb,
 * bgr, or - if not known.  $*subpixel (plan9.ini) has it by monitor
 * or connector, "c24f390:bgr,vga:rgb", the monitor's name first, or
 * one order alone for all; a built-in panel is taken as rgb.
 */
static char*
suborder(Vga *vga, int d)
{
	static char *orders[] = { "rgb", "bgr", "-" };
	char *s, *p, *q, *e, *o, *r;
	int i, rank, best;

	for(i=0; d == 0 && i<nelem(vga->edid); i++)
		if(vga->edid[i] != nil)
			d = i+1;
	r = "-";
	if(d != 0 && builtin(vga, d))
		r = "rgb";
	if((s = bootenv("*subpixel")) == nil)
		return r;
	best = 0;
	for(p = s; p != nil; p = q){
		if((q = strchr(p, ',')) != nil)
			*q++ = 0;
		if((e = strrchr(p, ':')) != nil)
			*e++ = 0;
		o = e != nil ? e : p;
		for(i=0; i<nelem(orders); i++)
			if(strcmp(o, orders[i]) == 0)
				break;
		if(i == nelem(orders)){
			trace("main: *subpixel: %s is no order\n", o);
			continue;
		}
		rank = 0;
		if(e == nil)
			rank = 1;
		else if(d != 0 && vga->edid[d-1] != nil && monname(vga->edid[d-1]->name, p))
			rank = 3;
		else if(d != 0 && finddisplay(vga, p) == d)
			rank = 2;
		if(rank > best){
			best = rank;
			r = orders[i];
		}
	}
	free(s);
	return r;
}

/*
 * Where an extending display sits by the first: b@right (the
 * default), b@left, b@above, b@below.
 */
static int
extside(char *s)
{
	static char *side[] = {
		[ExtRight]	"right",
		[ExtLeft]	"left",
		[ExtAbove]	"above",
		[ExtBelow]	"below",
	};
	int i;

	for(i=0; i<nelem(side); i++)
		if(strcmp(s, side[i]) == 0)
			return i;
	error("main: extend side %s: not right, left, above or below\n", s);
	return ExtRight;
}

/*
 * An extended screen: the box holding both displays' parts, and
 * where each part's top left corner is.  Side by side the top edges
 * are level; one above the other both are centred across.
 */
static void
extendbox(Vga *vga)
{
	int ax, ay, bx, by;

	ax = vga->mode->x;
	ay = vga->mode->y;
	bx = vga->extmode->x;
	by = vga->extmode->y;
	memset(vga->orgx, 0, sizeof vga->orgx);
	memset(vga->orgy, 0, sizeof vga->orgy);
	switch(vga->extside){
	default:
	case ExtRight:
	case ExtLeft:
		vga->virtx = ax + bx;
		vga->virty = ay > by ? ay : by;
		if(vga->extside == ExtRight)
			vga->orgx[1] = ax;
		else
			vga->orgx[0] = bx;
		break;
	case ExtAbove:
	case ExtBelow:
		vga->virtx = ax > bx ? ax : bx;
		vga->virty = ay + by;
		vga->orgx[0] = (vga->virtx - ax)/2;
		vga->orgx[1] = (vga->virtx - bx)/2;
		if(vga->extside == ExtAbove)
			vga->orgy[0] = by;
		else
			vga->orgy[1] = ay;
		break;
	}
}

/*
 * display d's part of an extended screen (d 0 the first, 1 the
 * extending one): min x, min y, max x, max y in r
 */
static void
extpart(Vga *vga, int d, int *r)
{
	Mode *m;

	m = d == 0 ? vga->mode : vga->extmode;
	r[0] = vga->orgx[d];
	r[1] = vga->orgy[d];
	r[2] = r[0] + m->x;
	r[3] = r[1] + m->y;
}

/*
 * Map touch input onto the part of an extended screen the touch
 * panel shows.  USB touch panels are add-on monitors, so it is
 * the external one, the smaller if both are; $touchdisplay names
 * another as a selector does.  Anywhere else (one monitor,
 * mirrored, both built in) touch maps onto the whole screen.
 * Kernels without absrect just keep mapping onto the whole screen.
 */
static void
touchmap(Vga *vga)
{
	char *sel, buf[64];
	int t, fd, r[4];

	t = 0;
	if((sel = getenv("touchdisplay")) != nil){
		t = finddisplay(vga, sel);
		free(sel);
	}else if(vga->extmode != nil){
		if(builtin(vga, vga->display)){
			if(!builtin(vga, vga->extend))
				t = vga->extend;
		}else if(builtin(vga, vga->extend))
			t = vga->display;
		else if(vga->extmode->x*vga->extmode->y < vga->mode->x*vga->mode->y)
			t = vga->extend;
		else
			t = vga->display;
	}
	if(vga->extmode != nil && t != 0 && (t == vga->display || t == vga->extend)){
		extpart(vga, t == vga->extend, r);
		snprint(buf, sizeof buf, "absrect %d %d %d %d", r[0], r[1], r[2], r[3]);
	}else
		snprint(buf, sizeof buf, "absrect");
	if((fd = open("#m/mousectl", OWRITE)) < 0)
		return;
	trace("touchmap: %s\n", buf);
	write(fd, buf, strlen(buf));
	close(fd);
}

char*
chanstr[32+1] = {
[1]	"k1",
[2]	"k2",
[4]	"k4",
[8]	"m8",
[16]	"r5g6b5",
[24]	"r8g8b8",
[32]	"x8r8g8b8",
};

static void
usage(void)
{
	fprint(2, "usage: aux/vga [ -BcdDilLpvV ] [ -b bios-id ] [ -m monitor ] [ -x db ] [ -t tilt ] [ mode [ virtualsize ] ]\n");
	exits("usage");
}

/*
 * the mode set, as given, kept as the configuration's vgasize, so a
 * vgawatch running sets it again when monitors come and go
 */
static void
keepmode(char *mode)
{
	char old[256];
	int fd, n;

	if(mode == nil || *mode == 0)
		return;
	if((fd = open("#ec/vgasize", OREAD)) >= 0){
		n = read(fd, old, sizeof old-1);
		close(fd);
		if(n >= 0){
			old[n] = 0;
			if(strcmp(old, mode) == 0)
				return;
		}
	}
	if((fd = create("#ec/vgasize", OWRITE, 0664)) < 0)
		return;
	write(fd, mode, strlen(mode));
	close(fd);
}

/*
 * one at a time: vgawatch, riva and people run it, and two reading
 * EDIDs at once spoil each other's.  The name goes away with the
 * process; one that hangs is not waited for forever
 */
static void
onlyone(void)
{
	char err[ERRMAX];
	int i;

	for(i=0; i<500; i++){
		if(create("#s/vga.lock", OWRITE|ORCLOSE, 0600) >= 0)
			return;
		rerrstr(err, sizeof err);
		if(strstr(err, "exists") == nil)
			return;
		sleep(20);
	}
}

void
main(int argc, char** argv)
{
	char *bios, buf[256], sizeb[256], *p, *vsize, *psize, *tilt, *mode;
	char *type, *vtype, *sel, *sub;
	int virtual, len, i, dpi, dpi2, ok, ra[4], rb[4], Lflag;
	Ctlr *ctlr;
	Vga *vga;

	Lflag = 0;
	fmtinstall('H', encodefmt);
	Binit(&stdout, 1, OWRITE);

	tilt = getenv("tiltscreen");
	bios = getenv("vgactlr");
	if((type = getenv("monitor")) == nil)
		type = "vga";
	psize = vsize = "640x480x8";

	ARGBEGIN{
	default:
		usage();
		break;
	case 'b':
		bios = EARGF(usage());
		break;
	case 'B':
		dumpbios(0x10000);
		exits(0);
	case 'c':
		cflag = 1;
		break;
	case 'd':
		dflag = 1;
		break;
	case 'D':
		Dflag = 1;
		break;
	case 'i':
		iflag = 1;
		break;
	case 'l':
		lflag = 1;
		break;
	case 'L':
		Lflag = 1;
		break;
	case 'm':
		type = EARGF(usage());
		break;
	case 'p':
		pflag = 1;
		break;
	case 'r':
		/*
		 * rflag > 1 means "leave me alone, I know what I'm doing."
		 */
		rflag++;
		break;
	case 't':
		tilt = EARGF(usage());
		break;
	case 'v':
		vflag = 1;
		break;
	case 'V':
		vflag = 1;
		Vflag = 1;
		break;
	case 'x':
		dbname = EARGF(usage());
		break;
	}ARGEND

	virtual = 0;
	mode = nil;
	if(argc == 1)
		mode = strdup(argv[0]);
	switch(argc){
	default:
		usage();
		break;
	case 1:
		vsize = psize = argv[0];
		break;
	case 2:
		psize = argv[0];
		vsize = argv[1];
		virtual = 1;
		break;
	case 0:
		break;
	}

	if(lflag && strcmp(vsize, "text") == 0){
		vesatextmode();
		vgactlw("textmode", "");
		exits(0);
	}

	vga = alloc(sizeof(Vga));
	if(bios){
		if((vga->offset = strtol(bios, &p, 0)) == 0 || *p++ != '=')
			error("main: bad BIOS string format - %s\n", bios);
		len = strlen(p);
		vga->bios = alloc(len+1);
		strncpy(vga->bios, p, len);
		trace("main->BIOS %s\n", bios);
	}

	onlyone();

	/*
	 * Try to identify the VGA card and grab
	 * registers.  Print them out if requested.
	 * If monitor=vesa or our vga controller can't be found
	 * in vgadb, try vesa modes; failing that, try vga.
	 */
	if(strcmp(type, "vesa") == 0 || dbctlr(dbname, vga) == 0 ||
	    vga->ctlr == 0)
		if(dbvesa(vga) == 0 || vga->ctlr == 0){
			Bprint(&stdout, "%s: controller not in %s, not vesa\n",
				argv0, dbname);
			if(strcmp(psize, "auto") == 0 || strncmp(psize, "auto,", 5) == 0)
				error("main: vgasize=auto: unknown controller; no change\n");
			dumpbios(256);
			type = "vga";
			vsize = psize = "640x480x1";
			virtual = 0;
			vga->ctlr = &generic;
			vga->link = &generic;
		}

	if(Lflag){
		for(ctlr = vga->link; ctlr; ctlr = ctlr->link)
			if(ctlr->relink != nil)
				(*ctlr->relink)(vga, ctlr);
		exits(0);
	}

	trace("main->snarf\n");
	for(ctlr = vga->link; ctlr; ctlr = ctlr->link){
		if(ctlr->snarf == 0)
			continue;
		trace("%s->snarf\n", ctlr->name);
		(*ctlr->snarf)(vga, ctlr);
	}

	if(pflag)
		dump(vga);

	for(ctlr = vga->link; ctlr; ctlr = ctlr->link)
		if(ctlr->flag & Ferror)
			error("%r\n");

	if(Dflag){
		listdisplays(vga);
		if(!(iflag || lflag))
			exits(0);
	}

	/* vesa reads the selector itself */
	if(!vga->vesa && (sel = cutdisplay(&psize)) != nil){
		/* #a+b: b mirrors a */
		if((p = strchr(sel, '+')) != nil){
			*p++ = 0;
			if((vga->mirror = finddisplay(vga, p)) == 0)
				error("main: no display %s\n", p);
		}
		if((vga->display = finddisplay(vga, sel)) == 0)
			error("main: no display %s\n", sel);
		/* a, b: b extends the screen, right of a or at the side b@side gives */
		if((sel = cutdisplay(&psize)) != nil){
			if(vga->mirror != 0 || strchr(sel, '+') != nil)
				error("main: mirror and extend at once not supported\n");
			if((p = strchr(sel, '@')) != nil){
				*p++ = 0;
				vga->extside = extside(p);
			}
			if((vga->extend = finddisplay(vga, sel)) == 0)
				error("main: no display %s\n", sel);
			if(vga->extend == vga->display)
				error("main: display %s extends itself\n", sel);
			if(virtual)
				error("main: extend takes no virtual size\n");
		}
		if(!virtual)
			vsize = psize;
		/*
		 * a mirror's first display gives the mode; one without an
		 * EDID (a CRT found by load detection, DDC not wired) has
		 * none, so the other leads: the picture is the same
		 */
		if(vga->mirror != 0 && vga->edid[vga->display-1] == nil
		&& vga->edid[vga->mirror-1] != nil){
			i = vga->display;
			vga->display = vga->mirror;
			vga->mirror = i;
		}
	}

	if(strcmp(psize, "auto") == 0){
		if(!vga->vesa && vga->display == 0)
			automirror(vga);
		if((p = automode(vga)) == nil)
			if(vga->display != 0 && vga->edid[vga->display-1] == nil)
				error("main: vgasize=auto: %s has no EDID to take a mode from; give a size; no change\n",
					vga->dspname[vga->display-1] != nil ? vga->dspname[vga->display-1] : "the display");
			else
				error("main: vgasize=auto: no mode from the monitor's EDID; no change\n");
		vsize = psize = p;
		virtual = 0;
		if(vflag || !(iflag || lflag))
			Bprint(&stdout, "%s: auto: %s from the EDID\n", argv0, psize);
	}

	if(iflag || lflag){
		if(getenv(type))
			snprint(monitordb, sizeof monitordb, "/env/%s", type);
		else
			strecpy(monitordb, monitordb+sizeof monitordb, dbname);

		if(vga->vesa){
			strcpy(monitordb, "vesa bios");
			vga->mode = dbvesamode(vga, psize);
		}else {
			vga->mode = dbmode(monitordb, type, psize);
			if(vga->mode == nil)
				vga->mode = dbedidmode(vga, type, psize);
		}
		if(vga->mode == nil)
			error("main: %s@%s not in %s\n", type, psize, monitordb);
		if(vga->display != 0)
			vga->mode->attr = mkattr(vga->mode->attr, "display", "%d", vga->display);
		if(vga->mirror != 0)
			vga->mode->attr = mkattr(vga->mode->attr, "mirror", "%d", vga->mirror);
		if(vga->extend != 0){
			vga->extmode = extendmode(vga);
			vga->mode->attr = mkattr(vga->mode->attr, "extend", "%d", vga->extend);
		}

		/*
		 * because vga programs shb/ehb (Crt02, Crt03) the same as
		 * shs/ehs (Crt04, Crt05), only shb/ehb is specified in vgadb
		 * meaning the horizontal sync pulse start and end position.
		 */
		if(vga->mode->shs == 0)
			vga->mode->shs = vga->mode->shb;
		if(vga->mode->ehs == 0)
			vga->mode->ehs = vga->mode->ehb;

		if(virtual){
			if((p = strchr(vsize, 'x')) == nil)
				error("bad virtual size %s\n", vsize);
			vga->virtx = atoi(vsize);
			vga->virty = atoi(p+1);
			if(vga->virtx < vga->mode->x || vga->virty < vga->mode->y)
				error("virtual size smaller than physical size\n");
		}
		else if(vga->extmode != nil)
			extendbox(vga);
		else{
			vga->virtx = vga->mode->x;
			vga->virty = vga->mode->y;
		}

		trace("vmf %d vmdf %d vf1 %lud vbw %lud\n",
			vga->mode->frequency, vga->mode->deffrequency,
			vga->f[1], vga->mode->videobw);
		if(vga->mode->frequency == 0 && vga->mode->videobw != 0 && vga->f[1] != 0){
			/*
			 * boost clock as much as possible subject
			 * to video and memory bandwidth constraints
			 */
			ulong bytes, freq, membw;
			double rr;

			freq = vga->mode->videobw;
			if(freq > vga->f[1])
				freq = vga->f[1];

			rr = (double)freq/(vga->mode->ht*vga->mode->vt);
			if(rr > 85.0)		/* >85Hz is ridiculous */
				rr = 85.0;

			bytes = (vga->mode->x*vga->mode->y*vga->mode->z)/8;
			membw = rr*bytes;
			if(vga->membw != 0 && membw > vga->membw){
				membw = vga->membw;
				rr = (double)membw/bytes;
			}

			freq = rr*(vga->mode->ht*vga->mode->vt);
			vga->mode->frequency = freq;

			trace("using frequency %lud rr %.2f membw %lud\n",
				freq, rr, membw);
		}
		else if(vga->mode->frequency == 0)
			vga->mode->frequency = vga->mode->deffrequency;

		for(ctlr = vga->link; ctlr; ctlr = ctlr->link){
			if(ctlr->options == 0)
				continue;
			trace("%s->options\n", ctlr->name);
			(*ctlr->options)(vga, ctlr);
		}

		/*
		 * skip init for vesa - vesa will do the registers for us
		 */
		if(!vga->vesa)
		for(ctlr = vga->link; ctlr; ctlr = ctlr->link){
			if(ctlr->init == 0)
				continue;
			trace("%s->init\n", ctlr->name);
			(*ctlr->init)(vga, ctlr);
		}

		if(strcmp(vga->mode->chan, "") == 0){
			if(vga->mode->z < nelem(chanstr) && chanstr[vga->mode->z])
				strcpy(vga->mode->chan, chanstr[vga->mode->z]);
			else
				error("%s: unknown channel type to use for depth %d\n", vga->ctlr->name, vga->mode->z);
		}

		if(iflag || pflag)
			dump(vga);

		if(lflag){
			trace("main->load\n");
			if(vga->vmz && (vga->virtx*vga->virty*vga->mode->z)/8 > vga->vmz)
				error("%s: not enough video memory - %lud\n",
					vga->ctlr->name, vga->vmz);

			if(vga->ctlr->type)
				vtype = vga->ctlr->type;
			else if(p = strchr(vga->ctlr->name, '-')){
				strncpy(buf, vga->ctlr->name, p - vga->ctlr->name);
				buf[p - vga->ctlr->name] = 0;
				vtype = buf;
			}
			else
				vtype = vga->ctlr->name;

			/*
			 * VESA must be set up before linear.
			 * Set type to vesa for linear.
			 */
			if(vga->vesa){
				vesa.load(vga, vga->vesa);
				if(vga->vesa->flag&Ferror)
					error("vesa load error\n");
				vgactlw("type", vesa.name);
			} else
				vgactlw("type", vtype);

			/*
			 * The new draw device needs linear mode set
			 * before size.
			 */
			linear(vga);

			/*
			 * Linear is over so switch to other driver for
			 * acceleration.
			 */
			if(vga->vesa && strcmp(vesa.name, vtype))
				vgactlw("type", vtype);

			sprint(buf, "%ludx%ludx%d %s",
				vga->virtx, vga->virty,
				vga->mode->z, vga->mode->chan);
			if(rflag){
				vgactlr("size", sizeb);
				if(rflag < 2 && strcmp(buf, sizeb) != 0)
					error("bad refresh: %s != %s\n",
						buf, sizeb);
			}
			else
				vgactlw("size", buf);

			/*
			 * No fiddling with registers if VESA set 
			 * things up already.  Sorry.
			 */
			if(!vga->vesa){
				/*
				 * Turn off the display during the load.
				 */
				sequencer(vga, 0);
	
				for(ctlr = vga->link; ctlr; ctlr = ctlr->link){
					if(ctlr->load == 0 || ctlr == &vesa)
						continue;
					trace("%s->load\n", ctlr->name);
					(*ctlr->load)(vga, ctlr);
				}
	
				sequencer(vga, 1);
			}

			/* the monitors' parts of an extended screen */
			if(vga->extmode != nil){
				/* with each one's dpi where its EDID gives its size, and stripes */
				extpart(vga, 0, ra);
				extpart(vga, 1, rb);
				dpi = vga->display != 0 ? edpi(vga, vga->display, vga->mode->x) : 0;
				dpi2 = edpi(vga, vga->extend, vga->extmode->x);
				snprint(buf, sizeof buf, "%d %d %d %d %d %s %d %d %d %d %d %s",
					ra[0], ra[1], ra[2], ra[3],
					dpi, suborder(vga, vga->display),
					rb[0], rb[1], rb[2], rb[3],
					dpi2, suborder(vga, vga->extend));
				ok = vgactltry("display", buf);
				if(ok < 0){
					/* a kernel without the stripes' order in display lines */
					snprint(buf, sizeof buf, "%d %d %d %d %d %d %d %d %d %d",
						ra[0], ra[1], ra[2], ra[3], dpi,
						rb[0], rb[1], rb[2], rb[3], dpi2);
					ok = vgactltry("display", buf);
				}
				if(ok < 0){
					/* a kernel without dpi in display lines */
					snprint(buf, sizeof buf, "%d %d %d %d %d %d %d %d",
						ra[0], ra[1], ra[2], ra[3],
						rb[0], rb[1], rb[2], rb[3]);
					vgactlw("display", buf);
				}
			}else{
				/* one monitor, or the same picture on two alike */
				sub = suborder(vga, vga->display);
				if(vga->mirror != 0 && strcmp(sub, suborder(vga, vga->mirror)) != 0)
					sub = "-";
				if(strcmp(sub, "-") != 0){
					snprint(buf, sizeof buf, "%d %d %d %d %d %s",
						0, 0, vga->mode->x, vga->mode->y,
						edpi(vga, vga->display, vga->mode->x), sub);
					vgactltry("display", buf);	/* not on an older kernel */
				}
			}
			touchmap(vga);

			/* before the kernel draws the boot screen's logo at it */
			setdpi(vga);
			vgactlw("drawinit", "");

			/* planes load left off until there is a picture */
			if(!vga->vesa)
			for(ctlr = vga->link; ctlr; ctlr = ctlr->link){
				if(ctlr->show == 0)
					continue;
				trace("%s->show\n", ctlr->name);
				(*ctlr->show)(vga, ctlr);
			}

			if(vga->hwgc == 0 || cflag)
				vgactlw("hwgc", "soft");
			else
				vgactlw("hwgc", vga->hwgc->name);

			if(vga->extmode == nil
			&& (vga->virtx != vga->mode->x || vga->virty != vga->mode->y)){
				sprint(buf, "%dx%d", vga->mode->x, vga->mode->y);
				vgactlw("actualsize", buf);
			}

			if(tilt != nil && *tilt != '\0')
				vgactlw("tilt", tilt);

			keepmode(mode);

			if(pflag)
				dump(vga);
		}
	}

	trace("main->exits\n");
	exits(0);
}
