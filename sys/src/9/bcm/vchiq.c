/*
 * VCHIQ, the message link to the firmware of the VideoCore: enough of
 * it for one service, opened from this side.
 *
 * Each side has a ring of messages in shared memory, made of slots of
 * 4K; the reader gives a slot back once it has read all of it. An
 * event is a flag in that memory, with a doorbell for a side that
 * says it sleeps. Large data go by DMA (bulk), which the firmware
 * does, from a list of pages this side hands it.
 *
 * The layout and the order of things are Linux's (vchiq_core.c,
 * vchiq_arm.c), version 8. The firmware takes the shared memory's
 * address once: after a kexec from a kernel that used the link it
 * says no until the machine is reset.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/error.h"
#include "vchiq.h"

#define	DOORBELL	(VIRTIO+0xB840)
#define	Fourcc(s)	((s)[0]<<24 | (s)[1]<<16 | (s)[2]<<8 | (s)[3])

enum {
	IRQdoorbell	= IRQbasic + 2,
	Bell0		= 0x00/4,	/* the firmware's to us; reading clears it */
	Rung		= 1<<2,
	Bell2		= 0x08/4,	/* ours to it */

	Version		= 8,
	Minversion	= 3,
	Slotsz		= 4096,
	Maxslots	= 128,
	Sideslots	= 64,
	Ndebug		= 11,
	Nside		= 32,		/* slots of a side, the first for synchronous messages */
	Nfrag		= 64,		/* for reads of partial cache lines: we do none */
	Fragsz		= 2*64,
	Memsz		= (1+2*Nside)*Slotsz + Nfrag*Fragsz,

	/* messages: type<<24 | from<<12 | to */
	Mpad		= 0,
	Mconnect,
	Mopen,
	Mopenack,
	Mclose,
	Mdata,
	Mbulkrx,
	Mbulktx,
	Mbulkrxdone,
	Mbulktxdone,

	Port		= 1,	/* our end of the service */
	Timeout		= 3000,	/* ms */
};

typedef struct Event Event;
typedef struct Side Side;
typedef struct Zero Zero;
typedef struct Msg Msg;

/* as the firmware has them: the compiler would align a struct in one to 8 */
#pragma pack on
struct Event
{
	u32int	armed;
	u32int	fired;
	u32int	unused;
};

struct Side
{
	u32int	ready;
	u32int	first, last, sync;	/* slots */
	Event	trigger;	/* there are messages */
	u32int	txpos;		/* bytes sent */
	Event	recycle;	/* a slot came back */
	u32int	nrecycle;	/* slots put into queue so far */
	Event	synctrigger;
	Event	syncrelease;
	u32int	queue[Sideslots];
	u32int	debug[Ndebug];
};

struct Zero		/* slot 0 */
{
	u32int	magic;
	u16int	version, minversion;
	u32int	zerosz, slotsz, maxslots, sideslots;
	u32int	frags, nfrag;
	Side	vc, arm;
	u32int	slots[Maxslots];
};

struct Msg
{
	u32int	id;
	u32int	size;
	uchar	data[1];
};
#pragma pack off

static struct {
	QLock;		/* sending */
	int	init;	/* 1 up, -1 failed */
	uchar	*mem;	/* uncached */
	Zero	*z;
	uchar	*tx, *rx;	/* the slots being written and read */
	ulong	txpos, rxpos;
	ulong	navail;		/* as nrecycle, that we know of */
	Rendez	work, slot, conn;
	int	connected;
	Vchi	*v;
} vc;

static u32int *bell = (u32int*)DOORBELL;

/* sleep until f, no longer than ms, and not cut short by a note: 0, or -1 */
int
vcwaitfor(Rendez *r, int (*f)(void*), void *a, int ms)
{
	ulong t;
	int left;

	t = MACHP(0)->ticks;
	while(!f(a)){
		left = ms - TK2MS(MACHP(0)->ticks - t);
		if(left <= 0)
			return -1;
		while(waserror())
			;
		tsleep(r, f, a, left);
		poperror();
	}
	return 0;
}

static void
signal(Event *e)
{
	coherence();
	e->fired = 1;
	coherence();
	if(e->armed)
		bell[Bell2] = 0;
}

static void
interrupt(Ureg*, void*)
{
	if(bell[Bell0] & Rung)
		wakeup(&vc.work);
}

static int
haswork(void*)
{
	return vc.z->arm.trigger.fired || vc.z->arm.recycle.fired;
}

static int
hasslot(void*)
{
	return (vc.navail - vc.txpos/Slotsz) % (1<<20) != 0;	/* txpos wraps */
}

static int
stride(int n)
{
	return (n + 8 + 7) & ~7;
}

/* a message of n bytes in the ring, complete but for the receiver knowing; vc locked */
static Msg*
reserve(ulong id, int n)
{
	Side *s;
	Msg *m;
	int room;

	s = &vc.z->arm;
	n = stride(n);
	room = Slotsz - vc.txpos%Slotsz;
	if(vc.txpos%Slotsz != 0 && n > room){
		m = (Msg*)(vc.tx + vc.txpos%Slotsz);
		m->id = Mpad<<24;
		m->size = room - 8;
		vc.txpos += room;
	}
	if(vc.txpos%Slotsz == 0){
		if(!hasslot(nil)){
			coherence();
			s->txpos = vc.txpos;
			signal(&vc.z->vc.trigger);
			if(vcwaitfor(&vc.slot, hasslot, nil, Timeout) < 0)
				return nil;
		}
		vc.tx = vc.mem + s->queue[vc.txpos/Slotsz % Sideslots]*Slotsz;
	}
	m = (Msg*)(vc.tx + vc.txpos%Slotsz);
	m->id = id;
	vc.txpos += n;
	return m;
}

static int
send(ulong id, void *a, int n)
{
	Msg *m;

	if(stride(n) > Slotsz)
		return -1;
	qlock(&vc);
	if((m = reserve(id, n)) == nil){
		qunlock(&vc);
		print("vchiq: the firmware does not read its messages\n");
		return -1;
	}
	memmove(m->data, a, n);
	m->size = n;
	coherence();
	vc.z->arm.txpos = vc.txpos;
	signal(&vc.z->vc.trigger);
	qunlock(&vc);
	return 0;
}

static void
message(Msg *m, int n)
{
	Vchi *v;
	int i, type;

	type = m->id>>24;
	v = vc.v;
	switch(type){
	case Mpad:
		return;
	case Mconnect:
		vc.connected = 1;
		wakeup(&vc.conn);
		return;
	}
	if(v == nil || (m->id & 0xFFF) != Port)
		return;
	switch(type){
	case Mopenack:
		v->msgid = Port<<12 | (m->id>>12 & 0xFFF);
		v->open = 1;
		wakeup(&vc.conn);
		break;
	case Mclose:
		v->open = -1;
		wakeup(&vc.conn);
		for(i = 0; i < 2; i++){
			v->bulk[i].busy = 0;
			wakeup(&v->bulk[i]);
		}
		print("vchiq: the firmware closed the service\n");
		break;
	case Mdata:
		if(v->open == 1)
			v->recv(m->data, n);
		break;
	case Mbulktxdone:
	case Mbulkrxdone:
		i = type == Mbulktxdone ? Vctx : Vcrx;
		v->bulk[i].actual = *(u32int*)m->data;
		coherence();
		v->bulk[i].busy = 0;
		wakeup(&v->bulk[i]);
		break;
	}
}

/* read what the firmware sent, and give back its slots */
static void
receive(void)
{
	Side *s;
	Msg *m;
	ulong e;
	int slot, n;

	s = &vc.z->vc;
	e = s->txpos;
	coherence();
	while(vc.rxpos != e){
		slot = s->queue[vc.rxpos/Slotsz % Sideslots];
		if(slot < s->first || slot > s->last){
			print("vchiq: bad slot %d\n", slot);
			vc.rxpos = e;
			return;
		}
		m = (Msg*)(vc.mem + slot*Slotsz + vc.rxpos%Slotsz);
		n = m->size;
		if(n < 0 || n > Slotsz-8 || vc.rxpos%Slotsz + stride(n) > Slotsz){
			print("vchiq: bad message %#ux size %#ux\n", m->id, m->size);
			vc.rxpos = e;
			return;
		}
		message(m, n);
		vc.rxpos += stride(n);
		if(vc.rxpos%Slotsz == 0){
			s->queue[s->nrecycle % Sideslots] = slot;
			coherence();
			s->nrecycle++;
			signal(&s->recycle);
		}
	}
}

static void
vchiqproc(void*)
{
	Side *s;

	s = &vc.z->arm;
	while(waserror())
		;
	for(;;){
		s->trigger.armed = 1;
		s->recycle.armed = 1;
		coherence();
		/* the time is for a doorbell lost */
		tsleep(&vc.work, haswork, nil, 1000);
		s->trigger.armed = 0;
		s->recycle.armed = 0;
		coherence();
		if(s->recycle.fired){
			s->recycle.fired = 0;
			coherence();
			vc.navail = s->nrecycle;
			wakeup(&vc.slot);
		}
		if(s->trigger.fired){
			s->trigger.fired = 0;
			coherence();
			receive();
		}
	}
}

static int
isconnected(void*)
{
	return vc.connected;
}

static char*
vchiqinit(void)
{
	static char no[] = "no link to the firmware";
	Zero *z;
	Side *s;
	uchar *p;
	int i;

	if(vc.init != 0)
		return vc.init > 0 ? nil : no;
	vc.init = -1;
	/* the firmware keeps it, so it is never freed */
	if((p = mallocalign(Memsz, BY2PG, 0, 0)) == nil)
		return Enomem;
	memset(p, 0, Memsz);
	cachedwbinvse(p, Memsz);
	vc.mem = (uchar*)mmukmap(VCHIQMEM, PADDR(p), Memsz);
	if(vc.mem == nil)
		return no;
	z = vc.z = (Zero*)vc.mem;
	z->magic = Fourcc("VCHI");
	z->version = Version;
	z->minversion = Minversion;
	z->zerosz = sizeof *z;
	z->slotsz = Slotsz;
	z->maxslots = Maxslots;
	z->sideslots = Sideslots;
	z->frags = dmaaddr(p) + (1+2*Nside)*Slotsz;
	z->nfrag = Nfrag;
	z->vc.sync = 1;
	z->vc.first = 2;
	z->vc.last = Nside;
	s = &z->arm;
	s->sync = Nside+1;
	s->first = Nside+2;
	s->last = 2*Nside;
	for(i = s->first; i <= s->last; i++)
		s->queue[s->nrecycle++] = i;
	vc.navail = s->nrecycle;
	s->syncrelease.fired = 1;
	coherence();
	s->ready = 1;
	coherence();

	intrenable(IRQdoorbell, interrupt, nil, BUSUNKNOWN, "vchiq");
	if(vcvchiq(dmaaddr(p)) < 0){
		print("vchiq: the firmware does not take the link\n");
		return no;
	}
	kproc("vchiq", vchiqproc, nil);
	if(send(Mconnect<<24, nil, 0) < 0
	|| vcwaitfor(&vc.conn, isconnected, nil, Timeout) < 0){
		print("vchiq: the firmware does not answer\n");
		return no;
	}
	vc.init = 1;
	return nil;
}

static int
isopen(void *a)
{
	return ((Vchi*)a)->open != 0;
}

/* called once, by one process: an error, or nil */
char*
vchiopen(Vchi *v, char *name, int version, int minversion)
{
	u32int o[3];
	char *s;
	int i;

	if((s = vchiqinit()) != nil)
		return s;
	for(i = 0; i < 2; i++)
		if(v->bulk[i].list == nil && (v->bulk[i].list = mallocalign(64, 64, 0, 0)) == nil)
			return Enomem;
	o[0] = Fourcc(name);
	o[1] = 0;
	o[2] = version | minversion<<16;
	vc.v = v;
	if(send(Mopen<<24 | Port<<12, o, sizeof o) < 0
	|| vcwaitfor(&vc.conn, isopen, v, Timeout) < 0 || v->open < 0){
		print("vchiq: no service %s\n", name);
		return "no such service in the firmware";
	}
	return nil;
}

int
vchisend(Vchi *v, void *a, int n)
{
	if(v->open != 1)
		return -1;
	return send(Mdata<<24 | v->msgid, a, n);
}

static int
bulkdone(void *a)
{
	return *(int*)a == 0;
}

/*
 * n bytes at a, kernel memory, to or from the firmware: 0, or -1. It
 * moves whole words, and both ends have to say the same number. Those
 * that come go to whole cache lines.
 */
int
vchibulk(Vchi *v, int dir, void *a, long n)
{
	u32int *l, m[2];
	ulong pa, off;
	int r;

	if(n & 3 || dir == Vcrx && (uintptr)a & 63){
		print("vchiq: bad transfer: %#p %ld\n", a, n);
		return -1;
	}
	qlock(&v->bulk[dir]);
	if(v->open != 1 || v->bulk[dir].busy){
		qunlock(&v->bulk[dir]);
		return -1;
	}
	pa = dmaaddr(a);
	off = pa & 4095;
	/* size, kind, offset, and one run of pages: the low bits say how many follow the first */
	l = (u32int*)v->bulk[dir].list;
	l[0] = n;
	l[1] = off<<16 | (dir == Vcrx);
	l[2] = pa - off | (off + n + 4095)/4096 - 1;
	cachedwbse(l, 3*4);
	if(dir == Vctx)
		cachedwbse(a, n);
	else
		cachedwbinvse(a, n);
	m[0] = dmaaddr(l);
	m[1] = n;
	v->bulk[dir].busy = 1;
	r = -1;
	if(send((dir == Vctx ? Mbulktx : Mbulkrx)<<24 | v->msgid, m, sizeof m) == 0){
		if(vcwaitfor(&v->bulk[dir], bulkdone, &v->bulk[dir].busy, Timeout) < 0)
			print("vchiq: a transfer of %ld bytes did not finish\n", n);
		else if(v->open == 1){
			if(v->bulk[dir].actual == n)
				r = 0;
			else
				print("vchiq: %s: %d of %ld bytes went\n",
					dir == Vctx ? "send" : "receive", v->bulk[dir].actual, n);
		}
	}
	/* busy still, if it may yet write there: no more transfers then */
	if(dir == Vcrx)
		cachedinvse(a, n);
	qunlock(&v->bulk[dir]);
	return r;
}
