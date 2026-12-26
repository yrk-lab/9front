/*
 * The SMBus controller of Intel's chipsets, from user space: its
 * ports through #P/iob, its pci configuration through #$/pci,
 * its interrupts through mousewait (see mouse(3)), if there is one.
 * The memory modules are on this bus too: speak to no address
 * that isn't known to be the device meant.
 */
#include <u.h>
#include <libc.h>
#include "smbus.h"

enum {
	/* pci configuration */
	Pcicmd	= 0x04,
		Ioen	= 1<<0,
	Pcibar	= 0x20,
	Pcihcfg	= 0x40,
		Hosten	= 1<<0,

	/* ports */
	Hststs	= 0x00,
		Busy	= 1<<0,
		Intr	= 1<<1,
		Errs	= 7<<2,
		Inuse	= 1<<6,
		Done	= 1<<7,
	Hstcnt	= 0x02,
		Intren	= 1<<0,
		Kill	= 1<<1,
		Bytedata= 2<<2,
		Block	= 5<<2,
		Start	= 1<<6,
	Hstcmd	= 0x03,
	Hstadd	= 0x04,
	Hstdat0	= 0x05,
	Blkdat	= 0x07,
	Auxctl	= 0x0d,
		E32b	= 1<<1,		/* 32 byte buffer for blocks */
	Slvsts	= 0x10,
		Notify	= 1<<0,		/* a device wants attention */
};

static int	iob = -1;
static int	pci = -1;
static int	base;
static int	auxctl;
static uchar	pcicmd[2];

int	smbusintr = -1;		/* mousewait, or -1: poll */
static int	status;		/* what it said of transfers */
static int	notified;	/* and of the pad */
static int	waiting;	/* the alarm is for that */

static int
in(int port)
{
	uchar c;

	if(pread(iob, &c, 1, base+port) != 1)
		return 0xff;
	return c;
}

static void
out(int port, int v)
{
	uchar c;

	c = v;
	pwrite(iob, &c, 1, base+port);
}

/* find the controller: class 0c, 05 */
static int
findpci(uchar *b)
{
	char path[64];
	Dir *d;
	int fd, i, n, l;

	if((fd = open("#$/pci", OREAD)) < 0)
		return -1;
	n = dirreadall(fd, &d);
	close(fd);
	for(i = 0; i < n; i++){
		l = strlen(d[i].name);
		if(l < 3 || strcmp(d[i].name+l-3, "raw") != 0)
			continue;
		snprint(path, sizeof path, "#$/pci/%s", d[i].name);
		if((fd = open(path, ORDWR)) < 0)
			continue;
		if(pread(fd, b, 0x48, 0) >= 0x44
		&& b[0] == 0x86 && b[1] == 0x80 && b[11] == 0x0c && b[10] == 0x05){
			free(d);
			return fd;
		}
		close(fd);
	}
	if(n > 0)
		free(d);
	werrstr("no Intel SMBus controller");
	return -1;
}

int
smbusinit(void)
{
	uchar b[0x48], c[2];

	if((pci = findpci(b)) < 0)
		return -1;
	base = (b[Pcibar] | b[Pcibar+1]<<8) & ~31;
	if((b[Pcibar] & 1) == 0 || base == 0 || (b[Pcihcfg] & Hosten) == 0){
		werrstr("the SMBus controller is off");
		return -1;
	}
	if((iob = open("#P/iob", ORDWR)) < 0)
		return -1;
	pcicmd[0] = b[Pcicmd];
	pcicmd[1] = b[Pcicmd+1];
	c[0] = pcicmd[0] | Ioen;
	c[1] = pcicmd[1];
	if(pwrite(pci, c, 2, Pcicmd) != 2)
		return -1;
	auxctl = in(Auxctl);
	smbusintr = open("/dev/mousewait", OREAD);
	return 0;
}

void
smbusend(void)
{
	if(iob < 0)
		return;
	close(smbusintr);
	smbusintr = -1;
	out(Auxctl, auxctl);
	pwrite(pci, pcicmd, 2, Pcicmd);
	close(iob);
	close(pci);
	iob = pci = -1;
}

/*
 * Wait for an interrupt, at most ms if that isn't 0; -1 if there
 * was none.  The alarm may go off before the read begins, so it
 * is set again until the read is over: see smbusalarm.
 */
int
smbuswait(int ms)
{
	char buf[32], *p;
	int n;

	if(ms > 0){
		waiting = 1;
		alarm(ms);
	}
	n = read(smbusintr, buf, sizeof buf-1);
	if(ms > 0){
		waiting = 0;
		alarm(0);
	}
	if(n <= 0)
		return -1;
	buf[n] = 0;
	status |= strtol(buf, &p, 10);
	notified |= strtol(p, nil, 10);
	return 0;
}

/* the alarm went off */
void
smbusalarm(void)
{
	if(waiting)
		alarm(10);
}

/* the processor that takes the interrupt, or -1 */
int
smbuscpu(void)
{
	static char buf[8192];
	char *f[8], *l, *e;
	int fd, n, m;

	if(smbusintr < 0 || (fd = open("#P/irqalloc", OREAD)) < 0)
		return -1;
	n = readn(fd, buf, sizeof buf-1);
	close(fd);
	if(n <= 0)
		return -1;
	buf[n] = 0;
	for(l = buf; l != nil; l = e){
		if((e = strchr(l, '\n')) != nil)
			*e++ = 0;
		m = tokenize(l, f, nelem(f));
		if(m >= 5 && strcmp(f[4], "mousesmb") == 0)
			return atoi(f[2]);
	}
	return -1;
}

/* wait for a transfer of n bytes to end; its status, or -1 */
static int
ended(int n)
{
	int i, s;

	if(smbusintr >= 0){
		/* twice, as a note ends a read even if it has an answer */
		for(i = 0; i < 2 && (status & (Errs|Intr)) == 0;)
			if(smbuswait(50) < 0)
				i++;
		if(status & (Errs|Intr))
			return status;
		s = in(Hststs);
		if((s & (Errs|Intr)) == 0)
			return -1;
		/* done, and nobody said so: poll from now on */
		close(smbusintr);
		smbusintr = -1;
		return s;
	}
	/* a byte takes 90 µs, with 4 before the data */
	if((n+4)*90/1000 > 0)
		sleep((n+4)*90/1000);
	for(i = 0; i < 20000; i++){
		s = in(Hststs);
		if((s & Busy) == 0 && (s & (Errs|Intr)))
			return s;
	}
	return -1;
}

/* start what is set up, n bytes of data, and wait for its end */
static int
run(int cnt, int n)
{
	int i, s;

	/* it says it is done a little before it is */
	s = in(Hststs);
	for(i = 0; i < 100 && (s & Busy); i++)
		s = in(Hststs);
	if(s & Busy){
		werrstr("SMBus busy, status %.2ux", s);
		return -1;
	}
	out(Hststs, s & (Done|Errs|Intr));
	status = 0;
	out(Hstcnt, cnt|Start | (smbusintr >= 0 ? Intren : 0));
	if((s = ended(n)) < 0){
		s = in(Hststs);
		out(Hstcnt, Kill);
		sleep(2);
		out(Hstcnt, 0);
		out(Hststs, Inuse|Done|Errs|Intr);
		if(smbusintr >= 0)
			smbuswait(1);	/* the end may have come just now */
		werrstr("SMBus timeout, status %.2ux", s);
		return -1;
	}
	if(s & Errs){
		out(Hststs, Inuse|Done|Errs|Intr);
		werrstr("no answer on the SMBus, status %.2ux", s);
		return -1;
	}
	return 0;
}

static void
done(void)
{
	out(Hststs, Inuse|Done|Errs|Intr);
}

int
smbusreadbyte(int addr, int cmd)
{
	int c;

	out(Hstadd, addr<<1 | 1);
	out(Hstcmd, cmd);
	if(run(Bytedata, 1) < 0)
		return -1;
	c = in(Hstdat0);
	done();
	return c;
}

int
smbuswrite(int addr, int cmd, uchar *p, int n)
{
	int i;

	out(Auxctl, auxctl|E32b);
	out(Hstadd, addr<<1);
	out(Hstcmd, cmd);
	out(Hstdat0, n);
	in(Hstcnt);	/* to the start of the buffer */
	for(i = 0; i < n; i++)
		out(Blkdat, p[i]);
	if(run(Block, n) < 0)
		return -1;
	done();
	return n;
}

int
smbusread(int addr, int cmd, uchar *p, int n)
{
	int i, m;

	out(Auxctl, auxctl|E32b);
	out(Hstadd, addr<<1 | 1);
	out(Hstcmd, cmd);
	if(run(Block, n) < 0)
		return -1;
	m = in(Hstdat0);
	in(Hstcnt);
	if(m > n)
		m = n;
	for(i = 0; i < m; i++)
		p[i] = in(Blkdat);
	done();
	return m;
}

/* has a device asked for attention since the last time? */
int
smbusnotified(void)
{
	int n;

	if(smbusintr >= 0){
		n = notified;
		notified = 0;
		return n;
	}
	if((in(Slvsts) & Notify) == 0)
		return 0;
	out(Slvsts, Notify);
	return 1;
}
