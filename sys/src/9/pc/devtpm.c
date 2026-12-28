/*
 * trusted platform module, 1.2 or 2.0, behind the TIS (FIFO)
 * registers.  carries whole commands and replies; libtpm knows
 * what is in them.
 */
#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"io.h"
#include	"../port/error.h"

enum {
	Tispa	= 0xFED40000,
	Tissz	= 0x1000,		/* locality 0 */

	/* registers */
	Raccess	= 0x00,
		Avalid	= 1<<7,
		Aactive	= 1<<5,		/* write: give up the locality */
		Arequest = 1<<1,
	Rsts	= 0x18,			/* byte; burst count in the next two */
		Svalid	= 1<<7,
		Sready	= 1<<6,		/* write: abort, make ready */
		Sgo	= 1<<5,
		Savail	= 1<<4,
		Sexpect	= 1<<3,
	Rfifo	= 0x24,
	Rvid	= 0xF00,
	Rrev	= 0xF04,

	Hdrsz	= 10,			/* tag[2] len[4] code[4] */

	/* ms */
	Tshort	= 2*1000,
	Tcmd	= 3*60*1000,		/* a 1.2 chip makes keys slowly */
};

enum {
	Qdir,
	Qtpm,
};

static Dirtab tpmdir[] = {
	".",	{Qdir, 0, QTDIR},	0,	DMDIR|0555,
	"tpm",	{Qtpm, 0, QTEXCL},	0,	DMEXCL|0600,
};

typedef struct Tpm Tpm;
struct Tpm
{
	QLock;
	uchar	*reg;
	int	ndir;
	int	open;
	int	busy;		/* command sent, reply not read */
	uchar	*rp;		/* what is left of the reply */
	uchar	*ep;
	uchar	buf[4096];
};
static Tpm tpm;

#define	R8(r)	(*(uchar volatile*)(tpm.reg+(r)))
#define	R32(r)	(*(u32int volatile*)(tpm.reg+(r)))
#define	GET4(p)	((p)[0]<<24 | (p)[1]<<16 | (p)[2]<<8 | (p)[3])

/* wait until all of bits are on in register r */
static void
tiswait(int r, int bits, ulong ms)
{
	ulong t0;
	int i;

	t0 = MACHP(0)->ticks;
	for(i = 0; (R8(r) & bits) != bits; i++){
		if(i < 100)
			microdelay(10);
		else if(TK2MS(MACHP(0)->ticks - t0) > ms)
			error(Etimedout);
		else
			tsleep(&up->sleep, return0, nil, 10);
	}
}

/* how many bytes the fifo takes or gives now */
static int
tisburst(void)
{
	ulong t0;
	int i, n;

	t0 = MACHP(0)->ticks;
	for(i = 0; (n = R8(Rsts+1) | R8(Rsts+2)<<8) == 0; i++){
		if(i < 100)
			microdelay(10);
		else if(TK2MS(MACHP(0)->ticks - t0) > Tshort)
			error(Etimedout);
		else
			tsleep(&up->sleep, return0, nil, 10);
	}
	return n;
}

/* drop any command or reply; the chip stops what it is doing */
static void
tisidle(void)
{
	tpm.busy = 0;
	tpm.rp = tpm.ep = tpm.buf;
	R8(Rsts) = Sready;
}

static void
tissend(uchar *p, int n)
{
	int m;

	tiswait(Rsts, Sready, Tshort);
	while(n > 0){
		m = tisburst();
		if(m > n)
			m = n;
		n -= m;
		while(m-- > 0)
			R8(Rfifo) = *p++;
	}
	tiswait(Rsts, Svalid, Tshort);
	if(R8(Rsts) & Sexpect)
		error(Eio);
	R8(Rsts) = Sgo;
}

static uchar*
tisrecv(uchar *p, int n)
{
	int m;

	while(n > 0){
		tiswait(Rsts, Svalid|Savail, Tshort);
		m = tisburst();
		if(m > n)
			m = n;
		n -= m;
		while(m-- > 0)
			*p++ = R8(Rfifo);
	}
	return p;
}

static void
tpmreset(void)
{
	uchar *t;
	u32int id;

	tpm.ndir = 1;
	if((t = acpitable("TPM2")) != nil){
		/* start method */
		if(t[48] != 6){
			print("#T: no driver for this tpm's interface (%d)\n", t[48]);
			return;
		}
	} else if(acpitable("TCPA") == nil)
		return;
	if((tpm.reg = vmap(Tispa, Tissz)) == nil)
		return;
	id = R32(Rvid);
	if(id == ~0 || id == 0){
		vunmap(tpm.reg, Tissz);
		return;
	}
	print("#T: tpm %s vendor %.4ux device %.4ux rev %.2ux\n",
		t != nil? "2.0": "1.2", id & 0xFFFF, id>>16, R8(Rrev));
	tpm.ndir = nelem(tpmdir);
}

static Chan*
tpmattach(char *spec)
{
	return devattach('T', spec);
}

static Walkqid*
tpmwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, tpmdir, tpm.ndir, devgen);
}

static int
tpmstat(Chan *c, uchar *dp, int n)
{
	return devstat(c, dp, n, tpmdir, tpm.ndir, devgen);
}

static Chan*
tpmopen(Chan *c, int omode)
{
	c = devopen(c, omode, tpmdir, tpm.ndir, devgen);
	if(c->qid.type & QTDIR)
		return c;
	qlock(&tpm);
	if(waserror()){
		c->flag &= ~COPEN;
		qunlock(&tpm);
		nexterror();
	}
	if(tpm.open)
		error(Einuse);
	/* the firmware may hold it already */
	R8(Raccess) = Arequest;
	tiswait(Raccess, Avalid|Aactive, Tshort);
	tisidle();
	tpm.open = 1;
	poperror();
	qunlock(&tpm);
	return c;
}

static void
tpmclose(Chan *c)
{
	if((c->flag & COPEN) == 0 || (c->qid.type & QTDIR))
		return;
	qlock(&tpm);
	tisidle();
	memset(tpm.buf, 0, sizeof tpm.buf);
	R8(Raccess) = Aactive;
	tpm.open = 0;
	qunlock(&tpm);
}

static long
tpmread(Chan *c, void *a, long n, vlong)
{
	uchar *p;
	int len;

	if(c->qid.type & QTDIR)
		return devdirread(c, a, n, tpmdir, tpm.ndir, devgen);

	eqlock(&tpm);
	if(waserror()){
		tisidle();
		qunlock(&tpm);
		nexterror();
	}
	if(tpm.busy){
		tiswait(Rsts, Svalid|Savail, Tcmd);
		p = tisrecv(tpm.buf, Hdrsz);
		len = GET4(tpm.buf+2);
		if(len < Hdrsz || len > sizeof tpm.buf)
			error(Eio);
		p = tisrecv(p, len-Hdrsz);
		tisidle();
		tpm.ep = p;
	}
	if(n > tpm.ep - tpm.rp)
		n = tpm.ep - tpm.rp;
	memmove(a, tpm.rp, n);
	tpm.rp += n;
	poperror();
	qunlock(&tpm);
	return n;
}

static long
tpmwrite(Chan*, void *a, long n, vlong)
{
	if(n < Hdrsz || n > sizeof tpm.buf)
		error(Ebadarg);
	eqlock(&tpm);
	if(waserror()){
		tisidle();
		qunlock(&tpm);
		nexterror();
	}
	tisidle();
	memmove(tpm.buf, a, n);
	if(GET4(tpm.buf+2) != n)
		error(Ebadarg);
	tissend(tpm.buf, n);
	tpm.busy = 1;
	poperror();
	qunlock(&tpm);
	return n;
}

Dev tpmdevtab = {
	'T',
	"tpm",

	tpmreset,
	devinit,
	devshutdown,
	tpmattach,
	tpmwalk,
	tpmstat,
	tpmopen,
	devcreate,
	tpmclose,
	tpmread,
	devbread,
	tpmwrite,
	devbwrite,
	devremove,
	devwstat,
};
