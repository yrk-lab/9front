/*
 * A laptop's Synaptics touch pad with all its fingers.
 *
 * Such a pad is a PS/2 mouse that is on the chipset's SMBus too.
 * Once it is told on the PS/2 side to send nothing, it answers
 * there, and gives its registers (Synaptics calls them RMI4): the
 * fingers, the buttons and the pointing stick that hangs off it.
 */
#include <u.h>
#include <libc.h>
#include <thread.h>
#include "touch.h"
#include "smbus.h"

enum {
	Addr	= 0x2c,		/* on the SMBus */
	Version	= 0xfd,		/* SMBus command: which protocol, less 1 */
	Window	= 0x80,		/* the first of Nwin that set a window */
	Nwin	= 8,

	Maxfinger = 10,
	Maxstick = 15,

	/* function 1: the pad as a whole */
	Unconf	= 1<<7,		/* status: it was reset since Conf */
	Conf	= 1<<7,		/* control */
	Reset	= 1<<0,		/* command */

	/* function 30's pins, 0 when pressed */
	Pclick	= 1<<2,
	Pleft	= 1<<3,
	Pright	= 1<<4,
	Pmiddle	= 1<<5,

	Stack	= 32*1024,
	Hold	= 20,		/* ms a swiping finger may be missing */
	Pri	= 13,		/* above other programs, as nusb/kb */
};

typedef struct Fn Fn;
struct Fn
{
	int	query;
	int	cmd;
	int	ctl;
	int	data;
	int	irq;		/* its bits in the interrupt status */
};

typedef struct Finger Finger;
struct Finger
{
	int	on;
	int	id;		/* the pad's */
	int	x;
	int	y;
	int	dx;		/* what its first step was off, see track */
	int	dy;
	int	fresh;		/* 2: landed now, 1: in the last report */
	int	seen;		/* in the newest report */
	vlong	t;		/* when it last was, ms */
};

int	debug;

static struct {
	int	addr;
	int	n;
} win[Nwin];
static int	nextwin;

static Fn	f01, f03, f11, f30;
static int	nfinger;	/* the most the pad reports */
static int	nstick;		/* the most bytes of the stick's at once */
static int	maxx, maxy;

static Fingers	fingers;
static Finger	finger[Maxfinger];
static int	click;
static int	stickfd = -1;
static int	stickb;
static int	quit;

void*
emallocz(ulong n, int zero)
{
	void *p;

	if((p = mallocz(n, zero)) == nil)
		sysfatal("malloc: %r");
	return p;
}

static vlong
msec(void)
{
	return nsec()/1000000;
}

static int
mousectl(char *s)
{
	int fd, n;

	if((fd = open("/dev/mousectl", OWRITE)) < 0)
		return -1;
	n = write(fd, s, strlen(s));
	close(fd);
	return n < 0 ? -1 : 0;
}

/*
 * The registers are seen through windows, Nwin of them: n bytes
 * from addr on, to be written if n is negative.
 */
static int
window(int addr, int n)
{
	uchar b[4];
	int i;

	for(i = 0; i < Nwin; i++)
		if(win[i].n == n && win[i].addr == addr)
			return i;
	i = nextwin++ % Nwin;
	b[0] = addr;
	b[1] = addr>>8;
	b[2] = abs(n);
	b[3] = n < 0;
	win[i].n = 0;
	if(smbuswrite(Addr, Window+i, b, 4) < 0)
		return -1;
	win[i].addr = addr;
	win[i].n = n;
	return i;
}

static int
get(int addr, uchar *p, int n)
{
	int m, w;

	for(; n > 0; n -= m){
		m = n > 32 ? 32 : n;
		if((w = window(addr, m)) < 0)
			return -1;
		if(smbusread(Addr, w, p, m) != m)
			return -1;
		addr += m;
		p += m;
	}
	return 0;
}

static int
put(int addr, int v)
{
	uchar c;
	int w;

	c = v;
	if((w = window(addr, -1)) < 0)
		return -1;
	return smbuswrite(Addr, w, &c, 1) < 0 ? -1 : 0;
}

/* where the pad's functions have their registers */
static int
functions(void)
{
	uchar b[6];
	Fn *f;
	int page, a, irq, n;

	memset(&f01, 0, sizeof(Fn));
	memset(&f03, 0, sizeof(Fn));
	memset(&f11, 0, sizeof(Fn));
	memset(&f30, 0, sizeof(Fn));
	irq = 0;
	for(page = 0; page < 0x1000; page += 0x100){
		for(a = 0xe9; a > 5; a -= 6){
			if(get(page|a, b, 6) < 0)
				return -1;
			if(b[5] == 0 || b[5] == 0xff)
				break;
			n = b[4] & 7;
			if(debug)
				fprint(2, "function %.2ux query %.4ux cmd %.4ux ctl %.4ux data %.4ux irq %d+%d\n",
					b[5], page|b[0], page|b[1], page|b[2], page|b[3], irq, n);
			switch(b[5]){
			case 0x01:
				f = &f01;
				break;
			case 0x03:
				f = &f03;
				break;
			case 0x11:
				f = &f11;
				break;
			case 0x30:
				f = &f30;
				break;
			default:
				f = nil;
			}
			if(f != nil && f->irq == 0){
				f->query = page|b[0];
				f->cmd = page|b[1];
				f->ctl = page|b[2];
				f->data = page|b[3];
				f->irq = (1<<n)-1 << irq & 0xff;
			}
			irq += n;
		}
		if(a == 0xe9 && page > 0)
			break;
	}
	if(f01.irq == 0 || f11.irq == 0){
		werrstr("no fingers in a form known here");
		return -1;
	}
	return 0;
}

/* take the pad off PS/2 and set it up */
static int
padstart(void)
{
	uchar b[12];
	int i, v;

	if(mousectl("off") < 0)
		return -1;
	memset(win, 0, sizeof win);
	v = -1;
	for(i = 0; i < 5 && v < 0; i++){
		sleep(20);
		v = smbusreadbyte(Addr, Version);
	}
	if(v < 0)
		return -1;
	if(v < 1){
		werrstr("SMBus protocol %d not known here", v+1);
		return -1;
	}
	if(functions() < 0)
		return -1;

	if(get(f11.query, b, 2) < 0)
		return -1;
	if((b[1] & 1<<4) == 0){
		werrstr("it gives no positions");
		return -1;
	}
	nfinger = (b[1] & 7) + 1;
	if(nfinger > 5)
		nfinger = Maxfinger;
	if(get(f11.ctl, b, 12) < 0)
		return -1;
	maxx = b[6] | (b[7]&15)<<8;
	maxy = b[8] | (b[9]&15)<<8;
	if(maxx == 0 || maxy == 0){
		werrstr("it has no size");
		return -1;
	}

	nstick = 0;
	if(f03.irq != 0){
		if(get(f03.query, b, 2) < 0)
			return -1;
		nstick = 7;
		if((b[0] & 7) != 0 && (b[0]>>4 & 7) != 0)
			nstick = b[1] & 15;
	}

	if(get(f01.ctl, b, 1) < 0
	|| put(f01.ctl, b[0]|Conf) < 0
	|| put(f01.ctl+1, f03.irq|f11.irq|f30.irq) < 0)
		return -1;
	/* the stick is a PS/2 mouse behind the pad: let it send */
	if(nstick > 0 && put(f03.data, 0xf4) < 0)
		return -1;
	get(f01.data, b, 2);
	if(debug)
		fprint(2, "%d fingers, %d by %d, stick %d\n", nfinger, maxx, maxy, nstick);
	return 0;
}

/* make it a PS/2 mouse again */
static void
padend(void)
{
	touchend(&fingers);
	/* it is gone from the bus before it says yes to this */
	if(f01.irq != 0)
		put(f01.cmd, Reset);
	smbusend();
	sleep(500);
	mousectl("ps2intellimouse");
	mousectl("reset");	/* and as it was set then */
}

void
touchfatal(Fingers*, char *s)
{
	fprint(2, "%s: %s: %r\n", argv0, s);
	quit = 1;
}

static void
report(void)
{
	Slots r;
	Slot *s;
	int i;

	memset(&r, 0, sizeof r);
	s = r.s;
	s->valid = 1;
	s->usage = 0x0D0005;
	s->b = click;
	s++;
	for(i = 0; i < nelem(finger); i++){
		if(!finger[i].on)
			continue;
		s->valid = 1;
		s->usage = 0x0D0022;
		s->id = i;
		s->b = 1;
		s->abs = 3;
		/*
		 * both in units of the width, as a mm is as many
		 * steps either way, from the middle; y goes up
		 */
		s->x = ((vlong)(finger[i].x + finger[i].dx - maxx/2) << 31) / (maxx+1);
		s->y = ((vlong)(maxy/2 - finger[i].y - finger[i].dy) << 31) / (maxx+1);
		s++;
	}
	r.ns = s - r.s;
	touchreport(&fingers, &r);
}

static int
dist(Finger *f, int x, int y)
{
	return abs(f->x - x) + abs(f->y - y);
}

/*
 * of[i] is the finger that was number i and is now at x[i], y[i],
 * if the pad kept to its numbers.  Fingers close together it may
 * number anew: where they went much less far as one another, or as
 * one that is said to be gone, they are that.
 */
static void
sortout(Finger **of, int *x, int *y)
{
	Finger *f, *g;
	int i, j, n, again;

	n = 0;
	do{
		again = 0;
		for(i = 0; i < nfinger; i++){
			if((f = of[i]) == nil)
				continue;
			for(j = i+1; j < nfinger; j++){
				if((g = of[j]) == nil)
					continue;
				if(2*(dist(g, x[i], y[i]) + dist(f, x[j], y[j]))
				 < dist(f, x[i], y[i]) + dist(g, x[j], y[j])){
					of[i] = g;
					of[j] = f;
					f = g;
					again = 1;
				}
			}
			for(g = finger; g < finger+nelem(finger); g++)
				if(g->on && !g->seen && 2*dist(g, x[i], y[i]) < dist(f, x[i], y[i])){
					f->seen = 0;
					g->seen = 1;
					of[i] = f = g;
					again = 1;
				}
		}
	}while(again && ++n < Maxfinger);
}

/*
 * The pad numbers the fingers, but when three swipe fast one may
 * be missing for a report or two and come back as another: give
 * them numbers that last, by where they are.  Where a finger is
 * said to land can be a mm off, and is right from the next report
 * on: that step is no travel, or a tap would move the pointer.
 * Returns whether the
 * report is one to pass on, or a finger may still come back.
 */
static int
track(uchar *b, vlong now)
{
	Finger *f, *g, *of[Maxfinger];
	uchar *p;
	int i, d, best, near, x[Maxfinger], y[Maxfinger], on[Maxfinger], n, held;

	near = maxx/8;
	n = 0;
	for(f = finger; f < finger+nelem(finger); f++){
		n += f->on;
		f->seen = 0;
	}
	p = b + (nfinger+3)/4;
	if(debug){
		fprint(2, "%lld fingers", now);
		for(i = 0; i < nfinger; i++)
			if((b[i/4] >> 2*(i%4) & 3) != 0)
				fprint(2, " %d:%d %d,%d z%d", i, b[i/4] >> 2*(i%4) & 3,
					p[5*i]<<4 | p[5*i+2]&15, p[5*i+1]<<4 | p[5*i+2]>>4, p[5*i+4]);
		fprint(2, "\n");
	}
	for(i = 0; i < nfinger; i++, p += 5){
		of[i] = nil;
		on[i] = (b[i/4] >> 2*(i%4) & 3) == 1;
		if(!on[i])
			continue;
		x[i] = p[0]<<4 | p[2]&15;
		y[i] = p[1]<<4 | p[2]>>4;
		if(y[i] > maxy)
			y[i] = maxy;
		if(x[i] > maxx)
			x[i] = maxx;
		for(f = finger; f < finger+nelem(finger); f++)
			if(f->on && !f->seen && f->id == i && dist(f, x[i], y[i]) < 2*near){
				f->seen = 1;
				of[i] = f;
				break;
			}
	}
	sortout(of, x, y);
	for(i = 0; i < nfinger; i++){
		if(!on[i])
			continue;
		if(of[i] == nil){
			g = nil;
			best = near;
			for(f = finger; f < finger+nelem(finger); f++)
				if(f->on && !f->seen && (d = dist(f, x[i], y[i])) < best){
					best = d;
					g = f;
				}
			if(g == nil)
				for(g = finger; g < finger+nelem(finger)-1; g++)
					if(!g->on)
						break;
			if(!g->on){
				g->on = 1;
				g->fresh = 2;
				g->dx = g->dy = 0;
			}
			g->seen = 1;
			of[i] = g;
		}
		f = of[i];
		if(f->fresh > 0 && --f->fresh == 0){
			f->dx = f->x - x[i];
			f->dy = f->y - y[i];
		}
		f->id = i;
		f->x = x[i];
		f->y = y[i];
		f->t = now;
		if(debug)
			fprint(2, "%lld finger %d is %d\n", now, i, (int)(f - finger));
	}
	held = 0;
	for(f = finger; f < finger+nelem(finger); f++)
		if(f->on && !f->seen){
			if(n >= 3 && now - f->t < Hold)
				held = 1;
			else
				f->on = 0;
		}
	return !held;
}

/* may one still come back? */
static int
missing(void)
{
	Finger *f;

	for(f = finger; f < finger+nelem(finger); f++)
		if(f->on && !f->seen)
			return 1;
	return 0;
}

/* those that were missing have not come back */
static int
expire(vlong now)
{
	Finger *f;
	int n;

	n = 0;
	for(f = finger; f < finger+nelem(finger); f++)
		if(f->on && !f->seen && now - f->t >= Hold){
			f->on = 0;
			n++;
		}
	return n;
}

static void
stickmove(int dx, int dy)
{
	if(stickfd < 0 && (stickfd = open("/dev/mousein", OWRITE)) < 0){
		touchfatal(nil, "open /dev/mousein");
		return;
	}
	fprint(stickfd, "m%11d %11d %11d", dx, dy, stickb);
}

/*
 * The stick's bytes are a PS/2 mouse's packets of three, with some
 * missing or late; its buttons are the pad's.
 */
static void
stick(uchar *q, int n, vlong now)
{
	static uchar m[3];
	static int nm;
	static vlong last;
	int i, dx, dy;

	if(now - last > 50)
		nm = 0;
	last = now;
	dx = dy = 0;
	for(i = 0; i < n; i++, q += 2){
		if((q[0] & 1) == 0)
			continue;
		if(nm == 0 && (q[1] & 0xc8) != 0x08)
			continue;
		m[nm++] = q[1];
		if(nm < 3)
			continue;
		nm = 0;
		dx += m[1] - (m[0]<<4 & 0x100);
		dy -= m[2] - (m[0]<<3 & 0x100);
	}
	if(dx != 0 || dy != 0)
		stickmove(dx, dy);
}

/* read what the pad has; 1 if there was something, -1 for an error */
static int
service(void)
{
	static int todo;	/* what it said it has, still to be read */
	uchar st[2], b[3+5*Maxfinger], q[2*Maxstick], g;
	int new, v, n, m;
	vlong now;

	if(get(f01.data, st, 2) < 0)
		return -1;
	if(st[0] & Unconf){
		werrstr("the pad was reset");
		return -1;
	}
	todo |= st[1];
	now = msec();
	new = 0;
	if(todo & f30.irq){
		if(get(f30.data, &g, 1) < 0)
			return -1;
		todo &= ~f30.irq;
		if(debug)
			fprint(2, "%lld pins %.2ux\n", now, g);
		v = (g & Pleft) == 0 | ((g & Pmiddle) == 0) << 1 | ((g & Pright) == 0) << 2;
		if(v != stickb){
			stickb = v;
			stickmove(0, 0);
		}
		v = (g & Pclick) == 0;
		new = v != click;
		click = v;
	}
	if(todo & f11.irq){
		/* one or two fingers' take half the time of all of them */
		n = (nfinger+3)/4;
		m = 5*2;
		if(nfinger <= 2)
			m = 5*nfinger;
		if(get(f11.data, b, n+m) < 0)
			return -1;
		if((b[0] & 0xf0) != 0 || n > 1 && b[1] != 0)
			m = 5*nfinger;
		if(m > 5*2 && get(f11.data, b, n+m) < 0)
			return -1;
		todo &= ~f11.irq;
		if(track(b, now))
			new = 1;
	}
	if(new)
		report();
	if(nstick > 0 && (todo & f03.irq)){
		if(get(f03.data+2, q, 2*nstick) < 0)
			return -1;
		todo &= ~f03.irq;
		stick(q, nstick, now);
	}
	return st[1] != 0;
}

static int
note(void*, char *s)
{
	if(strncmp(s, "sys:", 4) == 0)
		return 0;
	if(strcmp(s, "alarm") == 0){
		smbusalarm();
		return 1;
	}
	quit = 1;
	return 1;
}

/*
 * Resume at once when the interrupt comes, however busy the
 * machine is.  That takes priority, and being wired to the
 * processor that takes the interrupt: another one, busy, would
 * look for us only at its next clock tick.
 */
static void
priority(void)
{
	char s[32];
	int fd, cpu;

	snprint(s, sizeof s, "#p/%d/ctl", getpid());
	if((fd = open(s, OWRITE)) < 0)
		return;
	fprint(fd, "fixedpri %d", Pri);
	if((cpu = smbuscpu()) >= 0)
		fprint(fd, "wired %d", cpu);
	close(fd);
}

/*
 * If the driver's proc dies the pad would be dead, and the stick
 * with it: see to it that they are a PS/2 mouse again then.
 */
static void
watchproc(void *a)
{
	char s[32], buf[256];
	int fd, n;

	threadsetname("watchproc");
	threadnotify(note, 1);
	snprint(s, sizeof s, "#p/%d/status", (int)(uintptr)a);
	for(;;){
		sleep(2000);
		n = -1;
		if((fd = open(s, OREAD)) >= 0){
			n = read(fd, buf, sizeof buf-1);
			close(fd);
		}
		if(n > 0){
			buf[n] = 0;
			if(strstr(buf, "Broken") == nil)
				continue;
		}
		mousectl("ps2intellimouse");
		mousectl("reset");
		threadexitsall("driver died");
	}
}

/*
 * With interrupts, read the pad when it asks for it, till it has
 * no more; and look again soon if a finger may yet come back.
 * Without, nothing but the pad's attention bit is looked at while
 * it is let alone, if it is known to set that.
 */
static void
loop(void*)
{
	int fails, starts, notes, noted, more, r;
	vlong now, last, looked;

	threadnotify(note, 1);
	proccreate(watchproc, (void*)getpid(), Stack);
	priority();
	more = 1;
	fails = starts = notes = 0;
	last = looked = 0;
	while(!quit){
		now = msec();
		noted = smbusnotified();
		notes += noted;
		if(expire(now) > 0)
			report();
		if(smbusintr >= 0){
			if(!noted && !more){
				smbuswait(missing() ? 5 : 0);
				continue;
			}
		}else if(!noted && notes > 0 && now - last > 100 && now - looked < 200){
			sleep(5);
			continue;
		}
		looked = now;
		r = service();
		if(r >= 0){
			fails = 0;
			if(now - last > 10000)
				starts = 0;
			if(r > 0)
				last = now;
			more = r > 0;
			if(smbusintr < 0)
				sleep(now - last < 1000 ? 3 : 10);
			continue;
		}
		more = 1;
		/* now and then it doesn't answer, busy */
		if(debug)
			fprint(2, "%lld %r\n", now);
		sleep(5);
		if(++fails < 10)
			continue;
		if(++starts > 5){
			fprint(2, "%s: %r\n", argv0);
			break;
		}
		fails = 0;
		memset(finger, 0, sizeof finger);
		click = 0;
		report();
		sleep(100);
		padstart();
	}
	if(debug)
		fprint(2, "%d notifies\n", notes);
	padend();
	threadexitsall(nil);
}

static void
usage(void)
{
	fprint(2, "usage: %s [-d]\n", argv0);
	threadexitsall("usage");
}

void
threadmain(int argc, char **argv)
{
	ARGBEGIN{
	case 'd':
		debug++;
		break;
	default:
		usage();
	}ARGEND
	if(argc != 0)
		usage();

	fingers.minfd = -1;
	fingers.pad = 1;
	fingers.still = (1<<30)/250;	/* a tap wobbles by less */
	if(smbusinit() < 0){
		fprint(2, "%s: %r\n", argv0);
		threadexitsall("smbus");
	}
	threadnotify(note, 1);
	if(padstart() < 0){
		fprint(2, "%s: no pad: %r\n", argv0);
		padend();
		threadexitsall("no pad");
	}
	if(debug)
		loop(nil);
	if(procrfork(loop, nil, Stack, RFNOTEG) < 0){
		fprint(2, "%s: %r\n", argv0);
		padend();
		threadexitsall("fork");
	}
	threadexits(nil);
}
