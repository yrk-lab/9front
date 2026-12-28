#include <u.h>
#include <libc.h>
#include <thread.h>
#include "dat.h"
#include "fns.h"

/*
 * Realtek RTL8139 fast ethernet, through I/O ports and a memory BAR:
 * Windows XP and 10 drive it with their own drivers.
 */

enum {
	Idr = 0x00,
	Tsd = 0x10,
	Tsad = 0x20,
	Rbstart = 0x30,
	Cr = 0x37,
	Capr = 0x38,
	Cbr = 0x3a,
	Imr = 0x3c,
	Isr = 0x3e,
	Tcr = 0x40,
	Rcr = 0x44,
	Tctr = 0x48,
	Mpc = 0x4c,
	Cr9346 = 0x50,
	Msr = 0x58,
	Tsall = 0x60,
	Bmcr = 0x62,
	Bmsr = 0x64,
	Anar = 0x66,
	Anlpar = 0x68,
	Aner = 0x6a,
	Cscr = 0x74,

	/* Cr */
	Rst = 0x10,
	Re = 0x08,
	Te = 0x04,
	Bufe = 0x01,

	/* Isr, Imr */
	Rok = 0x0001,
	Tok = 0x0004,

	/* Tsd */
	Own = 0x2000,
	Tstok = 0x8000,

	/* Rcr */
	Aap = 0x01,
	Apm = 0x02,
	Am = 0x04,
	Ab = 0x08,
	Wrap = 0x80,

	/* rx header status */
	Rxsok = 0x0001,
	Rxbar = 0x2000,
	Rxpam = 0x4000,
	Rxmar = 0x8000,

	Version = 0x74000000,	/* RTL8139C */
	Versionmask = 0x7cc00000,

	Mmiobase = 0xfebff000,	/* memory BAR of the first card, next ones below */

	/* 93C46 states */
	EEidle = 0,
	EEcmd,
	EEread,
	EEskip,
};

typedef struct Rtl Rtl;
struct Rtl {
	QLock;
	Rendez room;	/* the receive ring may have room again */
	PCIDev *pci;
	int fd;
	uchar mac[6];
	uchar r[256];
	u16int cbr;
	vlong tctr0;

	u16int ee[64];
	int eemode, eetick, eeaddr, eesk, eedo;
	u16int eein, eeout;
	uintptr mmio;
	int intr;	/* what rtlirq last asked for */
};

static Rtl *rtls[8];
static int nrtl;

static u32int crctab[256];

static u32int
ethercrc(uchar *p, int n)
{
	u32int c;
	int i, j;

	if(crctab[1] == 0)
		for(i = 0; i < 256; i++){
			c = i;
			for(j = 0; j < 8; j++)
				c = (c & 1) != 0 ? c >> 1 ^ 0xedb88320 : c >> 1;
			crctab[i] = c;
		}
	c = ~0;
	while(n-- > 0)
		c = crctab[(c ^ *p++) & 0xff] ^ c >> 8;
	return ~c;
}

static void
rtlirq_(void *a)
{
	Rtl *d;

	d = a;
	pciirq(d->pci, (GET16(d->r, Isr) & GET16(d->r, Imr)) != 0);
}

/*
 * Is the interrupt line to change?  Called with d locked; when it returns
 * 1, call sendnotif(rtlirq_, d), which looks at the registers again, so
 * the last one of several gets it right.  Most packets find the
 * line up already and need no switch to the main proc.
 */
static int
intrchange(Rtl *d)
{
	int s;

	s = (GET16(d->r, Isr) & GET16(d->r, Imr)) != 0;
	if(s == d->intr)
		return 0;
	d->intr = s;
	return 1;
}

/* from the guest's accesses, with d locked: these run in the exit proc */
static void
rtlirq(Rtl *d)
{
	if(intrchange(d))
		sendnotif(rtlirq_, d);
}

static int
rxsize(Rtl *d)
{
	return 8192 << (GET32(d->r, Rcr) >> 11 & 3);
}

static void
setbufe(Rtl *d)
{
	if((GET16(d->r, Capr) + 16 & 0xffff) % rxsize(d) == d->cbr)
		d->r[Cr] |= Bufe;
	else
		d->r[Cr] &= ~Bufe;
}

static void
rtlreset(Rtl *d, int irq)
{
	int i;

	memset(d->r, 0, sizeof(d->r));
	memmove(d->r + Idr, d->mac, 6);
	for(i = 0; i < 4; i++)
		PUT32(d->r, Tsd + 4*i, Own);
	d->r[Cr] = Bufe;
	PUT16(d->r, Capr, 0xfff0);
	d->cbr = 0;
	PUT32(d->r, Tcr, Version);
	PUT16(d->r, Bmcr, 0x1000);
	PUT16(d->r, Bmsr, 0x782d);
	PUT16(d->r, Anar, 0x05e1);
	PUT16(d->r, Anlpar, 0x05e1);
	PUT16(d->r, Aner, 0x0001);
	PUT16(d->r, Cscr, 0x0340);	/* link at 100, heartbeat, LD */
	d->tctr0 = nanosec();
	d->eemode = EEidle;
	if(irq)
		rtlirq(d);
}

static void
rtltx(Rtl *d, int n)
{
	u32int tsd, len;
	uchar *p, buf[1600];

	tsd = GET32(d->r, Tsd + 4*n);
	if((tsd & Own) != 0 || (d->r[Cr] & Te) == 0)
		return;
	len = tsd & 0x1fff;
	if(len > sizeof(buf)){
		vmerror("rtl8139: packet too long (%ud)", len);
		len = sizeof(buf);
	}
	p = gptr(GET32(d->r, Tsad + 4*n), len);
	if(p == nil){
		vmerror("rtl8139: tx buffer %#ux not in memory", GET32(d->r, Tsad + 4*n));
		return;
	}
	memmove(buf, p, len);
	if(len < 60){
		memset(buf + len, 0, 60 - len);
		len = 60;
	}
	vmdebug("rtl8139: tx %d bytes, descriptor %d", len, n);
	if(write(d->fd, buf, len) < len)
		vmerror("rtl8139: write: %r");
	PUT32(d->r, Tsd + 4*n, tsd | Own | Tstok);
	PUT16(d->r, Isr, GET16(d->r, Isr) | Tok);
	rtlirq(d);
}

/* write n bytes at offset off of the receive ring */
static void
rxput(Rtl *d, int off, uchar *b, int n)
{
	int size, m;
	uchar *p;

	size = rxsize(d);
	while(n > 0){
		m = n;
		if((GET32(d->r, Rcr) & Wrap) == 0){
			off %= size;
			if(m > size - off)
				m = size - off;
		}
		p = gptr(GET32(d->r, Rbstart) + off, m);
		if(p == nil){
			vmerror("rtl8139: rx buffer not in memory");
			return;
		}
		memmove(p, b, m);
		b += m;
		off += m;
		n -= m;
	}
}

/*
 * Put a packet into the receive ring; -1 if there is no room for it now.
 * A real card drops it then, but to the guest's TCP a loss means a slow
 * network, and here the packets can wait in the ethernet's queue.
 */
static int
rtlrx(Rtl *d, uchar *b, int n)
{
	static uchar bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
	u32int rcr, crc;
	int size, used, need, st;
	uchar hdr[4], c[4];

	if((d->r[Cr] & Re) == 0)
		return 0;
	rcr = GET32(d->r, Rcr);
	if(memcmp(b, bcast, 6) == 0){
		if((rcr & Ab) == 0)
			return 0;
		st = Rxbar;
	}else if((b[0] & 1) != 0){
		if((rcr & Am) == 0)
			return 0;
		st = Rxmar;
	}else if(memcmp(b, d->mac, 6) == 0){
		if((rcr & (Apm|Aap)) == 0)
			return 0;
		st = Rxpam;
	}else{
		if((rcr & Aap) == 0)
			return 0;
		st = 0;
	}
	if(n < 60){
		memset(b + n, 0, 60 - n);
		n = 60;
	}
	size = rxsize(d);
	used = (d->cbr - ((GET16(d->r, Capr) + 16 & 0xffff) % size) + size) % size;
	need = n + 8 + 3 & ~3;
	if(need >= size - used)
		return -1;
	vmdebug("rtl8139: rx %d bytes at %#ux", n, d->cbr);
	PUT16(hdr, 0, st | Rxsok);
	PUT16(hdr, 2, n + 4);
	crc = ethercrc(b, n);
	PUT32(c, 0, crc);
	rxput(d, d->cbr, hdr, 4);
	rxput(d, d->cbr + 4, b, n);
	rxput(d, d->cbr + 4 + n, c, 4);
	d->cbr = (d->cbr + need) % size;
	d->r[Cr] &= ~Bufe;
	PUT16(d->r, Isr, GET16(d->r, Isr) | Rok);
	return 0;
}

static void
rtlrproc(void *a)
{
	Rtl *d;
	uchar buf[1600];
	int n, irq;

	d = a;
	threadsetname("rtl8139 rx");
	for(;;){
		n = read(d->fd, buf, 1536);
		if(n <= 0){
			vmerror("rtl8139: read: %r");
			threadexits("read");
		}
		if(n < 14)
			continue;
		qlock(d);
		while(rtlrx(d, buf, n) < 0)
			rsleep(&d->room);
		irq = intrchange(d);
		qunlock(d);
		if(irq)
			sendnotif(rtlirq_, d);	/* not with d locked */
	}
}

/* 93C46 serial EEPROM, read only */
static void
eeclock(Rtl *d, int di)
{
	switch(d->eemode){
	case EEidle:
		if(di){
			d->eemode = EEcmd;
			d->eetick = 0;
			d->eein = 0;
		}
		break;
	case EEcmd:
		d->eein = d->eein << 1 | di;
		if(++d->eetick < 8)
			break;
		d->eeaddr = d->eein & 63;
		d->eetick = 0;
		switch(d->eein >> 6 & 3){
		case 2:
			d->eemode = EEread;
			d->eeout = d->ee[d->eeaddr];
			d->eedo = 0;
			break;
		case 1:
			d->eemode = EEskip;	/* write: ignored */
			break;
		default:
			d->eemode = EEidle;
		}
		break;
	case EEread:
		d->eedo = d->eeout >> 15 & 1;
		d->eeout <<= 1;
		if(++d->eetick == 16){
			d->eetick = 0;
			d->eeaddr = d->eeaddr + 1 & 63;
			d->eeout = d->ee[d->eeaddr];
		}
		break;
	case EEskip:
		if(++d->eetick == 16)
			d->eemode = EEidle;
		break;
	}
}

static void
ee9346(Rtl *d, u8int v)
{
	int sk;

	switch(v >> 6){
	case 1:	/* auto-load: back to normal at once */
		v &= 0x3f;
		break;
	case 2:
		if((v & 8) == 0){
			d->eemode = EEidle;
			d->eesk = 0;
			break;
		}
		sk = (v & 4) != 0;
		if(sk && !d->eesk)
			eeclock(d, (v & 2) != 0);
		d->eesk = sk;
		break;
	}
	d->r[Cr9346] = v & ~1;
}

static u8int
rd8(Rtl *d, int a)
{
	int i, s;

	switch(a){
	case Cbr: return d->cbr;
	case Cbr+1: return d->cbr >> 8;
	case Cr9346:
		return d->r[a] | ((d->r[a] >> 6) == 2 ? d->eedo : 0);
	case Tsall:
	case Tsall+1:
		s = 0;
		for(i = 0; i < 4; i++){
			if((GET32(d->r, Tsd + 4*i) & Own) != 0)
				s |= 1 << i;
			if((GET32(d->r, Tsd + 4*i) & Tstok) != 0)
				s |= 1 << 12+i;
		}
		return a == Tsall ? s : s >> 8;
	case Tctr: case Tctr+1: case Tctr+2: case Tctr+3:
		return (u32int)((nanosec() - d->tctr0) * 33 / 1000) >> 8*(a - Tctr);
	}
	return d->r[a];
}

static void
wr8(Rtl *d, int a, u8int v)
{
	switch(a){
	case Isr: case Isr+1:
		d->r[a] &= ~v;
		return;
	case Cr:
		if((v & Rst) != 0){
			rtlreset(d, 1);
			return;
		}
		d->r[a] = d->r[a] & Bufe | v & (Re|Te);
		return;
	case Cr9346:
		ee9346(d, v);
		return;
	case Mpc: case Mpc+1: case Mpc+2: case Mpc+3:
		PUT32(d->r, Mpc, 0);
		return;
	case Tctr: case Tctr+1: case Tctr+2: case Tctr+3:
		d->tctr0 = nanosec();
		return;
	case Tcr+3:
		d->r[a] = v & ~(Versionmask >> 24) | d->r[a] & Versionmask >> 24;
		return;
	case Tcr+2:
		d->r[a] = v & ~(Versionmask >> 16 & 0xff) | d->r[a] & Versionmask >> 16 & 0xff;
		return;
	case Cbr: case Cbr+1: case Tsall: case Tsall+1: case Bmsr: case Bmsr+1:
	case Msr: case Anlpar: case Anlpar+1: case Aner: case Aner+1:
		return;
	}
	d->r[a] = v;
}

static u32int
rtlio(int isin, u16int port, u32int val, int sz, void *a)
{
	Rtl *d;
	int i;
	u32int r;

	d = a;
	port &= 0xff;
	if(port + sz > 256)
		return iowhine(isin, port, val, sz, "rtl8139");
	qlock(d);
	r = 0;
	if(isin){
		for(i = 0; i < sz; i++)
			r |= rd8(d, port + i) << 8*i;
	}else{
		for(i = 0; i < sz; i++)
			wr8(d, port + i, val >> 8*i);
		for(i = 0; i < 4; i++)
			if(port < Tsd + 4*i + 4 && port + sz > Tsd + 4*i)
				rtltx(d, i);
		if(port < Capr + 2 && port + sz > Capr || port < Cr + 1 && port + sz > Cr)
			setbufe(d);
		if(port < Rcr + 4 && port + sz > Rbstart)
			rwakeup(&d->room);
		if(port < Isr + 2 && port + sz > Imr)
			rtlirq(d);
	}
	qunlock(d);
	if(isin)
		vmdebug("rtl8139: in %#.2ux/%d = %#ux", port, sz, r);
	else
		vmdebug("rtl8139: out %#.2ux/%d %#ux", port, sz, val);
	return r;
}

/* the same registers through the memory BAR, which Windows uses */
static int
rtlmmio(uintptr pa, void *val, int sz, int wr)
{
	uvlong *vp;
	Rtl *d;
	int i;

	vp = val;
	for(i = 0; i < nrtl; i++){
		d = rtls[i];
		if(pa >= d->mmio && pa < d->mmio + 256){
			if(wr)
				rtlio(0, pa - d->mmio, *vp, sz, d);
			else
				*vp = rtlio(1, pa - d->mmio, 0, sz, d);
			return 0;
		}
	}
	if(!wr)
		*vp = 0;
	return 0;
}

int
mkrtl8139(char *net)
{
	Rtl *d;
	int hdr;

	d = emalloc(sizeof(Rtl));
	d->fd = netopen(net, d->mac, &hdr);
	if(d->fd < 0)
		return -1;
	if(hdr){
		werrstr("rtl8139: no hdr! backend");
		return -1;
	}
	d->room.l = d;
	d->ee[0] = 0x8129;
	d->ee[1] = 0x10ec;
	d->ee[2] = 0x8139;
	d->ee[7] = d->mac[0] | d->mac[1] << 8;
	d->ee[8] = d->mac[2] | d->mac[3] << 8;
	d->ee[9] = d->mac[4] | d->mac[5] << 8;
	d->pci = mkpcidev(allocbdf(), 0x8139 << 16 | 0x10ec, 0x02000010, 1);
	d->pci->subid = 0x813910ec;
	mkpcibar(d->pci, BARIO, 0, 256, rtlio, d);
	if(nrtl == nelem(rtls)){
		werrstr("rtl8139: too many cards");
		return -1;
	}
	d->mmio = Mmiobase - nrtl * BY2PG;
	mkpcibar(d->pci, BARMEM32, d->mmio, BY2PG, nil, nil);
	mkregion(d->mmio, d->mmio + BY2PG, REGR|REGW)->mmio = rtlmmio;
	rtls[nrtl++] = d;
	rtlreset(d, 0);
	proccreate(rtlrproc, d, 8192);
	return 0;
}
