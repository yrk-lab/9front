#include <u.h>
#include <a.out.h>
#include "fns.h"
#include "mem.h"

/*
 * bootquiet=1: plan9.ini's lines, the memory map and the loading are
 * not shown; errors and the prompt to edit still are, and the wait
 * for a key after plan9.ini is 0.3 s instead of 1 s
 */
static int quiet;

/*
 * the bios clock (18.2 Hz) at each stage, passed to the kernel as
 * *bootms=config wait load vbe, each in ms (55 ms steps)
 */
static ulong ticks[5] = { ~0UL };

void
putc(int c)
{
	if(!nocga)
		cgaputc(c);
	if(uart >= 0)
		uartputc(uart, c);
}

void
print(char *s)
{
	while(*s != 0){
		if(*s == '\n')
			putc('\r');
		putc(*s++);
	}
}

int
readn(void *f, void *data, int len)
{
	uchar *p, *e;

	if(!quiet)
		putc(' ');
	p = data;
	e = p + len;
	while(p < e){
		if(((ulong)p & 0xC000) == 0 && !quiet){	/* reads are up to 16K */
			putc('\b');
			putc(hex[((ulong)p>>16)&0xF]);
		}
		if((len = read(f, p, e - p)) <= 0)
			break;
		p += len;
	}
	if(!quiet)
		putc('\b');

	return p - (uchar*)data;
}

void
memmove(void *dst, void *src, int n)
{
	uchar *d = dst;
	uchar *s = src;

	if(d < s){
		while(n-- > 0)
			*d++ = *s++;
	} else if(d > s){
		s += n;
		d += n;
		while(n-- > 0)
			*--d = *--s;
	}
}

int
memcmp(void *src, void *dst, int n)
{
	uchar *d = dst;
	uchar *s = src;
	int r = 0;

	while(n-- > 0){
		r = *d++ - *s++;
		if(r != 0)
			break;
	}

	return r;
}

int
strlen(char *s)
{
	char *p = s;

	while(*p != '\0')
		p++;

	return p - s;
}

char*
strchr(char *s, int c)
{
	for(; *s != 0; s++)
		if(*s == c)
			return s;

	return nil;
}

/*
 * 9bootiso reads itself in with what is above, which has to be in its
 * first 2K: add code from here on
 */
void
tick(int i)
{
	ticks[i] = *(volatile ulong*)0x46c;
}

void
memset(void *dst, int v, int n)
{
	uchar *d = dst;

	while(n > 0){
		*d++ = v;
		n--;
	}
}

int
getc(void)
{
	int c = 0;

	if(!nokbd)
		c = kbdgetc();
	if(c == 0 && uart >= 0)
		c = uartgetc(uart);
	return c;
}

static int
readline(void *f, char *buf)
{
	static char white[] = "\t ";
	char *p;

	p = buf;
	do{
		if(f == nil)
			putc('>');
		for(;;){
			if(f == nil){
				while((*p = getc()) == 0)
					;
				if(p == buf && (*p == '\b' || strchr(white, *p) != nil))
					continue;
				putc(*p);
				if(*p == '\r')
					putc('\n');
				else if(*p == '\b'){
					p--;
					putc(' ');
					putc('\b');
					continue;
				}
			}else if(read(f, p, 1) <= 0)
				return 0;
			if(strchr("\r\n", *p) != nil)
				break;
			if(p == buf && strchr(white, *p) != nil)
				continue;	/* whitespace on start of line */
			p++;
		}
		while(p > buf && strchr(white, p[-1]))
			p--;
	}while(p == buf);
	*p = 0;

	return p - buf;
}

static int
timeout(int ms)
{
	long v;
	volatile long *ticks = (long *) 0x46c;

	v = *ticks;
	while(ms > 0){
		if(getc() != 0)
			return 1;

		if (v != *ticks) {
			ms -= 55;
			v = *ticks;
		}
	}
	return 0;
}

#define BOOTLINE	((char*)CONFADDR)
#define BOOTLINELEN	64
#define BOOTARGS	((char*)(CONFADDR+BOOTLINELEN))
#define	BOOTARGSLEN	(4096-0x200-BOOTLINELEN)

char *confend;

static void apmconf(int);
static void e820conf(void);
static void ramdiskconf(int);
static void uartconf(char*);

static char*
getconf(char *s, char *buf)
{
	char *p, *e;
	int n;

	n = strlen(s);
	for(p = BOOTARGS; p < confend; p = e+1){
		for(e = p+1; e < confend; e++)
			if(*e == '\n')
				break;
		if(memcmp(p, s, n) == 0){
			p += n;
			n = e - p;
			buf[n] = 0;
			memmove(buf, p, n);
			return buf;
		}
	}
	return nil;
}

static int
delconf(char *s)
{
	char *p, *e;

	for(p = BOOTARGS; p < confend; p = e){
		for(e = p+1; e < confend; e++){
			if(*e == '\n'){
				e++;
				break;
			}
		}
		if(memcmp(p, s, strlen(s)) == 0){
			memmove(p, e, confend - e);
			confend -= e - p;
			*confend = 0;
			return 1;
		}
	}
	return 0;
}

char*
configure(void *f, char *path)
{
	char *line, *kern, *s, *p;
	int inblock, nowait, n;
	static int once = 1;

	if(once){
		once = 0;
		if(ticks[0] == ~0UL)
			tick(0);
Clear:
		memset(BOOTLINE, 0, BOOTLINELEN);

		confend = BOOTARGS;
		memset(confend, 0, BOOTARGSLEN);

		e820conf();
		ramdiskconf(0);
	}
	nowait = 1;
	inblock = 0;
Loop:
	while(readline(f, line = confend+1) > 0){
		if(*line == 0 || strchr("#;=", *line) != nil)
			continue;
		if(*line == '['){
			inblock = memcmp("[common]", line, 8) != 0;
			continue;
		}
		if(memcmp("boot", line, 5) == 0){
			nowait=1;
			break;
		}
		if(memcmp("wait", line, 5) == 0){
			nowait=0;
			continue;
		}
		if(memcmp("show", line, 5) == 0){
			print(BOOTARGS);
			continue;
		}
		if(memcmp("clear", line, 5) == 0){
			if(line[5] == '\0'){
				print("ok\n");
				goto Clear;
			} else if(line[5] == ' ' && delconf(line+6))
				print("ok\n");
			continue;
		}
		if(inblock != 0 || (p = strchr(line, '=')) == nil)
			continue;
		*p++ = 0;
		delconf(line);
		if(memcmp("apm", line, 3) == 0){
			s = confend;
			apmconf(line[3] - '0');
			if(f == nil)
				print(s);
			continue;
		}
		if(memcmp("bootquiet", line, 10) == 0)
			quiet = *p == '1';
		if(memcmp("*nocga", line, 6) == 0)
			nocga = 1;
		if(memcmp("*nokbd", line, 6) == 0)
			nokbd = 1;
		if (memcmp("*nouartbios", line, 11) == 0)
			uart = -2;
		if(memcmp("console", line, 8) == 0 && uart != -2)
			uartconf(p);

		s = confend;
		memmove(confend, line, n = strlen(line)); confend += n;
		*confend++ = '=';
		memmove(confend, p, n = strlen(p)); confend += n;
		*confend++ = '\n';
		*confend = 0;
		if(f == nil)
			print(s);
	}
	kern = getconf("bootfile=", path);

	if(f != nil){
		/* the file's lines, after the memory map, as they were read */
		if(!quiet)
			print(BOOTARGS);
		close(f);
		f = nil;

		tick(1);
		if(kern != nil && (nowait==0 || timeout(quiet ? 300 : 1000)))
			goto Loop;
		tick(2);
	}

	if(kern == nil){
		print("no bootfile\n");
		goto Loop;
	}
	while((p = strchr(kern, '!')) != nil)
		kern = p+1;

	return kern;
}


static void
hexfmt(char *s, int i, ulong a)
{
	s += i;
	while(i > 0){
		*--s = hex[a&15];
		a >>= 4;
		i--;
	}
}

static void
addconfx(char *s, int w, ulong v)
{
	int n;

	n = strlen(s);
	memmove(confend, s, n);
	hexfmt(confend+n, w, v);
	confend += n+w;
	*confend = 0;
}

static void
apmconf(int id)
{
	uchar *a;

	a = (uchar*)CONFADDR;
	memset(a, 0, 20);

	apm(id);
	if(memcmp(a, "APM", 4) != 0)
		return;

	addconfx("apm", 1, id);
	addconfx("=ax=", 4, *((ushort*)(a+4)));
	addconfx(" ebx=", 8, *((ulong*)(a+12)));
	addconfx(" cx=", 4, *((ushort*)(a+6)));
	addconfx(" dx=", 4, *((ushort*)(a+8)));
	addconfx(" di=", 4, *((ushort*)(a+10)));
	addconfx(" esi=", 8, *((ulong*)(a+16)));

	*confend++ = '\n';
	*confend = 0;
}

static void
e820conf(void)
{
	struct {
		uvlong	base;
		uvlong	len;
		ulong	typ;
		ulong	ext;
	} e;
	uvlong v;
	ulong bx;
	char *s;

	bx=0;
	s = confend;

	do{
		bx = e820(bx, &e);
		if(e.len != 0 && (e.ext & 3) == 1){
			if(confend == s){
				/* single entry <= 1MB is useless */
				if(bx == 0 && e.typ == 1 && e.len <= 0x100000)
					break;
				memmove(confend, "*e820=", 6);
				confend += 6;
			}
			addconfx("", 1, e.typ);
			v = e.base;
			addconfx(" 0x", 8, v>>32);
			addconfx("", 8, v&0xffffffff);
			v += e.len;
			addconfx(" 0x", 8, v>>32);
			addconfx("", 8, v&0xffffffff);
			*confend++ = ' ';
		}
	} while(bx);

	if(confend == s)
		return;

	*confend++ = '\n';
	*confend = 0;
}

static int
checksum(void *v, int n)
{
	uchar *p, s;

	s = 0;
	p = v;
	while(n-- > 0)
		s += *p++;
	return s;
}

static void
ramdiskconf(int id)
{
	struct {
		/* ACPI header */
		char	sig[4];
		u32int	len;
		uchar	revision;
		uchar	csum;
		char	oem_id[6];
		char	oem_table_id[8];
		u32int	oem_revision;
		char	asl_compiler_id[4];
		u32int	asl_compiler_revision;

		u32int	safe_hook;

		/* MDI structure */
		u16int	bytes;
		uchar	version_minor;
		uchar	version_major;
		u32int	diskbuf;
		u32int	disksize;
		u32int	cmdline;
		u32int	oldint13;
		u32int	oldint15;
		u16int	olddosmem;
		uchar	bootloaderid;
		uchar	sector_shift;
		u16int	dpt_ptr;
	} *mbft;
	int shift;

#define BDA	((uchar*)0x400)
	mbft = (void*)((((BDA[0x14]<<8) | BDA[0x13])<<10) - 1024);
	for(; (ulong)&mbft->sector_shift < 0xA0000; mbft = (void*)((ulong)mbft + 16)){
		if(memcmp("mBFT", mbft, 4) == 0
		&& mbft->len < 1024 && (uchar*)mbft + mbft->len > &mbft->sector_shift
		&& checksum(mbft, mbft->len) == 0)
			goto Found;
	}
	return;
Found:
	shift = mbft->sector_shift;
	if(shift == 0)
		shift = 9;

	addconfx("ramdisk", 1, id);
	addconfx("=0x", 8, mbft->diskbuf);
	addconfx(" 0x", 8, mbft->disksize<<shift);
	addconfx(" 0x", 8, 1UL<<shift);

	*confend++ = '\n';
	*confend = 0;
}

static void
uartconf(char *s)
{
	if(*s >= '0' && *s <= '3'){
		uart = *s - '0';
		uartinit(uart, (7<<5) | 3);	/* b9600 l8 s1 */
	} else
		uart = -1;
}

static char*
decfmt(char *s, ulong v)
{
	char b[12], *p;

	p = b+sizeof b;
	do
		*--p = '0' + v%10;
	while((v /= 10) != 0);
	while(p < b+sizeof b)
		*s++ = *p++;
	return s;
}

static ulong
decval(char **s)
{
	ulong v;

	v = 0;
	while(**s >= '0' && **s <= '9')
		v = v*10 + *(*s)++ - '0';
	return v;
}

/*
 * vgasize=auto or WxHxD: a VESA BIOS mode of that size with a
 * linear framebuffer, set just before the kernel runs and passed
 * on as *bootscreen, so the kernel's boot screen is there from its
 * first line; auto takes the size from the monitor's EDID, at 32
 * bits.  The displays vga(8) lets either name after a comma are left
 * to it: the BIOS picks its own.  Without a mode of that size the
 * largest that fits will do, till vga(8) sets the size itself.  When
 * anything is missing the screen stays in text mode, and a line says
 * why.
 */
static void
vbewhy(char *why, ulong w, ulong h, ulong d, char *from)
{
	char buf[64], *s;

	s = buf;
	memmove(s, "vbe: ", 5);
	s += 5;
	memmove(s, why, strlen(why));
	s += strlen(why);
	if(w != 0){
		*s++ = ' ';
		s = decfmt(s, w);
		*s++ = 'x';
		s = decfmt(s, h);
		*s++ = 'x';
		s = decfmt(s, d);
	}
	if(from != nil){
		memmove(s, " (from ", 7);
		s += 7;
		memmove(s, from, strlen(from));
		s += strlen(from);
		*s++ = ')';
	}
	*s++ = '\n';
	*s = 0;
	print(buf);
}

static void
vbeconf(void)
{
	uchar *b, *m;
	ushort mode[128];
	char buf[64], abuf[32], chan[16], *s, *c, *a, *from;
	ulong w, h, d, x, y, fb, bpl, area, sarea, pw, ph, big;
	int i, n, k, t, md, ms, dt, sz[3], pos[3];

	b = (uchar*)BIOSXCHG;
	if(getconf("*bootscreen=", buf) != nil || (s = getconf("vgasize=", buf)) == nil)
		return;
	from = nil;
	/*
	 * the panel's shape: its size from the edid, the first
	 * detailed timing or else the picture's size in cm; without
	 * an edid (a laptop's video bios may not read it), the largest
	 * mode the bios lists, which is the panel's own there
	 */
	pw = ph = 0;
	dt = 0;
	memset(b, 0, 128);
	if(vbe(0x4F15, 1, 0) == 0x4F && memcmp(b, "\0\xFF\xFF\xFF\xFF\xFF\xFF\0", 8) == 0){
		dt = b[54] != 0 || b[55] != 0;
		if(dt){
			pw = b[56] | (b[58]&0xF0)<<4;
			ph = b[59] | (b[61]&0xF0)<<4;
		}else{
			pw = b[21];
			ph = b[22];
		}
	}
	if(memcmp(s, "auto", 4) == 0 && (s[4] == 0 || s[4] == ',')){
		d = 32;
		if(!dt){
			w = h = 0xFFFF;
			from = "the list";
		}else{
			w = pw;
			h = ph;
			from = "the edid";
		}
	}else{
		w = decval(&s);
		if(*s++ != 'x')
			return;
		h = decval(&s);
		d = 32;
		if(*s++ == 'x')
			d = decval(&s);
	}
	/* bootaspect=w:h, the panel's shape, where neither says it */
	if((a = getconf("bootaspect=", abuf)) != nil){
		x = decval(&a);
		if(*a++ == ':' && (y = decval(&a)) != 0 && x != 0){
			pw = x;
			ph = y;
		}
	}
	if(w == 0 || h == 0 || (d != 16 && d != 24 && d != 32)){
		vbewhy("no such size", w, h, d, nil);
		return;
	}

	memset(b, 0, 512);
	memmove(b, "VBE2", 4);
	if(vbe(0x4F00, 0, 0) != 0x4F || memcmp(b, "VESA", 4) != 0){
		vbewhy("no vesa bios", 0, 0, 0, nil);
		return;
	}
	/* the list may be in the buffer the next calls overwrite */
	m = (uchar*)((b[17]<<12 | b[16]<<4) + (b[15]<<8 | b[14]));
	for(n=0; n<128-1; n++){
		mode[n] = m[2*n] | m[2*n+1]<<8;
		if(mode[n] == 0xFFFF)
			break;
	}
	/*
	 * the mode of the size, or the largest that fits in it: of the
	 * panel's shape (within 1%) if any is, as a mode of another
	 * shape shows in bars where the panel does not stretch it
	 */
	md = ms = -1;
	area = sarea = 0;
	big = pw == 0;	/* no edid: the panel's shape from the list */
	for(i=0; i<n; i++){
		memset(b, 0, 256);
		if(vbe(0x4F01, 0, mode[i]) != 0x4F)
			continue;
		x = b[18] | b[19]<<8;
		y = b[20] | b[21]<<8;
		if(big && (b[0] & 0x11) == 0x11 && x*y > pw*ph){	/* supported, graphics */
			pw = x;
			ph = y;
		}
		if((b[0] & 0x91) != 0x91 || b[27] != 6 || b[25] != d)	/* and linear; direct colour */
			continue;
		if(x > w || y > h)
			continue;
		if(x*y > area){
			area = x*y;
			md = mode[i];
		}
		if(!big && x*y > sarea && x*ph+x*ph/100 >= y*pw && y*pw+y*pw/100 >= x*ph){
			sarea = x*y;
			ms = mode[i];
		}
	}
	if(ms >= 0 && area != w*h)	/* not over the very size asked for */
		md = ms;
	memset(b, 0, 256);
	if(md < 0 || vbe(0x4F01, 0, md) != 0x4F){
		vbewhy("no mode to fit", w, h, d, nil);
		return;
	}
	w = b[18] | b[19]<<8;
	h = b[20] | b[21]<<8;
	fb = b[40] | b[41]<<8 | b[42]<<16 | b[43]<<24;
	bpl = b[16] | b[17]<<8;
	if(fb == 0 || bpl < w*d/8)
		return;
	/* the channel string, from the top bit down: r8g8b8 and the like */
	for(k=0; k<3; k++){
		sz[k] = b[31+2*k];
		pos[k] = b[32+2*k];
	}
	c = chan;
	for(k=d; k>0; k-=n){
		for(i=0; i<3; i++)
			if(sz[i] != 0 && pos[i]+sz[i] == k)
				break;
		if(i < 3){
			*c++ = "rgb"[i];
			n = sz[i];
		}else{
			t = 0;
			for(i=0; i<3; i++)
				if(pos[i]+sz[i] < k && pos[i]+sz[i] > t)
					t = pos[i]+sz[i];
			*c++ = 'x';
			n = k-t;
		}
		if(n <= 0 || n > 9 || c >= chan+sizeof chan-2)
			return;
		*c++ = '0'+n;
	}
	*c = 0;

	if(!quiet)
		vbewhy("mode", w, h, d, from);
	if(vbe(0x4F02, md | 0x4000, 0) != 0x4F)
		return;
	memmove(confend, "*bootscreen=", 12);
	confend = decfmt(confend+12, bpl/(d/8));
	*confend++ = 'x';
	confend = decfmt(confend, h);
	*confend++ = 'x';
	confend = decfmt(confend, d);
	*confend++ = ' ';
	memmove(confend, chan, n = strlen(chan));
	confend += n;
	addconfx(" 0x", 8, fb);
	*confend++ = '\n';
	/* the mode set, as vga(8) changes *bootscreen */
	memmove(confend, "*bootvbe=", 9);
	confend = decfmt(confend+9, w);
	*confend++ = 'x';
	confend = decfmt(confend, h);
	*confend++ = '\n';
	/* a mode not of the panel's shape, which stretches it: the shape for the boot screen */
	if(pw != 0 && ph != 0 && pw*h != ph*w){
		memmove(confend, "*bootaspect=", 12);
		confend = decfmt(confend+12, pw);
		*confend++ = ':';
		confend = decfmt(confend, ph);
		*confend++ = '\n';
	}
	*confend = 0;
}

/* *bootms=config wait load vbe, in ms */
static void
bootms(void)
{
	int i;

	memmove(confend, "*bootms=", 8);
	confend += 8;
	for(i = 1; i < 5; i++){
		if(i > 1)
			*confend++ = ' ';
		confend = decfmt(confend, (ticks[i] - ticks[i-1])*55);
	}
	*confend++ = '\n';
	*confend = 0;
}

static ulong
beswal(ulong l)
{
	uchar *p = (uchar*)&l;
	return (p[0]<<24) | (p[1]<<16) | (p[2]<<8) | p[3];
}

char*
bootkern(void *f)
{
	uchar *e, *d, *t;
	ulong n;
	Exec ex;

	while(a20() < 0)
		print("a20 enable failed\n");

	if(readn(f, &ex, sizeof(ex)) != sizeof(ex))
		return "bad header";

	e = (uchar*)(beswal(ex.entry) & ~0xF0000000UL);
	switch(beswal(ex.magic)){
	case S_MAGIC:
		if(readn(f, e, 8) != 8)
			goto Error;
	case I_MAGIC:
		break;
	default:
		return "bad magic";
	}

	t = e;
	n = beswal(ex.text);
	if(readn(f, t, n) != n)
		goto Error;
	t += n;
	d = (uchar*)PGROUND((ulong)t);
	memset(t, 0, d - t);
	n = beswal(ex.data);
	if(readn(f, d, n) != n)
		goto Error;
	d += n;
	t = (uchar*)PGROUND((ulong)d);
	t += PGROUND(beswal(ex.bss));
	memset(d, 0, t - d);

	close(f);
	unload();

	tick(3);
	if(!quiet)
		print("boot\n");
	vbeconf();
	tick(4);
	bootms();

	jump(e);

Error:		
	return "i/o error";
}
