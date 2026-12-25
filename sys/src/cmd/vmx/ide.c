#include <u.h>
#include <libc.h>
#include <thread.h>
#include "dat.h"
#include "fns.h"

typedef struct IDE IDE;
typedef struct IDEIO IDEIO;

struct IDEIO {
	QLock;
	Rendez;
	u8int rbuf[8192];
	u8int wbuf[1024];
	u16int rbufrp, rbufwp;
	u16int wbufrp, wbufwp;
	vlong addr;
	int cnt;
	u8int err, scratched, wr;
	enum {
		IIOIDLE,
		IIOBUSY,
	} state;
};

struct IDE {
	IDEIO io;
	enum {
		IDEPRESENT = 1,
		IDEKEEPFEAT = 2,
		IDEPIOREAD = 4,
		IDEPIOWRITE = 8,
		IDEATAPI = 16,	/* packet device (cd-rom) */
		IDEPKT = 32,	/* receiving a command packet */
		IDEPKTIN = 64,	/* packet data in phase */
		IDEPIDENT = 128,	/* identify packet device data */
	} flags;
	u8int stat, err, irq;
	u8int ctrl , feat;
	u8int sec, cnt;
	u16int cyl;
	u8int head;
	int fd;
	vlong size;
	int pcyl, phead, psec;	/* bios geometry */
	int acyl, ahead, asec;	/* ata default geometry: at most 16 heads */
	int lcyl, lhead, lsec;
	/* atapi */
	uchar pkt[12];
	int pktn;
	uchar *abuf;
	int alen, apos, aend, amax, acap;
	u8int skey, asc, ascq;
	/* bus master dma */
	int dmapend, dmawr, dmacnt;
	vlong dmaaddr;
} ide[4];

/* PIIX bus master registers, one set per channel */
static u8int bmcmd[2], bmstat[2] = {0x60, 0x60};
static u32int bmprd[2];

uchar ideint13[4*12];
static void atapisig(IDE *);
static void idedmarun(int);
static void atapicmd(IDE *, u8int);
static void atapiwr(IDE *, u16int);
static u16int atapird(IDE *);
int idediskno;
enum {
	Rdchunk = 128,	/* sectors per pread when reading */
	/* ctrl */
	IDESRST = 4,
	IDENIEN = 2,
	/* stat */
	IDEBUSY = 0x80,
	IDEDRDY = 0x40,
	IDEDSC = 0x10,
	IDEDRQ = 0x08,
	IDEERR = 0x01,
	/* error */
	IDEUNC = 0x40,
	IDEIDNF = 0x10,
	IDEABRT = 0x04,
};

static void
idereset(IDE *d)
{
	d->ctrl &= IDESRST;
	if((d->flags & IDEPRESENT) != 0){
		qlock(&d->io);
		while(d->io.state != IIOIDLE){
			d->io.scratched = 1;
			rwakeup(&d->io);
			rsleep(&d->io);
		}
		d->io.rbufrp = d->io.rbufwp = 0;
		d->io.scratched = 0;
		qunlock(&d->io);
		d->stat = IDEDRDY | IDEDSC;
		d->err = 1;
		d->flags &= IDEPRESENT | IDEKEEPFEAT | IDEATAPI;
		d->sec = d->cnt = 1;
		d->cyl = 0;
		d->head = 0xa0;
		d->feat = 0;
		if((d->flags & IDEATAPI) != 0)
			atapisig(d);
	}
}

static void
ideirq(IDE *d, int n)
{
	IDE *s;

	if(n >= 0)
		d->irq = n;
	s = (d - ide & ~1) + (d->head >> 4 & 1) + ide;
	irqline(14 + (d - ide)/2, s->irq && (s->ctrl & IDENIEN) == 0);
}

static vlong
getlba(IDE *d)
{
	int he;

	if((d->head & 0x40) != 0)
		return d->sec | d->cyl << 8 | (d->head & 0xf) << 24;
	if(d->sec == 0 || d->sec > d->lsec)
		return -1;
	he = d->head & 0xf;
	if(d->cyl >= d->lcyl || he >= d->lhead)
			return -1;
	return d->sec - 1 + (he + d->cyl * d->lhead) * d->lsec;

}

static void
idegoio(IDE *d, int wr)
{
	vlong addr;
	
	addr = getlba(d);
	if(addr < 0){
		vmerror("ide%zd: access to invalid sector address (access to CHS=(%#.4ux,%#ux,%#.2ux); geometry is (%#.4ux,%#ux,%#.2ux)", d-ide, d->cyl, d->head&0xf, d->sec, d->lcyl, d->lhead, d->lsec);
		postexc("#bp", NOERRC);
		d->stat = IDEDRDY | IDEDSC | IDEDRQ | IDEERR;
		d->err = IDEIDNF;
		ideirq(d, 1);
		return;
	}
	if(wr){
		d->stat = IDEDRDY | IDEDRQ | IDEDSC;
		d->flags |= IDEPIOWRITE;
	}else{
		d->stat = IDEDRDY | IDEBUSY | IDEDSC;
		d->flags |= IDEPIOREAD;
	}
	qlock(&d->io);
	while(d->io.state != IIOIDLE)
		rsleep(&d->io);
	d->io.addr = addr;
	d->io.cnt = (d->cnt - 1 & 0xff) + 1;
	d->io.err = 0;
	d->io.wr = wr;
	d->io.state = IIOBUSY;
	rwakeup(&d->io);
	qunlock(&d->io);
}

static void
ideincaddr(IDE *d)
{
	if((d->head & 0x40) != 0){
		if(d->sec++ == 255 && d->cyl++ == 65535)
			d->head = d->head + 1 & 0xf | d->head & 0xf0;
	}else{
		if(d->sec++ == d->lsec){
			d->sec = 1;
			if((d->head & 0xf) == d->lhead-1){
				d->head &= 0xf0;
				if(d->cyl++ == d->lcyl)
					d->cyl = 0;
			}else
				d->head++;
		}
	}
}

static void
idesecrend(IDE *d)
{
	if((d->flags & IDEPIOREAD) == 0){
		d->stat &= ~IDEDRQ;
		return;
	}
	ideincaddr(d);
	if(d->io.rbufwp == (u16int)(d->io.rbufrp + sizeof(d->io.rbuf) - 512))
		rwakeup(&d->io);
	if(--d->cnt == 0){
		d->stat &= ~(IDEBUSY|IDEDRQ);
		d->flags &= ~IDEPIOREAD;
	}else if(d->io.rbufrp == d->io.rbufwp){
		if(d->io.err != 0){
			d->stat = d->stat | IDEERR;
			d->err = d->io.err;
			ideirq(d, 1);
		}else
			d->stat = d->stat & ~IDEDRQ | IDEBUSY;
	}else
		ideirq(d, 1);
}

static void
idesecrdone(void *dp)
{
	IDE *d;
	
	d = dp;
	qlock(&d->io);
	d->stat = d->stat & ~IDEBUSY | IDEDRQ;
	if(d->io.err != 0){
		d->stat |= IDEERR;
		d->err = d->io.err;
	}
	ideirq(d, 1);
	qunlock(&d->io);
}

static void
idesecwend(IDE *d)
{
	ideincaddr(d);
	d->cnt--;
	if((u16int)(d->io.wbufwp - 512) == d->io.wbufrp)
		rwakeup(&d->io);
	if(d->io.wbufwp == (u16int)(d->io.wbufrp + sizeof(d->io.wbuf))){
		d->stat = d->stat & ~IDEDRQ | IDEBUSY;
	}else{
		if(d->cnt == 0)
			d->stat = d->stat & ~(IDEDRQ|IDEBUSY);
		ideirq(d, 1);
	}
}

static void
idesecwdone(void *dp)
{
	IDE *d;
	
	d = dp;
	qlock(&d->io);
	if(d->cnt == 0)
		d->stat = d->stat & ~(IDEDRQ|IDEBUSY);
	else
		d->stat = d->stat & ~IDEBUSY | IDEDRQ;
	ideirq(d, 1);
	qunlock(&d->io);
}

static void
ideioproc(void *dp)
{
	IDE *d;
	IDEIO *io;
	vlong a;
	uchar *p, *cbuf;
	int i, n, cbase, ccnt, r, done;
	
	d = dp;
	io = &d->io;
	threadsetname("ide");
	cbuf = emalloc(Rdchunk * 512);
	for(;;){
		qlock(io);
		io->state = IIOIDLE;
		rwakeup(io);
		while(io->state == IIOIDLE)
			rsleep(io);
		a = io->addr;
		n = io->cnt;
		qunlock(io);
		
		if(io->wr){
			for(i = 0; i < n; i++){
				qlock(io);
				while(!io->scratched && io->wbufrp == (io->wbufwp & ~511))
					rsleep(io);
				if(io->scratched){
					qunlock(io);
					break;
				}
				p = io->wbuf + (io->wbufrp & sizeof(io->wbuf) - 1);
				qunlock(io);
				if(pwrite(d->fd, p, 512, (a+i)*512) < 512)
					vmerror("ide%zd: write: %r", d - ide);
				qlock(io);
				done = io->wbufwp == (u16int)(io->wbufrp + sizeof(io->wbuf));
				io->wbufrp += 512;
				qunlock(io);
				if(done)
					sendnotif(idesecwdone, d);
			}
		}else{
			/*
			 * Read the command's sectors in chunks: one pread per
			 * sector is slow on devices with a high per-request cost
			 * (USB disks, remote files).
			 */
			cbase = ccnt = 0;
			for(i = 0; i < n; i++){
				if(i >= cbase + ccnt){
					cbase = i;
					ccnt = n - i;
					if(ccnt > Rdchunk)
						ccnt = Rdchunk;
					werrstr("eof");
					r = pread(d->fd, cbuf, ccnt * 512, (a+i)*512);
					if(r < 512){
						vmerror("ide%zd: read: %r", d - ide);
						qlock(io);
						io->err = IDEUNC;
						qunlock(io);
						sendnotif(idesecrdone, d);
						break;
					}
					ccnt = r / 512;
				}
				qlock(io);
				while(!io->scratched && io->rbufwp == (u16int)((io->rbufrp & ~511) + sizeof(io->rbuf)))
					rsleep(io);
				if(io->scratched){
					qunlock(io);
					break;
				}
				p = io->rbuf + (io->rbufwp & sizeof(io->rbuf) - 1);
				memmove(p, cbuf + (i - cbase) * 512, 512);
				done = io->rbufrp == io->rbufwp;
				io->rbufwp += 512;
				qunlock(io);
				if(done)
					sendnotif(idesecrdone, d);
			}
		}
	}
}

/*
 * ATAPI cd-rom: the packet command protocol (PIO only) and
 * the MMC commands that BIOSes and operating systems use to
 * read a data disc.
 */
enum {
	CDSEC = 2048,
	/* interrupt reason (sector count register) */
	IRCOD = 1,
	IRIO = 2,
	/* sense keys */
	SKNOTREADY = 2,
	SKILLEGAL = 5,
};

static void
atapisig(IDE *d)
{
	d->cnt = 1;
	d->sec = 1;
	d->cyl = 0xeb14;
}

static void
atapistr(uchar *p, char *s, int n)
{
	int i;
	char c;

	for(i = 0; i < n; i++){
		c = *s != 0 ? *s++ : ' ';
		p[i ^ 1] = c;
	}
}

static void
atapiident(IDE *d)
{
	uchar *p;

	p = d->abuf;
	memset(p, 0, 512);
	PUT16(p, 0, 0x85c0);	/* atapi, cd-rom, removable, 12 byte packets */
	atapistr(p+20, "VMX0000001", 20);
	atapistr(p+46, "1.0", 8);
	atapistr(p+54, "VMX CD-ROM", 40);
	PUT16(p, 98, 0x0200);	/* lba */
	PUT16(p, 106, 0x0006);	/* words 64-70, 88 valid */
	PUT16(p, 128, 0x0003);	/* pio 3, 4 */
	PUT16(p, 134, 120);
	PUT16(p, 136, 120);
	PUT16(p, 160, 0x001e);	/* ata/atapi 1-4 */
	PUT16(p, 164, 0x0010);	/* packet feature set */
	PUT16(p, 166, 0x4000);
	PUT16(p, 168, 0x4000);
	PUT16(p, 170, 0x0010);
	PUT16(p, 174, 0x4000);
}

static void
atapidone(IDE *d)
{
	d->flags &= ~(IDEPKT|IDEPKTIN|IDEPIDENT);
	d->stat = IDEDRDY|IDEDSC;
	d->cnt = IRIO|IRCOD;
	ideirq(d, 1);
}

static void
atapierr(IDE *d, int key, int asc, int ascq)
{
	d->skey = key;
	d->asc = asc;
	d->ascq = ascq;
	d->flags &= ~(IDEPKT|IDEPKTIN);
	d->stat = IDEDRDY|IDEDSC|IDEERR;
	d->err = key << 4 | IDEABRT;
	d->cnt = IRIO|IRCOD;
	ideirq(d, 1);
}

/* start the next piece of the data in phase */
static void
atapichunk(IDE *d)
{
	int n;

	n = d->alen - d->apos;
	if(n > d->amax)
		n = d->amax;
	d->aend = d->apos + n;
	d->cyl = n;
	d->cnt = IRIO;
	d->stat = IDEDRDY|IDEDSC|IDEDRQ;
	ideirq(d, 1);
}

/* reply with len bytes of d->abuf, cut to the allocation length */
static void
atapireply(IDE *d, int len, int alloc)
{
	if(len > alloc)
		len = alloc;
	if(len <= 0){
		atapidone(d);
		return;
	}
	d->alen = len + (len & 1);
	d->apos = 0;
	d->flags |= IDEPKTIN;
	atapichunk(d);
}

static void
atapibuf(IDE *d, int n)
{
	if(n > d->acap){
		d->abuf = realloc(d->abuf, n);
		if(d->abuf == nil)
			sysfatal("atapi: %r");
		d->acap = n;
	}
	memset(d->abuf, 0, n);
}

static u32int
be32(uchar *p)
{
	return p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static void
pbe16(uchar *p, u16int v)
{
	p[0] = v >> 8;
	p[1] = v;
}

static void
pbe32(uchar *p, u32int v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

static void
tocaddr(uchar *p, u32int lba, int msf)
{
	if(msf){
		lba += 150;
		p[0] = 0;
		p[1] = lba / (60*75);
		p[2] = lba / 75 % 60;
		p[3] = lba % 75;
	}else
		pbe32(p, lba);
}

static void
atapiread(IDE *d, u32int lba, u32int n, int alloc)
{
	vlong nsec;
	long len;

	nsec = d->size / CDSEC;
	if(lba >= nsec || n > nsec - lba){
		atapierr(d, SKILLEGAL, 0x21, 0);
		return;
	}
	if(n == 0){
		atapidone(d);
		return;
	}
	if(n > 512)	/* 1 MB per command is plenty */
		n = 512;
	len = n * CDSEC;
	atapibuf(d, len);
	if(pread(d->fd, d->abuf, len, (vlong)lba * CDSEC) != len){
		vmerror("ide%zd: cd read: %r", d - ide);
		atapierr(d, 3, 0x11, 0);	/* medium error, unrecovered read error */
		return;
	}
	atapireply(d, len, alloc);
}

static int
modepage2a(uchar *p)
{
	p[0] = 0x2a;
	p[1] = 0x12;
	p[4] = 0x71;	/* multisession, mode 2 form 1/2, audio play */
	p[6] = 0x29;	/* tray, eject, lock */
	pbe16(p+8, 706);	/* 4x */
	pbe16(p+12, 2);
	pbe16(p+14, 706);
	return 20;
}

static void
atapipacket(IDE *d)
{
	uchar *c, *p;
	int n, alloc, msf;
	u32int last;

	c = d->pkt;
	last = d->size / CDSEC - 1;
	vmdebug("ide%zd: atapi command %#.2ux", d - ide, c[0]);
	switch(c[0]){
	case 0x00:	/* test unit ready */
	case 0x1b:	/* start stop unit */
	case 0x1e:	/* prevent allow medium removal */
	case 0x2b:	/* seek */
	case 0xbb:	/* set cd speed */
		atapidone(d);
		return;
	case 0x03:	/* request sense */
		atapibuf(d, 18);
		p = d->abuf;
		p[0] = 0x70;
		p[2] = d->skey;
		p[7] = 10;
		p[12] = d->asc;
		p[13] = d->ascq;
		d->skey = d->asc = d->ascq = 0;
		atapireply(d, 18, c[4]);
		return;
	case 0x12:	/* inquiry */
		atapibuf(d, 36);
		p = d->abuf;
		p[0] = 0x05;
		p[1] = 0x80;
		p[2] = 0x00;
		p[3] = 0x21;
		p[4] = 31;
		memmove(p+8, "VMX     ", 8);
		memmove(p+16, "CD-ROM          ", 16);
		memmove(p+32, "1.0 ", 4);
		atapireply(d, 36, c[4]);
		return;
	case 0x25:	/* read capacity */
		atapibuf(d, 8);
		pbe32(d->abuf, last);
		pbe32(d->abuf+4, CDSEC);
		atapireply(d, 8, 8);
		return;
	case 0x28:	/* read(10) */
		atapiread(d, be32(c+2), c[7] << 8 | c[8], 1<<30);
		return;
	case 0xa8:	/* read(12) */
		atapiread(d, be32(c+2), be32(c+6), 1<<30);
		return;
	case 0x43:	/* read toc */
		alloc = c[7] << 8 | c[8];
		msf = c[1] & 2;
		atapibuf(d, 32);
		p = d->abuf;
		switch((c[2] & 0xf) != 0 ? c[2] & 0xf : c[9] >> 6){
		case 0:
			p[2] = 1;
			p[3] = 1;
			p[5] = 0x14;
			p[6] = 1;
			tocaddr(p+8, 0, msf);
			p[13] = 0x14;
			p[14] = 0xaa;
			tocaddr(p+16, last + 1, msf);
			pbe16(p, 18);
			atapireply(d, 20, alloc);
			return;
		case 1:
			p[2] = 1;
			p[3] = 1;
			p[5] = 0x14;
			p[6] = 1;
			tocaddr(p+8, 0, msf);
			pbe16(p, 10);
			atapireply(d, 12, alloc);
			return;
		}
		break;
	case 0x1a:	/* mode sense(6) */
	case 0x5a:	/* mode sense(10) */
		atapibuf(d, 64);
		p = d->abuf;
		n = c[0] == 0x1a ? 4 : 8;
		alloc = c[0] == 0x1a ? c[4] : c[7] << 8 | c[8];
		switch(c[2] & 0x3f){
		case 0x2a:
		case 0x3f:
			n += modepage2a(p + n);
			break;
		case 0x01:	/* read error recovery */
			p[n] = 0x01;
			p[n+1] = 0x0a;
			n += 12;
			break;
		default:
			atapierr(d, SKILLEGAL, 0x24, 0);
			return;
		}
		if(c[0] == 0x1a){
			p[0] = n - 1;
			p[1] = 0x01;
		}else{
			pbe16(p, n - 2);
			p[2] = 0x01;
		}
		atapireply(d, n, alloc);
		return;
	case 0x46:	/* get configuration */
		atapibuf(d, 16);
		p = d->abuf;
		pbe32(p, 12);
		pbe16(p+6, 0x0008);	/* current profile: cd-rom */
		p[10] = 0x03;	/* feature 0: profile list */
		p[11] = 4;
		pbe16(p+12, 0x0008);
		p[14] = 1;
		atapireply(d, 16, c[7] << 8 | c[8]);
		return;
	case 0x4a:	/* get event status notification */
		if((c[1] & 1) == 0){
			atapierr(d, SKILLEGAL, 0x24, 0);
			return;
		}
		atapibuf(d, 8);
		p = d->abuf;
		p[3] = 0x10;	/* supports media class */
		if((c[4] & 0x10) != 0){
			pbe16(p, 6);
			p[2] = 0x04;
			p[5] = 0x02;	/* media present */
			n = 8;
		}else{
			pbe16(p, 2);
			p[2] = 0x80;	/* no event available */
			n = 4;
		}
		atapireply(d, n, c[7] << 8 | c[8]);
		return;
	case 0x51:	/* read disc information */
		atapibuf(d, 34);
		p = d->abuf;
		pbe16(p, 32);
		p[2] = 0x0e;	/* complete session, finalised */
		p[3] = 1;
		p[4] = 1;
		p[5] = 1;
		p[6] = 1;
		atapireply(d, 34, c[7] << 8 | c[8]);
		return;
	case 0xbd:	/* mechanism status */
		atapibuf(d, 8);
		atapireply(d, 8, c[8] << 8 | c[9]);
		return;
	}
	atapierr(d, SKILLEGAL, 0x20, 0);	/* invalid command operation code */
}

static void
atapicmd(IDE *d, u8int cmd)
{
	switch(cmd){
	case 0x08:	/* device reset */
		d->flags &= ~(IDEPKT|IDEPKTIN);
		d->stat = IDEDRDY|IDEDSC;
		d->err = 1;
		atapisig(d);
		return;
	case 0xa0:	/* packet */
		if((d->feat & 1) != 0){	/* dma */
			atapierr(d, SKILLEGAL, 0x24, 0);
			return;
		}
		d->amax = d->cyl & ~1;
		if(d->amax == 0)
			d->amax = 0xfffe;
		d->pktn = 0;
		d->flags = d->flags & ~IDEPKTIN | IDEPKT;
		d->cnt = IRCOD;
		d->stat = IDEDRDY|IDEDSC|IDEDRQ;
		return;
	case 0xa1:	/* identify packet device */
		atapibuf(d, 512);
		atapiident(d);
		d->alen = 512;
		d->apos = 0;
		d->aend = 512;
		d->flags |= IDEPKTIN | IDEPIDENT;
		d->stat = IDEDRDY|IDEDSC|IDEDRQ;
		ideirq(d, 1);
		return;
	case 0xec:	/* identify: abort with the signature */
		atapisig(d);
		/* wet floor */
	default:
		d->stat = IDEDRDY|IDEDSC|IDEERR;
		d->err = IDEABRT;
		ideirq(d, 1);
	}
}

static void
atapiwr(IDE *d, u16int v)
{
	if((d->flags & IDEPKT) == 0)
		return;
	d->pkt[d->pktn++] = v;
	d->pkt[d->pktn++] = v >> 8;
	if(d->pktn == sizeof(d->pkt)){
		d->flags &= ~IDEPKT;
		d->stat = IDEDRDY|IDEDSC|IDEBUSY;
		atapipacket(d);
	}
}

static u16int
atapird(IDE *d)
{
	u16int v;

	if((d->flags & IDEPKTIN) == 0 || d->apos >= d->aend)
		return 0;
	v = GET16(d->abuf, d->apos);
	d->apos += 2;
	if(d->apos == d->aend){
		if(d->apos == d->alen){
			if((d->flags & IDEPIDENT) != 0){
				d->flags &= ~(IDEPKTIN|IDEPIDENT);
				d->stat = IDEDRDY|IDEDSC;
			}else
				atapidone(d);
		}else
			atapichunk(d);
	}
	return v;
}

int
mkidecd(char *fn)
{
	IDE *d;
	int fd;

	if(idediskno >= 4){
		werrstr("too many ide disks");
		return -1;
	}
	d = &ide[idediskno];
	d->io.Rendez.l = &d->io;
	fd = open(fn, OREAD);
	if(fd < 0)
		return -1;
	d->size = seek(fd, 0, 2);
	d->fd = fd;
	keeplock(fd);
	d->flags |= IDEPRESENT | IDEATAPI;
	idereset(d);
	idediskno++;
	return 0;
}

static void
idecmd(IDE *d, u8int cmd)
{
	u8int *p;
	vlong vl;

	if(cmd == 0)
		return;
	switch(cmd){
	case 0x90:
		break;
	default:
		if((d->flags & IDEPRESENT) == 0){
			vmerror("ide%zd: command %#ux issued to absent drive", d-ide, cmd);
			return;
		}
	}
	if((d->flags & IDEATAPI) != 0 && cmd != 0x90 && cmd != 0xef){
		atapicmd(d, cmd);
		return;
	}
	if(cmd >> 4 == 1 || cmd >> 4 == 7){
		/* relibrate / seek */
		d->stat = IDEDRDY|IDEDSC;
		ideirq(d, 1);
		return;
	}
	switch(cmd){
	case 0xc8: case 0xc9: case 0xca: case 0xcb: /* read/write dma */
		d->dmaaddr = getlba(d);
		if(d->dmaaddr < 0){
			d->stat = IDEDRDY|IDEDSC|IDEERR;
			d->err = IDEIDNF;
			ideirq(d, 1);
			break;
		}
		d->dmacnt = (d->cnt - 1 & 0xff) + 1;
		d->dmawr = cmd >= 0xca;
		d->dmapend = 1;
		d->stat = IDEDRDY|IDEDSC|IDEDRQ;
		idedmarun((d - ide) / 2);
		break;
	case 0x20: case 0x21: /* read (pio) */
		idegoio(d, 0);
		break;
	case 0x30: case 0x31: /* write (pio) */
		idegoio(d, 1);
		break;
	case 0x40: case 0x41: /* read verify */
		while(--d->cnt != 0)
			ideincaddr(d);
		d->stat = IDEDRDY|IDEDSC;
		ideirq(d, 1);
		break;
	case 0x90: /* diagnostics */
		d = (d - ide & ~1) + ide;
		d[0].err = 0;
		d[1].err = 0;
		if((d[0].flags & IDEATAPI) != 0)
			atapisig(&d[0]);
		if((d[1].flags & IDEATAPI) != 0)
			atapisig(&d[1]);
		if((d->flags & IDEPRESENT) != 0){
			d->stat = IDEDRDY|IDEDSC;
			ideirq(d, 1);
		}
		break;
	case 0x91: /* set translation mode */
		d->lhead = (d->head & 0xf) + 1;
		d->lsec = d->cnt;
		if(d->cnt != 0){
			vl = d->size / (d->lhead * d->lsec);
			d->lcyl = vl >= 65535 ? 65535 : vl;
		}
		d->stat = IDEDRDY|IDEDSC;
		ideirq(d, 1);
		break;
	case 0xec: /* identify */
		qlock(&d->io);
		while(d->io.state != IIOIDLE)
			rsleep(&d->io);
		p = d->io.rbuf + (d->io.rbufwp & sizeof(d->io.rbuf) - 1);
		d->io.rbufwp += 512;
		memset(p, 0, 512);
		strcpy((char*)p+20, "13149562358579393248");
		strcpy((char*)p+46, ".2.781  ");
		sprint((char*)p+54, "%-40s", "jhidks s");
		PUT16(p, 0, 0x40);
		PUT16(p, 2, d->acyl);
		PUT16(p, 6, d->ahead);
		PUT16(p, 8, d->asec << 9);
		PUT16(p, 10, 512);
		PUT16(p, 12, d->asec);
		PUT16(p, 98, 0x200);
		if(d->lsec != 0){
			PUT16(p, 106, 1);
			PUT16(p, 108, d->lcyl);
			PUT16(p, 110, d->lhead);
			PUT16(p, 112, d->lsec);
			PUT32(p, 114, d->lcyl * d->lhead * d->lsec);
		}
		PUT32(p, 120, d->size >= (u32int)-1 ? -1 : d->size);
		PUT16(p, 160, 7);
		PUT16(p, 98, 0x300);	/* lba, dma */
		PUT16(p, 106, GET16(p, 106) | 2);	/* words 64-70 valid */
		PUT16(p, 126, 0x0407);	/* multiword dma 0-2, 2 selected */
		PUT16(p, 128, 0x0003);	/* pio 3, 4 */
		PUT16(p, 130, 120);
		PUT16(p, 132, 120);
		PUT16(p, 134, 120);
		PUT16(p, 136, 120);
		qunlock(&d->io);
		d->stat = IDEDRDY|IDEDSC|IDEDRQ;
		ideirq(d, 1);
		break;
	case 0xef: /* set feature */
		switch(d->feat){
		case 1: case 0x81: /* enable/disable 8-bit transfers */
		case 2: case 0x82: /* enable/disable cache */
		case 3: /* set transfer mode */
			break;
		case 0x66: d->flags |= IDEKEEPFEAT; break; /* retain settings */
		case 0xcc: d->flags &= ~IDEKEEPFEAT; break; /* revert to default on reset */
		default:
			vmerror("ide%zd: unknown feature %#ux", d-ide, d->feat);
			d->stat = IDEDRDY|IDEDSC|IDEERR;
			d->err = IDEABRT;
			return;
		}
		d->stat = IDEDRDY|IDEDSC;
		break;
	case 0xe0: case 0xe1: case 0xe2: case 0xe3: /* standby, idle */
	case 0xe7: case 0xea: /* flush cache (ext): writes go straight to the file */
		d->stat = IDEDRDY|IDEDSC;
		ideirq(d, 1);
		break;
	case 0xa1: /* identify packet device: not a packet device */
		d->stat = IDEDRDY|IDEDSC|IDEERR;
		d->err = IDEABRT;
		ideirq(d, 1);
		break;
	default:
		vmerror("ide%zd: unknown command %#ux", d-ide, cmd);
		d->stat = IDEDRDY|IDEDSC|IDEERR;
		d->err = IDEABRT;
		ideirq(d, 1);
	}
}

u32int
ideio(int isin, u16int port, u32int val, int sz, void *)
{
	IDE *d, *e;
	u32int rc;

	d = &ide[2 * ((port & 0x80) == 0)];
	d += d->head >> 4 & 1;
	e = (d - ide ^ 1) + ide;
	if((port|0x80) != 0x1f0){
		if(sz != 1)
			vmerror("ide: access to port %#x with incorrect size %d", port, sz);
		val = (u8int) val;
	}
	if(isin && (d->flags & IDEPRESENT) == 0)
		return 0;
	switch(isin << 16 | port | 0x80){
	case 0x001f0:
		if((d->flags & IDEATAPI) != 0){
			atapiwr(d, val);
			if(sz == 4)
				atapiwr(d, val >> 16);
			return 0;
		}
		if((d->flags & IDEPIOWRITE) == 0)
			return 0;
		qlock(&d->io);
		PUT16(d->io.wbuf, d->io.wbufwp & sizeof(d->io.wbuf) - 1, (u16int)val);
		d->io.wbufwp += 2;
		if((d->io.wbufwp & 511) == 0)
			idesecwend(d);
		qunlock(&d->io);
		if(sz == 4)
			ideio(0, port, val >> 16, 2, nil);
		return 0;
	case 0x001f1: d->feat = e->feat = val; return 0;
	case 0x001f2: d->cnt = e->cnt = val; return 0;
	case 0x001f3: d->sec = e->sec = val; return 0;
	case 0x001f4: d->cyl = d->cyl & 0xff00 | val; e->cyl = e->cyl & 0xff00 | val; return 0;
	case 0x001f5: d->cyl = d->cyl & 0xff | val << 8; e->cyl = e->cyl & 0xff | val << 8; return 0;
	case 0x001f6: d->head = e->head = val | 0xa0; return 0;
	case 0x001f7: idecmd(d, val); return 0;
	case 0x003f6:
		d->ctrl = e->ctrl = val;
		if((val & IDESRST) != 0){
			idereset(d);
			idereset(e);
		}
		ideirq(d, -1);
		return 0;

	case 0x101f0:
		if((d->flags & IDEATAPI) != 0){
			rc = atapird(d);
			if(sz == 4)
				rc |= atapird(d) << 16;
			return rc;
		}
		qlock(&d->io);
		if(d->io.rbufrp != d->io.rbufwp){
			rc = GET16(d->io.rbuf, d->io.rbufrp & sizeof(d->io.rbuf)-1);
			d->io.rbufrp += 2;
			if((d->io.rbufrp & 511) == 0)
				idesecrend(d);
		}else
			rc = 0;
		qunlock(&d->io);
		if(sz == 4)
			rc |= ideio(1, port, 0, 2, nil) << 16;
		return rc;
	case 0x101f1: return d->err;
	case 0x101f2: return d->cnt;
	case 0x101f3: return d->sec;
	case 0x101f4: return (u8int)d->cyl;
	case 0x101f5: return d->cyl >> 8;
	case 0x101f6: return d->head;
	case 0x101f7:
		ideirq(d, 0);
	case 0x103f6:
		if((d->ctrl & IDESRST) != 0)
			return IDEBUSY;
		rc = d->stat;
		/* stupid hack to work around different expectations of how DRQ behaves on error */
		if((d->stat & IDEERR) != 0)
			d->stat &= ~IDEDRQ;
		return rc;
	default: return iowhine(isin, port, val, sz, "ide");
	}
}

static int
idegeom(vlong vsz, int *cp, int *hp, int *sp)
{
	int sz, c, h, s, t;
	int max;
	
	if(vsz >= 63*255*1023){
		*cp = 1023;
		*hp = 255;
		*sp = 63;
		return 0;
	}
	sz = vsz;
	max = 0;
	for(s = 63; s >= 1; s--)
		for(h = 1; h <= 16; h++){
			c = sz / (h * s);
			if(c >= 1023) c = 1023;
			t = c * h * s;
			if(t > max){
				max = t;
				*cp = c;
				*hp = h;
				*sp = s;
			}
		}
	return max == 0 ? -1 : 0;
}

int
mkideblk(char *fn)
{
	int fd;
	IDE *d;
	uchar *p;
	
	if(idediskno >= 4){
		werrstr("too many ide disks");
		return -1;
	}
	d = &ide[idediskno];
	d->io.Rendez.l = &d->io;
	fd = open(fn, ORDWR);
	if(fd < 0)
		return -1;
	d->size = seek(fd, 0, 2) >> 9;
	if(idegeom(d->size, &d->pcyl, &d->phead, &d->psec) < 0){
		werrstr("disk file too small");
		return -1;
	}
	/*
	 * the bios geometry of a big disk has 255 heads; the drive's own
	 * geometry has at most 16, or Windows takes cyl*heads*sec as the
	 * disk's size (8 GB) instead of the LBA sector count
	 */
	if(d->phead <= 16){
		d->acyl = d->pcyl;
		d->ahead = d->phead;
		d->asec = d->psec;
	}else{
		d->ahead = 16;
		d->asec = 63;
		d->acyl = d->size / (16*63) > 16383 ? 16383 : d->size / (16*63);
	}
	/* the current CHS translation starts as the default one, as on a real drive */
	d->lcyl = d->acyl;
	d->lhead = d->ahead;
	d->lsec = d->asec;
	if(idediskno < 2){
		cmos[0x12] |= 0xf << (1-idediskno) * 4;
		cmos[0x19 + idediskno] = 47;
	}
	p = ideint13 + idediskno * 12;
	PUT16(p, 0, 0x80 | idediskno);
	PUT32(p, 2, d->pcyl);
	PUT16(p, 6, d->psec);
	PUT16(p, 8, d->phead);
	PUT16(p, 10, 1);
	d->flags |= IDEPRESENT;
	d->fd = fd;
	keeplock(fd);
	d->dmapend = 0;
	idereset(&ide[idediskno]);
	idediskno++;
	proccreate(ideioproc, d, 8192);
	return 0;

}

/*
 * PIIX bus master DMA: the driver gives the drive a dma command and
 * starts the channel's engine, in either order; the whole transfer then
 * happens at once, between the image and guest memory, through the
 * physical region descriptor table.
 */
static void
idedmarun(int c)
{
	IDE *d;
	uchar *prd, *m;
	u32int a, n, flags;
	vlong off, left;
	int i;

	if((bmcmd[c] & 1) == 0)
		return;
	d = &ide[2 * c];
	d += d->head >> 4 & 1;
	if(!d->dmapend)
		return;
	d->dmapend = 0;
	off = d->dmaaddr * 512;
	left = (vlong)d->dmacnt * 512;
	for(i = 0; left > 0 && i < 8192; i++){
		prd = gptr(bmprd[c] + i * 8, 8);
		if(prd == nil)
			goto err;
		a = GET32(prd, 0);
		n = GET16(prd, 4);
		flags = GET16(prd, 6);
		if(n == 0)
			n = 0x10000;
		if(n > left)
			n = left;
		m = gptr(a, n);
		if(m == nil)
			goto err;
		if(d->dmawr){
			if(pwrite(d->fd, m, n, off) != n)
				goto ioerr;
		}else{
			if(pread(d->fd, m, n, off) != n)
				goto ioerr;
		}
		off += n;
		left -= n;
		if((flags & 0x8000) != 0)
			break;
	}
	bmstat[c] = bmstat[c] & ~1 | 4;
	d->stat = IDEDRDY|IDEDSC;
	ideirq(d, 1);
	return;
ioerr:
	vmerror("ide%zd: dma: %r", d - ide);
	d->stat = IDEDRDY|IDEDSC|IDEERR;
	d->err = IDEUNC;
	bmstat[c] = bmstat[c] & ~1 | 4;
	ideirq(d, 1);
	return;
err:
	vmerror("ide%zd: dma: bad descriptor table at %#ux", d - ide, bmprd[c]);
	d->stat = IDEDRDY|IDEDSC|IDEERR;
	d->err = IDEABRT;
	bmstat[c] = bmstat[c] & ~1 | 6;
	ideirq(d, 1);
}

/* the bus master function's i/o bar: 8 ports per channel */
u32int
idebmio(int isin, u16int port, u32int val, int sz, void *)
{
	int c;

	c = port >> 3 & 1;
	switch(isin << 16 | port & 7){
	case 0:
		if((val & 1) != 0 && (bmcmd[c] & 1) == 0){
			bmcmd[c] = val & 9;
			bmstat[c] |= 1;
			idedmarun(c);
		}else{
			bmcmd[c] = val & 9;
			if((val & 1) == 0)
				bmstat[c] &= ~1;
		}
		return 0;
	case 2:
		bmstat[c] = bmstat[c] & ~(val & 6) & ~0x60 | val & 0x60;
		return 0;
	case 4:
		if(sz == 4)
			bmprd[c] = val & ~3;
		else
			bmprd[c] = bmprd[c] & ~(0xff << 8 * (port & 3)) | (val & 0xff) << 8 * (port & 3);
		return 0;
	case 5: case 6: case 7:
		bmprd[c] = bmprd[c] & ~(0xff << 8 * (port & 3)) | (val & 0xff) << 8 * (port & 3);
		return 0;
	case 0x10000: return bmcmd[c];
	case 0x10002: return bmstat[c];
	case 0x10004:
		return sz == 4 ? bmprd[c] : bmprd[c] >> 8 * (port & 3);
	case 0x10005: case 0x10006: case 0x10007:
		return bmprd[c] >> 8 * (port & 3);
	}
	return iowhine(isin, port, val, sz, "ide bus master");
}
