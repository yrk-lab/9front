/*
 * Look at a Synaptics touchpad (RMI4) on an Intel PC's SMBus,
 * from user space: ports through #P/iob, the SMBus controller's
 * pci command register through #$/pci.  Changes nothing for good:
 * what it switches it puts back when it ends, notes included.
 *
 *	rmiprobe [-nq] [-c bytes] [-t seconds] [-p b.d.f] [-a addr]
 *
 * With no flags it only asks the pad for its SMBus version and,
 * if it answers, reads its registers; -t then prints what the
 * fingers and the pointing stick do for so long.  The pad is no
 * PS/2 mouse meanwhile: at the end it is reset to be one again,
 * unless -n, so that it can be asked once more.
 *
 * -q first asks it over PS/2 what it is, and leaves it quiet, as
 * Linux does before it uses the SMBus.  The kernel must have left
 * the PS/2 controller alone: *nokbd=1 in plan9.ini.
 * -c ff,f5 only sends it those bytes, to see what it needs.
 */
#include <u.h>
#include <libc.h>

enum {
	/* SMBus host controller ports */
	Hststs	= 0x00,
		Busy	= 1<<0,
		Intr	= 1<<1,
		Errs	= 7<<2,
		Inuse	= 1<<6,
		Done	= 1<<7,
	Hstcnt	= 0x02,
		Kill	= 1<<1,
		Bytedata= 2<<2,
		Block	= 5<<2,
		Start	= 1<<6,
	Hstcmd	= 0x03,
	Hstadd	= 0x04,
	Hstdat0	= 0x05,
	Blkdat	= 0x07,
	Auxctl	= 0x0d,
		E32b	= 1<<1,
	Slvsts	= 0x10,
		Notify	= 1<<0,
	Slvcmd	= 0x11,
	Ntfdadd	= 0x14,

	/* PS/2 controller ports */
	Kdata	= 0x60,
	Kcmd	= 0x64,		/* status when read */
		Ready	= 1<<0,
		Full	= 1<<1,
		Aux	= 1<<5,	/* the byte is the mouse's */
	/* its command byte */
	Kauxint	= 1<<1,
	Kauxdis	= 1<<5,

	Version	= 0xfd,		/* the command that reads its version */
	Nmap	= 8,
};

typedef struct Fn Fn;
struct Fn
{
	int	num;
	int	query;
	int	cmd;
	int	ctl;
	int	data;
	int	irq;	/* first interrupt bit */
	int	nirq;
};

int	pad = 0x2c;	/* its address on the bus */
int	iob;
int	pci;
int	base;
ushort	pcicmd;
int	auxctl;
int	answered;
int	noreset;
int	ccc = -1;	/* PS/2 controller's command byte */
int	resetaddr = -1;
int	restored;
int	irqaddr = -1;
uchar	irqmask;
struct {
	int	addr;
	int	n;
} map[Nmap];
int	nextmap;
Fn	fns[32];
int	nfns;

int
in(int port)
{
	uchar c;

	if(pread(iob, &c, 1, port) != 1)
		sysfatal("inb %x: %r", port);
	return c;
}

void
out(int port, int v)
{
	uchar c;

	c = v;
	if(pwrite(iob, &c, 1, port) != 1)
		sysfatal("outb %x: %r", port);
}

int
smbus(int cnt)
{
	int i, s;

	s = in(base+Hststs);
	if(s & Busy){
		werrstr("controller busy, status %x", s);
		return -1;
	}
	out(base+Hststs, s & (Done|Errs|Intr));
	out(base+Hstcnt, cnt|Start);
	for(i = 0; i < 20000; i++){
		s = in(base+Hststs);
		if((s & Busy) == 0 && (s & (Errs|Intr)))
			break;
	}
	if(i == 20000){
		out(base+Hstcnt, Kill);
		sleep(2);
		out(base+Hstcnt, 0);
		out(base+Hststs, in(base+Hststs) & (Done|Errs|Intr));
		werrstr("timeout, status %x", s);
		return -1;
	}
	out(base+Hststs, s & (Done|Errs|Intr));
	if(s & Errs){
		werrstr("no answer, status %x", s);
		return -1;
	}
	return 0;
}

int
readbyte(int cmd)
{
	out(base+Hstadd, pad<<1 | 1);
	out(base+Hstcmd, cmd);
	if(smbus(Bytedata) < 0)
		return -1;
	return in(base+Hstdat0);
}

int
blockwrite(int cmd, uchar *p, int n)
{
	int i;

	out(base+Auxctl, auxctl|E32b);
	out(base+Hstadd, pad<<1);
	out(base+Hstcmd, cmd);
	out(base+Hstdat0, n);
	in(base+Hstcnt);	/* start of the buffer */
	for(i = 0; i < n; i++)
		out(base+Blkdat, p[i]);
	return smbus(Block);
}

int
blockread(int cmd, uchar *p, int n)
{
	int i, m;

	out(base+Auxctl, auxctl|E32b);
	out(base+Hstadd, pad<<1 | 1);
	out(base+Hstcmd, cmd);
	if(smbus(Block) < 0)
		return -1;
	m = in(base+Hstdat0);
	if(m < 1 || m > 32){
		werrstr("block of %d bytes", m);
		return -1;
	}
	in(base+Hstcnt);
	for(i = 0; i < m; i++)
		if(i < n)
			p[i] = in(base+Blkdat);
	return m < n ? m : n;
}

/* the pad has 8 windows onto its registers; get one for addr; -n: n bytes, to write */
int
window(int addr, int n)
{
	uchar b[4];
	int i;

	for(i = 0; i < Nmap; i++)
		if(map[i].n == n && map[i].addr == addr)
			return i;
	i = nextmap++ % Nmap;
	b[0] = addr;
	b[1] = addr>>8;
	b[2] = n > 0 ? n : -n;
	b[3] = n < 0;		/* for writing */
	map[i].n = 0;
	if(blockwrite(0x80+i, b, 4) < 0)
		return -1;
	map[i].addr = addr;
	map[i].n = n;
	return i;
}

int
rmiread(int addr, uchar *p, int n)
{
	int m, w;

	while(n > 0){
		m = n > 32 ? 32 : n;
		if((w = window(addr, m)) < 0)
			return -1;
		if(blockread(w, p, m) != m)
			return -1;
		addr += m;
		p += m;
		n -= m;
	}
	return 0;
}

int
rmiwrite(int addr, uchar *p, int n)
{
	int w;

	if((w = window(addr, -n)) < 0)
		return -1;
	return blockwrite(w, p, n);
}

void
mousectl(char *s)
{
	int fd;

	if((fd = open("/dev/mousectl", OWRITE)) < 0 || write(fd, s, strlen(s)) < 0)
		fprint(2, "mousectl %s: %r\n", s);
	if(fd >= 0)
		close(fd);
}

void
dump(char *s, uchar *p, int n)
{
	print("%s:", s);
	while(n-- > 0)
		print(" %.2ux", *p++);
	print("\n");
}

int
kready(void)
{
	int i;

	for(i = 0; i < 500; i++){
		if((in(Kcmd) & Full) == 0)
			return 0;
		sleep(1);
	}
	werrstr("PS/2 controller busy");
	return -1;
}

/* a byte from the pad; -1 if none comes in ms */
int
ps2in(int ms)
{
	vlong t;

	t = nsec() + ms*1000000LL;
	do{
		if((in(Kcmd) & (Ready|Aux)) == (Ready|Aux))
			return in(Kdata);
	}while(nsec() < t);
	return -1;
}

int
ps2out(int v)
{
	int c;

	if(kready() < 0)
		return -1;
	out(Kcmd, 0xd4);
	if(kready() < 0)
		return -1;
	out(Kdata, v);
	c = ps2in(500);
	if(c != 0xfa){
		werrstr("%.2x to command %.2x", c, v);
		return -1;
	}
	return 0;
}

int
ps2arg(int cmd, int arg)
{
	if(ps2out(cmd) < 0)
		return -1;
	return ps2out(arg);
}

int
ps2ccc(int v)
{
	if(kready() < 0)
		return -1;
	out(Kcmd, 0x60);
	if(kready() < 0)
		return -1;
	out(Kdata, v);
	return kready();
}

int
ps2getccc(void)
{
	int i, s, c;

	if(kready() < 0)
		return -1;
	/* whatever was typed or moved before */
	for(i = 0; i < 100 && (in(Kcmd) & Ready); i++){
		in(Kdata);
		sleep(1);
	}
	out(Kcmd, 0x20);
	for(i = 0; i < 500; i++){
		s = in(Kcmd);
		if(s & Ready){
			c = in(Kdata);
			if((s & Aux) == 0)
				return c;
		}
		sleep(1);
	}
	werrstr("no command byte");
	return -1;
}

/* command, then n bytes of answer */
int
ps2ask(int cmd, uchar *p, int n)
{
	int i, c;

	if(ps2out(cmd) < 0)
		return -1;
	for(i = 0; i < n; i++){
		if((c = ps2in(500)) < 0){
			werrstr("%d of %d bytes to command %.2x", i, n, cmd);
			return -1;
		}
		p[i] = c;
	}
	return 0;
}

/* a Synaptics query: its number as four resolutions, then status */
int
synquery(int q, uchar *p)
{
	int i;

	for(i = 6; i >= 0; i -= 2)
		if(ps2arg(0xe8, q>>i & 3) < 0)
			return -1;
	return ps2ask(0xe9, p, 3);
}

/* send the pad these bytes, show what it says besides fa */
void
command(char *s)
{
	int c, v;

	if((ccc = ps2getccc()) < 0 || ps2ccc(ccc & ~(Kauxint|Kauxdis)) < 0){
		print("ps/2: %r\n");
		return;
	}
	while(ps2in(50) >= 0)
		;
	while(*s){
		v = strtol(s, &s, 16);
		if(*s == ',')
			s++;
		else if(*s)
			sysfatal("bad bytes: %s", s);
		print("ps/2 %.2x:", v);
		if(ps2out(v) < 0)
			print(" %r");
		while((c = ps2in(v == 0xff ? 1000 : 20)) >= 0)
			print(" %.2x", c);
		print("\n");
	}
}

/*
 * What the pad says it is.  The queries only read; the reset
 * before undoes what was set.
 */
void
identify(void)
{
	static struct {
		int	q;
		char	*name;
	} qs[] = {
		0x00,	"identity",
		0x01,	"modes",
		0x02,	"capabilities",
		0x03,	"model",
		0x08,	"resolution",
		0x09,	"extended",
		0x0a,	"firmware",
		0x0c,	"extended 0c",
		0x0d,	"largest",
		0x0f,	"smallest",
		0x10,	"extended 10",
	};
	uchar b[3], cap[3];
	char name[32];
	int c, i;

	if((ccc = ps2getccc()) < 0 || ps2ccc(ccc & ~(Kauxint|Kauxdis)) < 0){
		print("ps/2: %r\n");
		return;
	}
	print("ps/2 command byte %.2x\n", ccc);
	while(ps2in(50) >= 0)
		;
	if(ps2out(0xf5) < 0)
		print("ps/2 quiet: %r\n");
	if(ps2out(0xff) < 0)
		print("ps/2 reset: %r\n");
	else{
		/* self test: aa, and its kind */
		c = ps2in(2000);
		i = ps2in(200);
		print("ps/2 reset: %.2x %.2x\n", c, i);
	}
	if(ps2ask(0xf2, b, 1) == 0)
		dump("ps/2 kind", b, 1);
	if(synquery(0, b) < 0)
		print("ps/2 identity: %r\n");
	else if(b[1] == 0x47){
		print("Synaptics %d.%d\n", b[2] & 15, b[0]);
		memset(cap, 0, sizeof cap);
		for(i = 0; i < nelem(qs); i++){
			snprint(name, sizeof name, "query %.2x %s", qs[i].q, qs[i].name);
			if(synquery(qs[i].q, b) < 0)
				print("%s: %r\n", name);
			else
				dump(name, b, 3);
			if(qs[i].q == 0x0c)
				memmove(cap, b, 3);
		}
		print("its SMBus bit: %d\n", cap[1]>>6 & 1);
	}else
		dump("no Synaptics", b, 3);

	/* Elan's knock: scaling 1:1 three times, then status */
	for(i = 0; i < 3; i++)
		if(ps2out(0xe6) < 0)
			break;
	if(ps2ask(0xe9, b, 3) < 0)
		print("ps/2 e6: %r\n");
	else
		dump("status after e6 (Elan: 3c 03 c8 or 00)", b, 3);
	if(ps2ask(0xe1, b, 2) < 0)
		print("ps/2 e1: %r\n");
	else
		dump("pointing stick", b, 2);
	while(ps2in(50) >= 0)
		;
	if(ps2out(0xf5) < 0)
		print("ps/2 quiet: %r\n");
}

void
restore(void)
{
	uchar b[2];

	if(restored)
		return;
	restored = 1;
	if(irqaddr >= 0)
		rmiwrite(irqaddr, &irqmask, 1);
	if(answered && !noreset){
		/* reset the pad: back to PS/2 */
		b[0] = 1;
		if(resetaddr < 0 || rmiwrite(resetaddr, b, 1) < 0)
			fprint(2, "pad not reset: %r\n");
		sleep(1000);
	}
	if(ccc >= 0){
		if(ps2ccc(ccc) < 0)
			fprint(2, "ps/2 command byte: %r\n");
	}else if(answered && !noreset){
		mousectl("ps2intellimouse");
		mousectl("res 3");
		mousectl("accelerated");
	}
	out(base+Auxctl, auxctl);
	b[0] = pcicmd;
	b[1] = pcicmd>>8;
	pwrite(pci, b, 2, 4);
}

/* the page description table: which functions, and where */
void
scan(void)
{
	uchar b[6];
	Fn *f;
	int page, a, irq, n;

	irq = 0;
	for(page = 0; page < 0x10; page++){
		n = 0;
		for(a = 0xe9; a > 5 && nfns < nelem(fns); a -= 6){
			if(rmiread(page<<8 | a, b, 6) < 0){
				print("page %d %x: %r\n", page, a);
				break;
			}
			if(b[5] == 0 || b[5] == 0xff)
				break;
			f = &fns[nfns++];
			f->num = b[5];
			f->query = page<<8 | b[0];
			f->cmd = page<<8 | b[1];
			f->ctl = page<<8 | b[2];
			f->data = page<<8 | b[3];
			f->nirq = b[4] & 7;
			f->irq = irq;
			irq += f->nirq;
			n++;
			print("F%.2x v%d query %.4x cmd %.4x ctl %.4x data %.4x irq %d+%d\n",
				f->num, (b[4]>>5)&3, f->query, f->cmd, f->ctl, f->data, f->irq, f->nirq);
		}
		if(n == 0 && page > 0)
			break;
	}
}

Fn*
fn(int num)
{
	int i;

	for(i = 0; i < nfns; i++)
		if(fns[i].num == num)
			return &fns[i];
	return nil;
}

/*
 * A register descriptor: which registers there are and how long
 * each is.  Returns how many bytes come before register want, its
 * size in *size and how many registers come before it in *nth: each
 * takes one address, however long it is.
 */
int
descr(char *name, int addr, int want, int *size, int *nth)
{
	uchar n, pres[64], *p, *e, *st;
	int i, b, len, off, at, s, reg, r;

	*size = *nth = 0;
	if(rmiread(addr, &n, 1) < 0 || n == 0 || n > 35 || rmiread(addr+1, pres, n) < 0){
		print("%s: %r\n", name);
		return -1;
	}
	i = 1;
	len = pres[0];
	if(len == 0){
		len = pres[1] | pres[2]<<8;
		i = 3;
	}
	if((st = mallocz(len+8, 1)) == nil || rmiread(addr+2, st, len) < 0){
		print("%s, %d bytes: %r\n", name, len);
		free(st);
		return -1;
	}
	print("%s:", name);
	p = st;
	e = st+len;
	off = r = 0;
	at = -1;
	for(reg = 0; i < n; i++)
		for(b = 0; b < 8; b++, reg++){
			if((pres[i] & 1<<b) == 0 || p >= e)
				continue;
			s = *p++;
			if(s == 0){
				s = p[0] | p[1]<<8;
				p += 2;
			}
			print(" %d[%d]", reg, s);
			if(reg == want){
				at = off;
				*size = s;
				*nth = r;
			}
			off += s;
			r++;
			while(p < e && (*p++ & 0x80))
				;
		}
	print(" = %d bytes\n", off);
	free(st);
	return at;
}

void
watch(int secs, Fn *f1, Fn *f12, int objs, int nobjs, Fn *f3, int nq)
{
	uchar st[2], b[128], q[64], mask;
	vlong t0, t;
	int i, polls, notes, n;

	if(rmiread(f1->ctl+1, &irqmask, 1) < 0){
		print("irq mask: %r\n");
		return;
	}
	irqaddr = f1->ctl+1;
	mask = irqmask | 1<<f12->irq;
	if(f3 != nil)
		mask |= 1<<f3->irq;
	print("irq mask %.2ux, now %.2ux\n", irqmask, mask);
	if(rmiwrite(irqaddr, &mask, 1) < 0)
		print("irq mask: %r\n");
	if(nobjs*8 > sizeof b)
		nobjs = sizeof b/8;
	print("touch the pad: %d seconds\n", secs);
	polls = notes = n = 0;
	t0 = nsec();
	while((t = nsec()-t0) < secs*1000000000LL){
		polls++;
		if(in(base+Slvsts) & Notify){
			notes++;
			out(base+Slvsts, Notify);
		}
		if(rmiread(f1->data, st, 2) < 0){
			print("status: %r\n");
			sleep(100);
			continue;
		}
		if(st[1] & 1<<f12->irq){
			n++;
			if(rmiread(objs, b, nobjs*8) < 0){
				print("objects: %r\n");
				continue;
			}
			print("%lld", t/1000000);
			for(i = 0; i < nobjs*8; i += 8)
				if(b[i] != 0)
					print("  %d:t%d %d,%d z%d %dx%d", i/8, b[i],
						b[i+1]|b[i+2]<<8, b[i+3]|b[i+4]<<8, b[i+5], b[i+6], b[i+7]);
			print("\n");
		}
		if(f3 != nil && (st[1] & 1<<f3->irq) && rmiread(f3->data+2, q, 2*nq) == 0){
			print("%lld stick", t/1000000);
			for(i = 0; i < 2*nq; i += 2)
				if(q[i] & 1)
					print(" %.2ux", q[i+1]);
			print("\n");
		}
		if(st[1] & ~(1<<f12->irq | (f3 != nil ? 1<<f3->irq : 0)))
			print("%lld status %.2ux %.2ux\n", t/1000000, st[0], st[1]);
		sleep(2);
	}
	print("%d polls, %d reports, %d host notifies, last from %.2ux\n",
		polls, n, notes, in(base+Ntfdadd)>>1);
}

/*
 * Fingers as function 11 gives them: two bits of state each, then
 * five bytes: x and y but their low four bits, those, width, pressure.
 * The stick's PS/2 bytes come through function 3, once it is told to
 * stream; the buttons are function 30's pins, 0 when pressed.
 */
void
watch11(int secs, Fn *f1, Fn *f11, int nf, Fn *f3, int nq, Fn *f30)
{
	uchar st[2], b[3+10*5], q[64], g[4], og[4], mask, *p;
	vlong t0, t;
	int i, polls, notes, n, ns, now, was;

	if(rmiread(f1->ctl+1, &irqmask, 1) < 0){
		print("irq mask: %r\n");
		return;
	}
	irqaddr = f1->ctl+1;
	mask = irqmask | ((1<<f11->nirq)-1)<<f11->irq;
	if(f3 != nil)
		mask |= 1<<f3->irq;
	if(f30 != nil)
		mask |= 1<<f30->irq;
	print("irq mask %.2ux, now %.2ux\n", irqmask, mask);
	if(rmiwrite(irqaddr, &mask, 1) < 0)
		print("irq mask: %r\n");
	if(f3 != nil){
		q[0] = 0xf4;
		if(rmiwrite(f3->data, q, 1) < 0)
			print("stick on: %r\n");
	}
	memset(og, 0xff, sizeof og);
	print("touch the pad: %d seconds\n", secs);
	polls = notes = n = ns = was = 0;
	t0 = nsec();
	while((t = nsec()-t0) < secs*1000000000LL){
		polls++;
		if(in(base+Slvsts) & Notify){
			notes++;
			out(base+Slvsts, Notify);
		}
		if(rmiread(f1->data, st, 2) < 0){
			print("status: %r\n");
			sleep(100);
			continue;
		}
		if(st[1] >> f11->irq & (1<<f11->nirq)-1){
			n++;
			if(rmiread(f11->data, b, (nf+3)/4+nf*5) < 0){
				print("fingers: %r\n");
				continue;
			}
			print("%lld fingers", t/1000000);
			p = b+(nf+3)/4;
			for(i = now = 0; i < nf; i++, p += 5)
				if(b[i/4]>>2*(i%4) & 3){
					now++;
					print("  %d:%d %d,%d z%d %dx%d", i, b[i/4]>>2*(i%4) & 3,
						p[0]<<4|p[2]&15, p[1]<<4|p[2]>>4, p[4], p[3]&15, p[3]>>4);
				}
			if(now > was)
				was = now;
			print("\n");
		}
		if(f3 != nil && (st[1] & 1<<f3->irq) && rmiread(f3->data+2, q, 2*nq) == 0){
			ns++;
			print("%lld stick", t/1000000);
			for(i = 0; i < 2*nq; i += 2)
				if(q[i] & 1)
					print(" %.2ux", q[i+1]);
			print("\n");
		}
		if(f30 != nil && (st[1] & 1<<f30->irq) && rmiread(f30->data, g, 2) == 0
		&& memcmp(g, og, 2) != 0){
			memmove(og, g, 2);
			print("%lld buttons %.2ux %.2ux\n", t/1000000, g[0], g[1]);
		}
		sleep(2);
	}
	print("%d polls, %d finger reports, most fingers %d, %d stick reports, %d host notifies, last from %.2ux\n",
		polls, n, was, ns, notes, in(base+Ntfdadd)>>1);
}

int
catch(void*, char *s)
{
	fprint(2, "note: %s\n", s);
	restore();
	return 0;
}

void
usage(void)
{
	fprint(2, "usage: rmiprobe [-nq] [-c bytes] [-t seconds] [-p bus.dev.fn] [-a addr]\n");
	exits("usage");
}

void
main(int argc, char **argv)
{
	char *dev, *bytes, path[64];
	uchar b[64];
	int secs, v, size, nth, ob, i, nq, quiet;
	Fn *f1, *f3, *f11, *f12, *f30;
	Fn *f;

	dev = "0.31.4";
	secs = 0;
	quiet = 0;
	bytes = nil;
	ARGBEGIN{
	case 'c':
		bytes = EARGF(usage());
		break;
	case 'q':
		quiet = 1;
		break;
	case 'n':
		noreset = 1;
		break;
	case 't':
		secs = atoi(EARGF(usage()));
		break;
	case 'a':
		pad = strtol(EARGF(usage()), nil, 0);
		break;
	case 'p':
		dev = EARGF(usage());
		break;
	default:
		usage();
	}ARGEND
	if(argc != 0)
		usage();

	if((iob = open("#P/iob", ORDWR)) < 0)
		sysfatal("#P/iob: %r");
	snprint(path, sizeof path, "#$/pci/%sraw", dev);
	if((pci = open(path, ORDWR)) < 0)
		sysfatal("%s: %r", path);
	if(pread(pci, b, 64, 0) != 64)
		sysfatal("%s: %r", path);
	if(b[0] != 0x86 || b[1] != 0x80 || b[11] != 0x0c || b[10] != 0x05)
		sysfatal("%s: no Intel SMBus controller", path);
	pcicmd = b[4] | b[5]<<8;
	v = b[0x20] | b[0x21]<<8;
	if((v & 1) == 0 || (v & ~31) == 0)
		sysfatal("%s: no ports", path);
	print("%s %.2ux%.2ux/%.2ux%.2ux command %.4ux ports %.4ux\n",
		dev, b[1], b[0], b[3], b[2], pcicmd, v & ~31);
	b[0] = pcicmd | 1;
	b[1] = pcicmd>>8;
	if(pwrite(pci, b, 2, 4) != 2)
		sysfatal("pci command: %r");
	auxctl = in((v & ~31)+Auxctl);
	base = v & ~31;
	atexit(restore);
	atnotify(catch, 1);
	print("status %.2ux aux %.2ux slave %.2ux %.2ux\n",
		in(base+Hststs), auxctl, in(base+Slvsts), in(base+Slvcmd));

	if(quiet)
		identify();
	if(bytes != nil)
		command(bytes);
	for(i = 0; i < 5; i++){
		if((v = readbyte(Version)) >= 0)
			break;
		print("version: %r\n");
		sleep(50);
	}
	if(v < 0)
		exits("no pad");
	answered = 1;
	print("pad answers: SMBus version %d\n", v+1);

	scan();
	if((f1 = fn(0x01)) == nil)
		exits("no F01");
	resetaddr = f1->cmd;
	if(rmiread(f1->query, b, 21) == 0){
		dump("F01 query", b, 21);
		b[21] = 0;
		print("product %s, made 20%.2d-%.2d-%.2d\n", (char*)b+11, b[4]&31, b[5]&15, b[6]&31);
	}
	if(rmiread(f1->ctl, b, 2) == 0)
		dump("F01 control", b, 2);
	if(rmiread(f1->data, b, 2) == 0)
		dump("F01 data", b, 2);
	nq = 0;
	if((f3 = fn(0x03)) != nil && rmiread(f3->query, b, 1) == 0){
		dump("F03 query", b, 1);
		nq = 7;
		v = (b[0]&7) * (b[0]>>4 & 7);
		if(v > 0 && rmiread(f3->query+1, b, v) == 0){
			dump("F03 query 2", b, v);
			nq = b[0] & 15;
		}
	}
	if((f30 = fn(0x30)) != nil){
		if(rmiread(f30->query, b, 2) == 0)
			dump("F30 query", b, 2);
		if(rmiread(f30->ctl, b, 14) == 0)
			dump("F30 control", b, 14);
		if(rmiread(f30->data, b, 2) == 0)
			dump("F30 data", b, 2);
	}
	if((f = fn(0x3a)) != nil && rmiread(f->query, b, 2) == 0)
		dump("F3A query", b, 2);
	if((f11 = fn(0x11)) != nil && rmiread(f11->query, b, 16) == 0){
		dump("F11 query", b, 16);
		v = b[1] & 7;
		v = v == 5 ? 10 : v+1;
		print("fingers %d, absolute %d\n", v, b[1]>>4 & 1);
		if(rmiread(f11->ctl, b, 12) == 0){
			dump("F11 control", b, 12);
			print("largest %d,%d\n", b[6]|(b[7]&15)<<8, b[8]|(b[9]&15)<<8);
		}
		if(secs > 0)
			watch11(secs, f1, f11, v, f3, nq, f30);
		exits(nil);
	}
	if((f12 = fn(0x12)) == nil)
		exits("no F12");
	if(rmiread(f12->query, b, 1) == 0)
		dump("F12 query", b, 1);
	descr("F12 queries", f12->query+1, -1, &size, &nth);
	v = descr("F12 controls", f12->query+4, 8, &size, &nth);
	if(v >= 0 && size <= sizeof b && rmiread(f12->ctl+nth, b, size) == 0)
		dump("F12 control 8 (size, pitch, border, electrodes)", b, size);
	ob = descr("F12 data", f12->query+7, 1, &size, &nth);
	if(ob >= 0 && secs > 0)
		watch(secs, f1, f12, f12->data, (ob+size)/8, f3, nq);
	exits(nil);
}
