/*
 * vgahotplug: rerun aux/vga when a monitor is plugged into
 * or pulled from an Intel graphics port with a PCH (Ironlake,
 * Sandy Bridge, Ivy Bridge), so vgasize=auto's mirror follows.
 *
 * The digital ports (DP, HDMI, DVI) are watched by the PCH's
 * hotplug live status in SDEISR; the analog VGA port by whether
 * a monitor answers on its DDC pins.
 */
#include <u.h>
#include <libc.h>

enum {
	SDEISR		= 0xC4000,
	PORTHOTPLUG	= 0xC4030,	/* PCH_PORT_HOTPLUG */
	GMBUS0		= 0xC5100,	/* clock/port select */
	GMBUS1		= 0xC5104,	/* command/status */
	GMBUS2		= 0xC5108,	/* status */
	GMBUS3		= 0xC510C,	/* data */
	GMBUS5		= 0xC5120,	/* 2 byte index */

	GMBUSVGA	= 2,		/* the VGA port's DDC pin pair */
	EDIDADDR	= 0x50,

	VGABIT		= 1<<31,	/* our own: VGA monitor present */
};

int	debug;
int	probing;		/* holding the GMBUS for a DDC cycle */
int	interval = 1000;	/* ms between looks */
u32int	*mmio;
u32int	digmask;		/* SDEISR bits of ports B, C, D */
char	**cmd;

static u32int
rr(ulong a)
{
	return mmio[a/4];
}

static void
wr(ulong a, u32int v)
{
	mmio[a/4] = v;
}

/* the graphics card's PCI device id, if it is Intel's; else -1 */
static int
igfxdid(void)
{
	char buf[128], *f[4];
	int fd, n;

	if((fd = open("#$/pci/0.2.0ctl", OREAD)) < 0)
		return -1;
	n = read(fd, buf, sizeof buf-1);
	close(fd);
	if(n <= 0)
		return -1;
	buf[n] = 0;
	if(tokenize(buf, f, nelem(f)) < 2 || strncmp(f[1], "8086/", 5) != 0)
		return -1;
	return strtol(f[1]+5, nil, 16);
}

/* the PCH's hotplug bits for ports B, C and D; 0 if not a PCH chip */
static u32int
pchbits(int did)
{
	switch(did){
	case 0x0042:	/* Ironlake: Ibex Peak */
	case 0x0046:
		return 1<<8 | 1<<9 | 1<<10;
	case 0x0102:	/* Sandy Bridge: Cougar Point */
	case 0x0106:
	case 0x010a:
	case 0x0112:
	case 0x0116:
	case 0x0122:
	case 0x0126:
	case 0x0152:	/* Ivy Bridge: Panther Point */
	case 0x0156:
	case 0x015a:
	case 0x0162:
	case 0x0166:
	case 0x016a:
		return 1<<21 | 1<<22 | 1<<23;
	}
	return 0;
}

enum {
	SWCLRINT	= 1<<31,	/* GMBUS1 */
	SWRDY		= 1<<30,
	CYCLEWAIT	= 1<<25,
	CYCLEINDEX	= 2<<25,
	CYCLESTOP	= 4<<25,

	INUSE		= 1<<15,	/* GMBUS2 */
	HWWAITPHASE	= 1<<14,
	HWRDY		= 1<<11,
	NAK		= 1<<10,
	ACTIVE		= 1<<9,
};

/* wait up to 50 ms for any of bits; the status last read */
static u32int
gmbuswait(u32int bits)
{
	u32int st;
	int t;

	st = 0;
	for(t=0; t<10; t++){
		if((st = rr(GMBUS2)) & (bits|NAK))
			return st;
		sleep(5);
	}
	return st;
}

static void
gmbusidle(void)
{
	int t;

	for(t=0; t<10 && (rr(GMBUS2) & ACTIVE) != 0; t++)
		sleep(5);
}

/*
 * Leave the engine as aux/vga expects to find it: no cycle running,
 * no pins selected, the in-use flag (taken by reading GMBUS2) let go.
 * After a nak or a timeout the cycle is cancelled by clearing the
 * interrupt, as the other OSes do.
 */
static void
gmbusreset(int abort)
{
	if(abort){
		wr(GMBUS1, SWCLRINT);
		wr(GMBUS1, 0);
	}
	wr(GMBUS0, 0);
	gmbusidle();
	wr(GMBUS2, INUSE);
}

/* whether an EDID answers on the VGA port's DDC pins */
static int
vgapresent(void)
{
	u32int st, d[2];
	int i, n;

	d[0] = d[1] = 0;
	probing = 1;
	wr(GMBUS0, GMBUSVGA);
	wr(GMBUS5, 0);
	/*
	 * 8 bytes from the EDID's start (index 0: the monitor's pointer is
	 * wherever the last reader left it), then a stop cycle of our own
	 */
	wr(GMBUS1, SWRDY | CYCLEINDEX | CYCLEWAIT | 8<<16 | 0<<8 | EDIDADDR<<1 | 1);
	n = 0;
	st = 0;
	for(i=0; i<2; i++){
		st = gmbuswait(HWRDY);
		if((st & HWRDY) == 0 || (st & NAK) != 0)
			break;
		d[n++] = rr(GMBUS3);
	}
	if(n == 2){
		gmbuswait(HWWAITPHASE);
		wr(GMBUS1, SWRDY | CYCLESTOP);
		gmbusidle();
		gmbusreset(0);
	}else
		gmbusreset(1);
	probing = 0;
	if(debug > 1)
		fprint(2, "vgahotplug: vga ddc: n %d st %.8ux d %.8ux %.8ux\n", n, st, d[0], d[1]);
	return n == 2 && d[0] == 0xFFFFFF00 && d[1] == 0x00FFFFFF;
}

/*
 * GMBUS2's in-use flag is the engine's lock, which aux/vga takes
 * while it reads EDIDs: reading the flag sets it, writing it clears
 * it.  While someone else holds it, VGA keeps its last state; a
 * holder that never lets go (an older aux/vga) loses it after 30 looks.
 */
static int
gmbuslock(void)
{
	static int busy;

	if((rr(GMBUS2) & INUSE) == 0){
		busy = 0;
		return 1;
	}
	if(++busy < 30)
		return 0;
	if(debug)
		fprint(2, "vgahotplug: gmbus held for 30 looks, taking it\n");
	busy = 0;
	gmbusreset(rr(GMBUS2) & ACTIVE);
	return (rr(GMBUS2) & INUSE) == 0;
}

static u32int
look(u32int was)
{
	u32int s;

	s = rr(SDEISR) & digmask;
	if(!gmbuslock())
		return s | was & VGABIT;
	/* the first cycle after another reader may nak: try again */
	if(vgapresent() || gmbuslock() && vgapresent())
		s |= VGABIT;
	return s;
}

static void
run(void)
{
	Waitmsg *w;

	switch(fork()){
	case -1:
		fprint(2, "vgahotplug: fork: %r\n");
		return;
	case 0:
		exec(cmd[0], cmd);
		if(cmd[0][0] != '/' && strncmp(cmd[0], "./", 2) != 0)
			exec(smprint("/bin/%s", cmd[0]), cmd);
		fprint(2, "vgahotplug: exec %s: %r\n", cmd[0]);
		exits("exec");
	}
	if((w = wait()) != nil){
		if(w->msg[0] != 0)
			fprint(2, "vgahotplug: %s: %s\n", cmd[0], w->msg);
		free(w);
	}
}

/* killed: don't leave a DDC cycle running for aux/vga to trip on */
static int
onnote(void*, char*)
{
	if(probing)
		gmbusreset(1);
	return 0;	/* and die of it */
}

static void
usage(void)
{
	fprint(2, "usage: %s [-d] [-i ms] [cmd [arg ...]]\n", argv0);
	exits("usage");
}

void
main(int argc, char **argv)
{
	static char *defcmd[] = { "/bin/rc", "-c", "aux/vga -l $vgasize", nil };
	u32int now, was, seen, ph;
	int did;

	ARGBEGIN{
	case 'd':
		debug++;
		break;
	case 'i':
		interval = atoi(EARGF(usage()));
		if(interval < 100)
			interval = 100;
		break;
	default:
		usage();
	}ARGEND
	cmd = argc > 0 ? argv : defcmd;

	if((did = igfxdid()) < 0 || (digmask = pchbits(did)) == 0)
		sysfatal("not an Intel graphics chip with a PCH");
	mmio = segattach(0, "igfxmmio", 0, 1024*1024);	/* the PCH's registers are below 1M */
	if(mmio == (void*)-1)
		sysfatal("segattach igfxmmio: %r");

	/* the ports' hotplug detection on (the firmware may leave it off) */
	ph = rr(PORTHOTPLUG);
	if((ph & (1<<4 | 1<<12 | 1<<20)) != (1<<4 | 1<<12 | 1<<20))
		wr(PORTHOTPLUG, ph | 1<<4 | 1<<12 | 1<<20);

	atnotify(onnote, 1);
	/* a killed watcher's cycle, or the flag an older aux/vga left set */
	if(rr(GMBUS2) & ACTIVE)
		gmbusreset(1);
	else
		wr(GMBUS2, INUSE);
	was = seen = look(0);
	if(debug)
		fprint(2, "vgahotplug: did %.4x ports %.8ux\n", did, was);
	for(;;){
		sleep(interval);
		now = look(seen);
		if(now != seen){
			/* settle: act when two looks in a row agree */
			seen = now;
			continue;
		}
		if(now == was)
			continue;
		if(debug)
			fprint(2, "vgahotplug: ports %.8ux -> %.8ux\n", was, now);
		was = now;
		run();
	}
}
