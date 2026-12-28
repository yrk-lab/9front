#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <cursor.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <fcall.h>
#include "dat.h"
#include "fns.h"

/*
 * The volume item: a speaker on the bar, its arcs lit for the level
 * of /dev/volume's mix (else master), all unlit and struck through
 * when muted.  Button 1 opens a panel with the level and Mute, button
 * 2 mutes, the wheel steps it.  A change by the keys or the wheel
 * shows the level under the item a moment.  Muting sets 0 and keeps
 * the level to go back to; the keys come here through the item's
 * file, so keys and mouse share it.  /dev/volume is read at start, on
 * a change and when the panel opens, never polled.
 *
 * The brightness keys show the panel's light in the same place.
 */

enum
{
	Step	= 3,
	Lightstep	= 5,
	Showms	= 1500,	/* the level shown after a change */
	Barht	= 10,	/* the level bar, its contour included */
};

static Lock	vollk;
static int	volok;		/* there is a /dev/volume */
static char	volname[8];	/* mix or master */
static int	vol[2];		/* the level, or the one to go back to when muted */
static int	muted;
static Rectangle	volr;	/* on the bar */
static Image	*volshown;	/* the level under the item */
static int	light;	/* the panel's, percent, as last set or read */
static Channel	*volc;	/* chan(ulong): a show, for voltimer */
static vlong	voluntil;	/* when it goes, ms: Showms after the last change */

/* /dev/volume's mix or master into vol; 0 if there is none */
static int
volget(void)
{
	char b[1024], *l, *e, *f[4];
	int fd, n, nf, v[2];

	if((fd = open("/dev/volume", OREAD)) < 0 && (fd = open("#A/volume", OREAD)) < 0)
		return 0;
	n = read(fd, b, sizeof b-1);
	close(fd);
	if(n <= 0)
		return 0;
	b[n] = 0;
	volname[0] = 0;
	for(l=b; l<b+n; l=e+1){
		if((e = strchr(l, '\n')) == nil)
			e = b+n;
		*e = 0;
		if((nf = tokenize(l, f, nelem(f))) < 2)
			continue;
		if(strcmp(f[0], "mix") == 0 || strcmp(f[0], "master") == 0 && volname[0] == 0){
			snprint(volname, sizeof volname, "%s", f[0]);
			v[0] = atoi(f[1]);
			v[1] = nf > 2? atoi(f[2]) : v[0];
		}
	}
	if(volname[0] == 0)
		return 0;
	/* muted, it reads 0: keep the level to go back to */
	if(!muted || v[0] != 0 || v[1] != 0){
		vol[0] = v[0];
		vol[1] = v[1];
		muted = 0;
	}
	return 1;
}

/* vol, or 0 when muted, to /dev/volume */
static void
volput(void)
{
	int fd, i;

	for(i=0; i<2; i++){
		if(vol[i] < 0)
			vol[i] = 0;
		if(vol[i] > 100)
			vol[i] = 100;
	}
	if((fd = open("/dev/volume", OWRITE)) < 0 && (fd = open("#A/volume", OWRITE)) < 0)
		return;
	fprint(fd, "%s %d %d", volname, muted? 0 : vol[0], muted? 0 : vol[1]);
	close(fd);
}

/* the level shown: the louder side */
static int
vollevel(void)
{
	return vol[0] > vol[1]? vol[0] : vol[1];
}

/* the arcs lit for the level */
static int
volarcs(void)
{
	int v;

	v = vollevel();
	if(muted || v == 0)
		return 0;
	return v < 34? 1 : v < 67? 2 : 3;
}

/*
 * the speaker's coverage for a bar h high: as drawn on a bar 29
 * high, 24 wide, a body from x 3 to 7 and y 11.5 to 17.5, a cone
 * from it to x 11.5 over y 7 to 22, and three arcs about (11.5,
 * 14.5) of radii 3.6, 6.6 and 9.6, 1.8 wide, 40 degrees each side;
 * all scaled by h/29.  The body and the inner n arcs; n 4 is the
 * mute's stroke alone, from (3, 24) to (21, 5).
 */
static Image*
volmask(int h, int n)
{
	static struct { int h, n; Image *m; } mask[10];
	static int next;
	double cone[] = { 3, 11.5, 7, 11.5, 11.5, 7, 11.5, 22, 7, 17.5, 3, 17.5 };
	double p[nelem(cone)], s, x, y, dx, dy, l, d, a, r, t, ex, ey;
	Image *m;
	uchar *buf;
	int i, w, px, py;

	for(i=0; i<nelem(mask); i++)
		if(mask[i].m != nil && mask[i].h == h && mask[i].n == n)
			return mask[i].m;
	s = h/29.0;
	w = 24*s + 0.5;
	for(i=0; i<nelem(cone); i++)
		p[i] = cone[i]*s;
	buf = emalloc(w*h);
	for(py=0; py<h; py++)
		for(px=0; px<w; px++){
			x = px+0.5;
			y = py+0.5;
			if(n == 4){
				/* the stroke: distance to the segment */
				ex = 18*s;
				ey = -19*s;
				t = ((x-3*s)*ex + (y-24*s)*ey)/(ex*ex + ey*ey);
				if(t < 0)
					t = 0;
				if(t > 1)
					t = 1;
				dx = x-3*s-ex*t;
				dy = y-24*s-ey*t;
				a = cover(sqrt(dx*dx + dy*dy) - 0.9*s);
				buf[py*w+px] = a*255 + 0.5;
				continue;
			}
			a = cover(polydist(x, y, p, nelem(p)/2));
			dx = x - 11.5*s;
			dy = y - 14.5*s;
			l = sqrt(dx*dx + dy*dy);
			for(i=0; i<n; i++){
				r = (3.6+3*i)*s;
				if(dx > 0 && fabs(dy) <= dx*0.8391)	/* tan 40° */
					d = fabs(l - r) - 0.9*s;
				else{
					/* past an end: from the nearer end, round */
					ex = dx - r*0.7660;
					ey = fabs(dy) - r*0.6428;
					d = sqrt(ex*ex + ey*ey) - 0.9*s;
				}
				if(cover(d) > a)
					a = cover(d);
			}
			buf[py*w+px] = a*255 + 0.5;
		}
	m = allocimage(display, Rect(0, 0, w, h), GREY8, 0, DBlack);
	if(m != nil)
		loadimage(m, m->r, buf, w*h);
	free(buf);
	if(m != nil){
		i = next++ % nelem(mask);
		freeimage(mask[i].m);
		mask[i].h = h;
		mask[i].n = n;
		mask[i].m = m;
	}
	return m;
}

/* the speaker in r's corner, h high: unlit in off, lit in on */
static Rectangle
volicon(Image *b, Point p, int h, Image *on, Image *off)
{
	Image *m;
	Rectangle r;

	if((m = volmask(h, 3)) == nil)
		return Rpt(p, p);
	r = rectaddpt(m->r, p);
	draw(b, r, off, m, ZP);
	if(muted)
		m = volmask(h, 4);
	else
		m = volmask(h, volarcs());
	if(m != nil)
		draw(b, r, on, m, ZP);
	return r;
}

/* the item, right to left from x: its left end */
int
voldraw(Image *b, int x, Image *off)
{
	Image *m;
	Rectangle r;

	if(!volok){
		volr = ZR;
		return x;
	}
	if((m = volmask(Dy(bar->r), 3)) == nil)
		return x;
	lock(&vollk);
	r = volicon(b, Pt(x-4-Dx(m->r), bar->r.min.y), Dy(bar->r), role[DTextdim], off);
	unlock(&vollk);
	volr = Rect(r.min.x-2, bar->r.min.y, r.max.x+2, bar->r.max.y);
	return r.min.x - 6;
}

static Image*	voloff(void);

/*
 * the level bar, Barht high across the middle of r: the unlit track
 * in the contour of the bar's chips, filled inside it with text
 * colour up to the level, dimmed when muted
 */
static void
volbar(Image *c, Rectangle r, int level, int dim)
{
	Image *off;
	int y;

	y = (r.min.y+r.max.y)/2;
	r.min.y = y-Barht/2;
	r.max.y = r.min.y+Barht;
	off = voloff();
	contour(c, r, 3, off != nil? off : role[DBackalt]);
	freeimage(off);
	r = insetrect(r, 2);
	r.max.x = r.min.x + Dx(r)*level/100;
	draw(c, r, role[dim? DTextdim : DText], nil, ZP);
}

/* the panel's frame under the item, or at the bar's end if there is none, w wide and h high */
static Rectangle
volframe(int w, int h)
{
	Rectangle r;

	r = Rect(0, 0, w, h);
	r = rectaddpt(r, Pt((Dx(volr) > 0? volr.max.x : curmon->r.max.x)-Dx(r), curmon->r.min.y+barheight+4));
	if(r.max.x > curmon->r.max.x-4)
		r = rectaddpt(r, Pt(curmon->r.max.x-4-r.max.x, 0));
	if(r.min.x < curmon->r.min.x)
		r = rectaddpt(r, Pt(curmon->r.min.x-r.min.x, 0));
	return r;
}

/* the unlit, out of the panel's colour */
static Image*
voloff(void)
{
	return allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1,
		mixcol(rolecol(DBackalt), rolecol(DTextdim), 2, 5));
}

/* a level under the item: what it is, the level or muted, the bar */
static void
levelshow(char *name, int level, int muted)
{
	Rectangle r;
	char buf[16];
	int y;

	r = volframe(16+200+16, 6+4+font->height+8+8+10);
	if(volshown == nil || !eqrect(volshown->r, r)){
		freeimage(volshown);
		if((volshown = allocwindow(wscreen, r, Refbackup, DNofill)) == nil)
			return;
		compmark(volshown, Kshadow);
	}
	draw(volshown, r, role[DBackalt], nil, ZP);
	contour(volshown, r, 8, role[DBackalt]);
	y = r.min.y+6+4;
	string(volshown, Pt(r.min.x+16, y), role[DText], ZP, font, name);
	if(muted)
		snprint(buf, sizeof buf, "muted");
	else
		snprint(buf, sizeof buf, "%d%%", level);
	string(volshown, Pt(r.max.x-16-stringwidth(font, buf), y), role[DTextdim], ZP, font, buf);
	y += font->height+8;
	volbar(volshown, Rect(r.min.x+16, y, r.max.x-16, y+8), level, muted);
	flushimage(display, 1);
	voluntil = nsec()/1000000 + Showms;
	if(volc != nil)
		nbsendul(volc, 1);
}

/* the level under the item, gone Showms after the last change */
static void
volshow(void)
{
	if(!volok || Dx(volr) == 0)
		return;
	levelshow("Volume", vollevel(), muted);
}

/* the level shown gone, from the mouse thread */
void
volhide(void)
{
	freeimage(volshown);
	volshown = nil;
	flushimage(display, 1);
}

static void
voltimer(void*)
{
	vlong d;

	threadsetname("voltimer");
	for(;;){
		recvul(volc);
		while((d = voluntil - nsec()/1000000) > 0)
			sleep(d);
		sendul(cmdc, Cvolhide);
	}
}

void
volinit(void)
{
	lock(&vollk);
	volok = volget();
	unlock(&vollk);
	volc = chancreate(sizeof(ulong), 1);
	proccreate(voltimer, nil, STACK);
}

/* the level by d, unmuted */
static void
volstep(int d)
{
	lock(&vollk);
	volget();
	muted = 0;
	vol[0] += d;
	vol[1] += d;
	volput();
	unlock(&vollk);
}

static void
volmute(int on)
{
	lock(&vollk);
	volget();
	if(on < 0)
		on = !muted;
	muted = on;
	volput();
	unlock(&vollk);
}

/* both sides at v, unmuted */
static void
volset(int v)
{
	lock(&vollk);
	muted = 0;
	vol[0] = vol[1] = v;
	volput();
	unlock(&vollk);
}

int
volat(Point p)
{
	return volok && ptinrect(p, volr);
}

typedef struct Vpanel Vpanel;
struct Vpanel
{
	Image	*c;
	Image	*off;
	Rectangle	r;
	Rectangle	sound;	/* its row */
	Rectangle	lbar;	/* the level bar, and the band a click on it takes */
	Rectangle	mute;	/* its row */
};

static void
voldrawpanel(Vpanel *p)
{
	Rectangle r, j;
	char buf[64];
	int y, ih;

	r = p->r;
	draw(p->c, r, role[DBackalt], nil, ZP);
	contour(p->c, r, 8, role[DBackalt]);
	y = r.min.y+6+4;
	string(p->c, Pt(r.min.x+16, y), role[DText], ZP, font, "Volume");
	string(p->c, Pt(r.max.x-16-stringwidth(font, volname), y), role[DTextdim], ZP, font, volname);
	y += font->height+8;
	draw(p->c, Rect(r.min.x+10, y, r.max.x-10, y+1), role[DBorder], nil, ZP);

	/* the current one, sound or mute, in the current's outline */
	j = muted? p->mute : p->sound;
	roundfill(p->c, j, (font->height+8)/4, role[DFocus], ZP);
	roundfill(p->c, insetrect(j, 1), (font->height+8)/4-1, role[DBackalt], ZP);

	ih = 2*font->height;
	volicon(p->c, Pt(p->sound.min.x+8, p->sound.min.y+(Dy(p->sound)-ih)/2), ih, role[DText], p->off);
	y = p->sound.min.y+6;
	string(p->c, Pt(p->lbar.min.x, y), role[DText], ZP, font, "Sound");
	snprint(buf, sizeof buf, "%d%%", vollevel());
	string(p->c, Pt(p->sound.max.x-8-stringwidth(font, buf), y), role[DTextdim], ZP, font, buf);
	volbar(p->c, p->lbar, vollevel(), muted);

	y = p->mute.min.y+4;
	string(p->c, Pt(r.min.x+16, y), role[DText], ZP, font, "Mute");
	string(p->c, Pt(p->mute.max.x-8-stringwidth(font, "B2 on the icon"), y), role[DTextdim], ZP, font, "B2 on the icon");

	y = p->mute.max.y+6;
	draw(p->c, Rect(r.min.x+10, y, r.max.x-10, y+1), role[DBorder], nil, ZP);
	snprint(buf, sizeof buf, "volume: %s %d %d", volname, muted? 0 : vol[0], muted? 0 : vol[1]);
	string(p->c, Pt(r.min.x+16, y+8), role[DTextdim], ZP, font, buf);
	flushimage(display, 1);
}

/* the level for x on the bar */
static int
barlevel(Vpanel *p, int x)
{
	int v;

	v = (x-p->lbar.min.x)*100 / (Dx(p->lbar) > 0? Dx(p->lbar) : 1);
	if(v < 0)
		v = 0;
	if(v > 100)
		v = 100;
	return v;
}

/*
 * the panel under the item: a click or a drag on the bar sets the
 * level, a click on Mute or Sound mutes or not, the wheel and Left
 * and Right step it, m mutes, and the volume keys, which come here
 * and not to shortcuts, do the same; a click outside or Escape
 * closes it
 */
void
volpanel(void)
{
	Vpanel p;
	Channel *kc;
	Alt alts[3];
	char *s;
	Rune ch;
	int w, lh, sh, ih, b, y;

	if(!volok)
		return;
	volhide();
	lock(&vollk);
	volget();
	unlock(&vollk);
	lh = font->height+8;
	ih = 2*font->height;
	sh = 2*font->height+12;
	w = stringwidth(font, "volume: master 100 100");
	if(w < 220)
		w = 220;
	memset(&p, 0, sizeof p);
	/* the rows 6 below the rule, as the displays panel's */
	p.r = volframe(16+w+16, 10+lh+1+6+sh+6+lh+6+1+8+font->height+10);
	y = p.r.min.y+10+lh+1+6;
	p.sound = Rect(p.r.min.x+8, y, p.r.max.x-8, y+sh);
	p.lbar = Rect(p.sound.min.x+8+ih*24/29+14, y+6+font->height+3, p.sound.max.x-8, y+6+font->height+11);
	y += sh+6;
	p.mute = Rect(p.r.min.x+8, y-4, p.r.max.x-8, y-4+lh);
	p.c = allocwindow(wscreen, p.r, Refbackup, DNofill);
	if(p.c == nil)
		return;
	p.off = voloff();
	compmark(p.c, Kshadow);
	voldrawpanel(&p);

	kc = chancreate(sizeof(char*), 16);
	kbdgrab = kc;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = kc;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	for(;;){
		if(alt(alts) == 1){
			ch = 0;
			if(*s == 'c')
				chartorune(&ch, s+1);
			free(s);
			if(ch == Kesc || ch == '\n')
				break;
			if(ch == Kleft || ch == Kdown || ch == Kvoldn)
				volstep(-Step);
			else if(ch == Kright || ch == Kup || ch == Kvolup)
				volstep(Step);
			else if(ch == 'm' || ch == 'M' || ch == Kmute)
				volmute(-1);
			else
				continue;
			voldrawpanel(&p);
			barchanged();
			continue;
		}
		b = mouse->buttons;
		if(b & (8|16)){
			volstep(b & 8? Step : -Step);
			voldrawpanel(&p);
			barchanged();
			while(mouse->buttons)
				readmouse(mousectl);
			continue;
		}
		if(b & 1){
			if(!ptinrect(mouse->xy, p.r))
				break;
			if(ptinrect(mouse->xy, insetrect(p.lbar, -6))){
				/* to the pointer while held */
				while(mouse->buttons & 1){
					volset(barlevel(&p, mouse->xy.x));
					voldrawpanel(&p);
					readmouse(mousectl);
				}
				barchanged();
				continue;
			}
			while(mouse->buttons)
				readmouse(mousectl);
			if(ptinrect(mouse->xy, p.mute))
				volmute(!muted);
			else if(ptinrect(mouse->xy, p.sound))
				volmute(0);
			else
				continue;
			voldrawpanel(&p);
			barchanged();
		}
	}
	kbdgrab = nil;
	while(nbrecv(kc, &s) > 0)
		free(s);
	chanfree(kc);
	while(mouse->buttons)
		readmouse(mousectl);
	freeimage(p.off);
	freeimage(p.c);
	flushimage(display, 1);
}

/* a button on the item: 1 panel, 2 mute, the wheel steps */
void
volclick(Mouse *m)
{
	if(m->buttons & 1)
		volpanel();
	else if(m->buttons & 2){
		volmute(-1);
		volshow();
	}else if(m->buttons & (8|16)){
		volstep(m->buttons & 8? Step : -Step);
		volshow();
	}
	barchanged();
}

/* the item's file: mix or master, both sides, and muted */
char*
volread(void)
{
	char *s;

	if(!volok)
		return smprint("none\n");
	lock(&vollk);
	volget();
	s = smprint("%s %d %d%s\n", volname, vol[0], vol[1], muted? " muted" : "");
	unlock(&vollk);
	return s;
}

/* up [n], down [n], set n, mute, unmute, toggle or panel; the keys' come shown */
char*
volwrite(char **f, int nf)
{
	int n;

	if(!volok){
		lock(&vollk);
		volok = volget();
		unlock(&vollk);
		if(!volok)
			return "no /dev/volume";
	}
	n = nf > 1? atoi(f[1]) : Step;
	if(strcmp(f[0], "panel") == 0 && nf == 1){
		nbsendul(cmdc, Cvolpanel);
		return nil;
	}
	if((strcmp(f[0], "up") == 0 || strcmp(f[0], "down") == 0) && nf <= 2)
		volstep(f[0][0] == 'u'? n : -n);
	else if(strcmp(f[0], "set") == 0 && nf == 2)
		volset(n);
	else if(strcmp(f[0], "mute") == 0 && nf == 1)
		volmute(1);
	else if(strcmp(f[0], "unmute") == 0 && nf == 1)
		volmute(0);
	else if(strcmp(f[0], "toggle") == 0 && nf == 1)
		volmute(-1);
	else
		return "bad volume control";
	nbsendul(cmdc, Cvolshow);
	return nil;
}

/* from the mouse thread, after a write */
void
volshowcmd(void)
{
	volshow();
	barchanged();
}

/*
 * the light of the built-in panel: /dev/light's lcd, where a program
 * serves that, or else vgactl's brightness, where the display's driver
 * sets it: -1 if there is neither
 */
static int
lightget(int fd)
{
	char buf[2048], *p;
	int n;

	if((n = pread(fd, buf, sizeof buf-1, 0)) <= 0)
		return -1;
	buf[n] = 0;
	if(strncmp(buf, "lcd ", 4) == 0)
		return atoi(buf+4);
	if((p = strstr(buf, "\nbrightness ")) == nil || (n = atoi(p+12)) <= 0)
		return -1;
	return n;
}

static int
lightopen(int mode, int *lcd)
{
	int fd;

	*lcd = 1;
	if((fd = open("/dev/light", mode)) >= 0)
		return fd;
	*lcd = 0;
	if((fd = open("/dev/vgactl", mode)) < 0)
		fd = open("#v/vgactl", mode);
	return fd;
}

/* the item's file: percent */
char*
lightread(void)
{
	int fd, n, lcd;

	n = -1;
	if((fd = lightopen(OREAD, &lcd)) >= 0){
		n = lightget(fd);
		close(fd);
	}
	return n >= 0? smprint("%d\n", n) : smprint("none\n");
}

/* up [n], down [n] or set n, shown as the volume is */
char*
lightwrite(char **f, int nf)
{
	int fd, n, v, lcd, set;

	n = nf > 1? atoi(f[1]) : Lightstep;
	set = 0;
	if(strcmp(f[0], "down") == 0)
		n = -n;
	else if(strcmp(f[0], "set") == 0 && nf == 2)
		set = 1;
	else if(strcmp(f[0], "up") != 0)
		return "bad brightness control";
	if((fd = lightopen(ORDWR, &lcd)) < 0)
		return "no brightness control";
	if((v = lightget(fd)) < 0){
		close(fd);
		return "no brightness control";
	}
	if(lcd){
		/* its steps may be larger: it knows what the next one is */
		n = fprint(fd, set? "lcd %d" : "lcd %+d", n);
		v = lightget(fd);
	}else{
		v = set? n : v+n;
		if(v < 1)
			v = 1;
		if(v > 100)
			v = 100;
		n = fprint(fd, "brightness %d", v);
	}
	close(fd);
	if(n < 0 || v < 0)
		return "can't set the brightness";
	light = v;
	nbsendul(cmdc, Clightshow);
	return nil;
}

/* from the mouse thread, after a write */
void
lightshow(void)
{
	levelshow("Brightness", light, 0);
}
