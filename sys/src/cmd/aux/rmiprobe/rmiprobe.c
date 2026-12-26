/*
 * Look at a Synaptics touchpad (RMI4) on an Intel PC's SMBus,
 * from user space: ports through #P/iob, the SMBus controller's
 * pci command register through #$/pci.  Changes nothing for good:
 * what it switches it puts back when it ends, notes included.
 *
 *	rmiprobe [-n] [-t seconds] [-p b.d.f] [-a addr]
 *
 * With no flags it only asks the pad for its SMBus version and,
 * if it answers, reads its registers; -t then prints what the
 * fingers and the pointing stick do for so long.  The pad is no
 * PS/2 mouse meanwhile: at the end it is reset to be one again,
 * unless -n, so that it can be asked once more.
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

/* the pad has 8 windows onto its registers; get one for addr */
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
	b[2] = n > 0 ? n : 0;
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

	if((w = window(addr, -1)) < 0)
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
		mousectl("ps2intellimouse");
		mousectl("res 3");
		mousectl("accelerated");
	}
	out(base+Auxctl, auxctl);
	b[0] = pcicmd;
	b[1] = pcicmd>>8;
	pwrite(pci, b, 2, 4);
}

void
dump(char *s, uchar *p, int n)
{
	print("%s:", s);
	while(n-- > 0)
		print(" %.2ux", *p++);
	print("\n");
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
	fprint(2, "usage: rmiprobe [-n] [-t seconds] [-p bus.dev.fn] [-a addr]\n");
	exits("usage");
}

void
main(int argc, char **argv)
{
	char *dev, path[64];
	uchar b[64];
	int secs, v, size, nth, ob, i, nq;
	Fn *f1, *f3, *f12, *f;

	dev = "0.31.4";
	secs = 0;
	ARGBEGIN{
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
	if((f = fn(0x30)) != nil && rmiread(f->query, b, 2) == 0)
		dump("F30 query", b, 2);
	if((f = fn(0x3a)) != nil && rmiread(f->query, b, 2) == 0)
		dump("F3A query", b, 2);
	if((f = fn(0x11)) != nil && rmiread(f->query, b, 12) == 0)
		dump("F11 query", b, 12);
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
