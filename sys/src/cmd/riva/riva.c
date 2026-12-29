#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <cursor.h>
#include <mouse.h>
#include <keyboard.h>
#include <frame.h>
#include <fcall.h>
#include <plumb.h>
#include "dat.h"
#include "fns.h"

/*
 * riva: rio, with colour themes and a status bar
 */

void		resize(void);
void		move(void);
void		delete(void);
void		hide(void);
void		unhide(int);
void		newtile(int);
void		confirmexit(void);
Image*	sweep(Window*, Point*);
static void	newwin(void);
Image*	bandsize(Window*);
Image*	drag(Window*);
void		resized(void);
static int	viewid;	/* view's id when last laid out */
Channel	*exitchan;	/* chan(int) */
Channel	*winclosechan; /* chan(Window*); */
Channel	*kbdchan;	/* chan(char*); */
Rectangle	viewr;
int		threadrforkflag = 0;	/* should be RFENVG but that hides rio from plumber */

void	mousethread(void*);
void	keyboardtap(void*);
void	winclosethread(void*);
void	initcmd(void*);
Channel* initkbd(void);

char		*fontname;

enum
{
	New,
	Reshape,
	Move,
	Delete,
	Hide,
	Overview,
	Exit,
};

enum
{
	Cut,
	Paste,
	Snarf,
	Plumb,
	Look,
	Send,
	Scroll,
};

char		*menu2str[] = {
 [Cut]		"cut",
 [Paste]		"paste",
 [Snarf]		"snarf",
 [Plumb]		"plumb",
 [Look]		"look",
 [Send]		"send",
 [Scroll]		"scroll",
			nil
};

Menu menu2 =
{
	menu2str
};

int	Hidden = Exit+1;

char		*menu3str[100] = {
 [New]		"New",
 [Reshape]	"Resize",
 [Move]		"Move",
 [Delete]		"Delete",
 [Hide]		"Hide",
 [Overview]		"Overview",
 [Exit]		"Exit",
			nil
};

Menu menu3 =
{
	menu3str
};

char *rcargv[] = { "rc", "-i", nil };
char *kbdargv[] = { "rc", "-c", nil, nil };

int errorshouldabort = 0;

void
derror(Display*, char *errorstr)
{
	error(errorstr);
}

void
usage(void)
{
	fprint(2, "usage: riva [-B] [-f font] [-i initcmd] [-k kbdcmd] [-l live|outline] [-s] [-t dark|light]\n");
	exits("usage");
}

/*
 * Antialiased text: Go Regular from fontsrv(4) on /mnt/font.  If
 * nothing is there (or what was there has gone), riva starts
 * fontsrv, which mounts itself there.  Nil if it can't be had.
 */
static char*
gofont(void)
{
	static char go[] = "/mnt/font/GoRegular/13a/font";
	Dir *d;
	int fd, n;

	n = -1;
	if((fd = open("/mnt/font", OREAD)) >= 0){
		n = dirreadall(fd, &d);
		if(n > 0)
			free(d);
		close(fd);
	}
	if(n <= 0 && access("/bin/fontsrv", AEXEC) == 0){
		unmount(nil, "/mnt/font");
		switch(fork()){
		case -1:
			return nil;
		case 0:
			execl("/bin/fontsrv", "fontsrv", nil);
			_exits("exec");
		}
		waitpid();
	}
	if(access(go, AREAD) < 0)
		return nil;
	return go;
}

void
threadmain(int argc, char *argv[])
{
	char *initstr, *kbdin, *s;
	char buf[256];
	Image *i;
	Rectangle r;

	initstr = nil;
	kbdin = nil;
	maxtab = 0;
	clockshort = 1;
	ARGBEGIN{
	case 't':
		s = EARGF(usage());
		for(theme=0; themes[theme]!=nil; theme++)
			if(strcmp(s, themes[theme]) == 0)
				break;
		if(themes[theme] == nil)
			usage();
		break;
	case 'f':
		fontname = EARGF(usage());
		break;
	case 'i':
		initstr = EARGF(usage());
		break;
	case 'k':
		if(kbdin != nil)
			usage();
		kbdin = EARGF(usage());
		break;
	case 'l':
		s = EARGF(usage());
		if(strcmp(s, "live") == 0)
			livemode = Live;
		else if(strcmp(s, "outline") == 0)
			livemode = Outline;
		else
			usage();
		break;
	case 's':
		scrolling = TRUE;
		break;
	case 'B':
		nobar = 1;
		break;
	case 'D':
		debug++;
		break;
	default:
		usage();
	}ARGEND

	if(getwd(buf, sizeof buf) == nil)
		startdir = estrdup(".");
	else
		startdir = estrdup(buf);
	if(fontname == nil)
		fontname = getenv("font");
	if(fontname != nil && fontname[0] == 0){
		free(fontname);
		fontname = nil;
	}
	if(fontname == nil)
		fontname = gofont();
	s = getenv("tabstop");
	if(s != nil)
		maxtab = strtol(s, nil, 0);
	if(maxtab == 0)
		maxtab = 4;
	free(s);

	if(fontname){
		/* check font before barging ahead */
		if(access(fontname, 0) < 0){
			fprint(2, "riva: can't access %s: %r\n", fontname);
			exits("font open");
		}
		putenv("font", fontname);
	}

	snarffd = open("/dev/snarf", OREAD|OCEXEC);
	gotscreen = access("/dev/screen", AEXIST)==0;

	if(geninitdraw(nil, derror, nil, "riva", nil, Refnone) < 0){
		fprint(2, "riva: can't open display: %r\n");
		exits("display open");
	}
	iconinit();
	moninit();
	backdrop();
	if(getenv("wsys") == nil)	/* on the bare console, after the boot screen */
		bootglide();
	cmdc = chancreate(sizeof(ulong), 8);

	exitchan = chancreate(sizeof(int), 0);
	winclosechan = chancreate(sizeof(Window*), 0);

	view = screen;
	viewid = view->id;
	viewr = view->r;
	mousectl = initmouse(nil, screen);
	if(mousectl == nil)
		error("can't find mouse");
	write(mousectl->mfd, "gestures", 8);
	mouse = mousectl;
	kbdchan = initkbd();
	if(kbdchan == nil)
		error("can't find keyboard");
	opentap = chancreate(sizeof(Channel*), 0);
	closetap = chancreate(sizeof(Channel*), 0);
	threadcreate(keyboardtap, nil, STACK);

	wscreen = allocscreen(screen, background, 0);
	if(wscreen == nil)
		error("can't allocate screen");
	compinit();
	liveinit();
	draw(view, viewr, background, nil, ZP);
	barinit();

	timerinit();
	litinit();
	gestinit();
	threadcreate(mousethread, nil, STACK);
	threadcreate(winclosethread, nil, STACK);
	filsys = filsysinit(xfidinit());

	if(filsys == nil)
		fprint(2, "riva: can't create file system server: %r\n");
	else{
		errorshouldabort = 1;	/* suicide if there's trouble after this */
		if(initstr)
			proccreate(initcmd, initstr, STACK);
		if(kbdin){
			kbdargv[2] = kbdin;
			r = deskr;
			r.min.y = r.max.y-Dy(r)/3;
			i = allocwindow(wscreen, r, Refbackup, DNofill);
			wkeyboard = new(i, FALSE, scrolling, 0, nil, "/bin/rc", kbdargv);
			if(wkeyboard == nil)
				error("can't create keyboard window");
		}
		kprintinit();
		threadnotify(shutdown, 1);
		recv(exitchan, nil);
	}
	killprocs();
	closedisplay(display);
	threadexitsall(nil);
}

/*
 * /dev/snarf updates when the file is closed, so we must open our own
 * fd here rather than use snarffd
 */
void
putsnarf(void)
{
	int fd, i, n;

	if(snarffd<0 || nsnarf==0)
		return;
	fd = open("/dev/snarf", OWRITE|OCEXEC);
	if(fd < 0)
		return;
	/* snarf buffer could be huge, so fprint will truncate; do it in blocks */
	for(i=0; i<nsnarf; i+=n){
		n = nsnarf-i;
		if(n >= 256)
			n = 256;
		if(fprint(fd, "%.*S", n, snarf+i) < 0)
			break;
	}
	close(fd);
}

void
getsnarf(void)
{
	int i, n, nb, nulls;
	char *s, *sn;

	if(snarffd < 0)
		return;
	sn = nil;
	i = 0;
	seek(snarffd, 0, 0);
	for(;;){
		if(i > MAXSNARF)
			break;
		if((s = realloc(sn, i+1024+1)) == nil)
			break;
		sn = s;
		if((n = read(snarffd, sn+i, 1024)) <= 0)
			break;
		i += n;
	}
	if(i == 0)
		return;
	sn[i] = 0;
	if((snarf = runerealloc(snarf, i+1)) != nil)
		cvttorunes(sn, i, snarf, &nb, &nsnarf, &nulls);
	free(sn);
}

void
initcmd(void *arg)
{
	char *cmd;
	char *wsys;
	int fd;

	cmd = arg;
	rfork(RFENVG|RFFDG|RFNOTEG|RFNAMEG);
	wsys = getenv("wsys");
	fd = open(wsys, ORDWR);
	if(fd < 0)
		fprint(2, "riva: failed to open wsys: %r\n");
	if(mount(fd, -1, "/mnt/wsys", MREPL, "none") < 0)
		fprint(2, "riva: failed to mount wsys: %r\n");
	if(bind("/mnt/wsys", "/dev/", MBEFORE) < 0)
		fprint(2, "riva: failed to bind wsys: %r\n");
	free(wsys);
	close(fd);
	procexecl(nil, "/bin/rc", "rc", "-c", cmd, nil);
	fprint(2, "riva: exec failed: %r\n");
	exits("exec");
}

char *oknotes[] =
{
	"delete",
	"hangup",
	"kill",
	"exit",
	nil
};

int
shutdown(void *, char *msg)
{
	int i;
	static Lock shutdownlk;
	
	killprocs();
	for(i=0; oknotes[i]; i++)
		if(strncmp(oknotes[i], msg, strlen(oknotes[i])) == 0){
			lock(&shutdownlk);	/* only one can threadexitsall */
			threadexitsall(msg);
		}
	fprint(2, "riva %d: abort: %s\n", getpid(), msg);
	abort();
}

void
killprocs(void)
{
	int i;

	for(i=0; i<nwindow; i++)
		if(window[i]->notefd >= 0)
			write(window[i]->notefd, "hangup", 6); 
}

/*
 * Super with a key is riva's: Left and Right go to the
 * previous and next desktop, 1 to 4 to that one, N makes a new
 * one, Up is Overview, F is fullscreen and back
 */
/* the first rune of s */
static Rune
runeat(char *s)
{
	Rune r;

	chartorune(&r, s);
	return r;
}

static int
superkey(char *s)
{
	Rune r;

	if(!superdown)
		return 0;
	chartorune(&r, s);
	switch(r){
	case Kleft:
		nbsendul(cmdc, Cprev);
		return 1;
	case Kright:
		nbsendul(cmdc, Cnext);
		return 1;
	case 'n':
	case 'N':
		nbsendul(cmdc, Cnewdesk);
		return 1;
	case Kup:
		nbsendul(cmdc, Coverview);
		return 1;
	case 'f':
	case 'F':
		nbsendul(cmdc, Cfull);
		return 1;
	case 'p':
	case 'P':
		nbsendul(cmdc, Cdisplays);
		return 1;
	case ' ':
		nbsendul(cmdc, Clauncher);
		return 1;
	case '\t':
		nbsendul(cmdc, shiftdown? Ccycleback : Ccycle);
		return 1;
	}
	if(r >= '1' && r < '1'+Maxdesk){
		nbsendul(cmdc, Cdesk+r-'1');
		return 1;
	}
	return 0;
}

void
runcmd(int c)
{
	int i, m;

	/*
	 * a button held, as in a selection, belongs to the window that
	 * has it: a switch of desktops or windows under it would wait on
	 * that window as it waits on the mouse
	 */
	if(mouse->buttons)
	switch(c){
	case Coverview: case Cprev: case Cnext: case Cnewdesk: case Cfull:
	case Ccycle: case Ccycleback: case Cdisplays: case Cbardel:
	case Clauncher:
	case Cvolpanel:	/* it would take the button's release */
		return;
	default:
		if(c >= Cdesk)
			return;
	}
	switch(c){
	case Coverview:
		overview();
		break;
	case Cprev:
		deskgo(curdesk-1);
		break;
	case Cnext:
		deskgo(curdesk+1);
		break;
	case Cnewdesk:
		desknew();
		break;
	case Cfull:
		wfullscreen(input);
		break;
	case Cspaces:
		/* on every monitor */
		m = curmonn();
		for(i=0; i<nmon; i++){
			setmon(i);
			deskspaces();
		}
		setmon(m);
		break;
	case Cbarsink:
		barsink();
		break;
	case Ckprint:
		if(wkprint == nil)
			kprintinit();
		break;
	case Cnokprint:
		kprintstop();
		break;
	case Chalt:
		haltglide();
		send(exitchan, nil);
		break;
	case Cbardel:
		bardelete(mouse->xy);
		break;
	case Cdisplays:
		dispanel();
		break;
	case Clauncher:
		launcher();
		break;
	case Cpanelaway:
		panelaway();
		break;
	case Cvolshow:
		volshowcmd();
		break;
	case Clightshow:
		lightshow();
		break;
	case Cvolhide:
		volhide();
		break;
	case Cvolpanel:
		volpanel();
		break;
	case Cinput:
		deskinput();
		break;
	case Credraw:
		themeto(theme);
		break;
	case Cbar:
	case Cnobar:
		barshow(c == Cbar);
		break;
	case Ccycle:
	case Ccycleback:
		cycle(c == Ccycleback);
		break;
	default:
		if(c >= Cdeldesk)
			deskdelete(c-Cdeldesk);
		else if(c >= Cdesk)
			deskgo(c-Cdesk);
		break;
	}
}

/* the brightness and power keys: the machine's, whatever is on the screen */
static int
machinekey(char *s)
{
	Rune r;

	if(*s != 'c')
		return 0;
	r = runeat(s+1);
	return r == Kbrtdn || r == Kbrtup || r == Kpower;
}

void
keyboardtap(void*)
{
	Window *cur = nil;
	Channel *c;
	char *s, *t;

	enum { Akbd, Aopen, Aclose, Awrite, NALT };
	Alt alts[NALT+1] = {
		[Akbd]	{.c = kbdchan, .v = &s, .op = CHANRCV},
		[Aopen] {.c = opentap, .v = &c, .op = CHANRCV},
		[Aclose]{.c = closetap, .v = &c, .op = CHANRCV},
		[Awrite]{.c = nil, .v = &s, .op = CHANNOP},
		[NALT]	{.op = CHANEND},
	};

	threadsetname("keyboardtap");

	for(;;){
		switch(alt(alts)){
		case Akbd:
			if(*s == 'k' || *s == 'K'){
				shiftdown = utfrune(s+1, Kshift) != nil;
				superdown = utfrune(s+1, Kmod4) != nil;
			}
			if(*s == 'c')
				scrollstop();
			if(kbdgrab != nil && (totap == nil || !machinekey(s))){
				if(nbsendp(kbdgrab, s) != 1)
					free(s);
				break;
			}
			if(*s == 'c' && superkey(s+1)){
				free(s);
				break;
			}
			/* Delete with the pointer on a graph, desktop or space on the bar: that goes */
			if(*s == 'c' && runeat(s+1) == Kdel && !superdown && barhover(mouse->xy)){
				nbsendul(cmdc, Cbardel);
				free(s);
				break;
			}
			if(totap == nil)
				goto Bypass;
			if(input != nil && input != cur){	/* context change */
				char *z = smprint("z%d", input->id);
				if(nbsendp(totap, z) != 1){
					free(z);
					goto Bypass;
				}
			}
			cur = input;
			if(nbsendp(totap, s) != 1)
				goto Bypass;
			break;
		case Aopen:
			if(c == fromtap){
				alts[Awrite].c = c;
				alts[Awrite].op = CHANRCV;
			}
			break;
		case Aclose:
			if(c == fromtap){
				fromtap = nil;
				alts[Awrite].c = nil;
				alts[Awrite].op = CHANNOP;
			}
			if(c == totap)
				totap = nil;
			while(nbrecv(c, &t))
				free(t);
			chanfree(c);
			break;
		case Awrite:
			if(input != cur){
				free(s);
				break;
			}
		Bypass:
			cur = input;
			if(cur == nil){
				free(s);
				break;
			}
			sendp(cur->ck, s);
			break;
		}
	}
}

/*
 * r's border as the mouse finds it: Grabout more outside, on the
 * desktop, as the border drawn is thinner than Selborder
 */
Rectangle
grabrect(Rectangle r)
{
	Rectangle g, d;

	g = insetrect(r, -Grabout);
	d = deskr;
	if(r.min.y < d.min.y)	/* fullscreen: over the bar's strip too */
		d.min.y = r.min.y;
	if(!rectclip(&g, d))
		return r;
	return g;
}

int
inborder(Rectangle r, Point xy)
{
	return ptinrect(xy, grabrect(r)) && !ptinrect(xy, insetrect(r, Selborder));
}

Rectangle
whichrect(Rectangle r, Point p, int which)
{
	switch(which){
	case 0:	/* top left */
		r = Rect(p.x, p.y, r.max.x, r.max.y);
		break;
	case 2:	/* top right */
		r = Rect(r.min.x, p.y, p.x+1, r.max.y);
		break;
	case 6:	/* bottom left */
		r = Rect(p.x, r.min.y, r.max.x, p.y+1);
		break;
	case 8:	/* bottom right */
		r = Rect(r.min.x, r.min.y, p.x+1, p.y+1);
		break;
	case 1:	/* top edge */
		r = Rect(r.min.x, p.y, r.max.x, r.max.y);
		break;
	case 5:	/* right edge */
		r = Rect(r.min.x, r.min.y, p.x+1, r.max.y);
		break;
	case 7:	/* bottom edge */
		r = Rect(r.min.x, r.min.y, r.max.x, p.y+1);
		break;
	case 3:	/* left edge */
		r = Rect(p.x, r.min.y, r.max.x, r.max.y);
		break;
	}
	return canonrect(r);
}

int
portion(int x, int lo, int hi)
{
	x -= lo;
	hi -= lo;
	if(x < hi/2){
		if(x < 20)
			return 0;
	} else {
		if(x > hi-20)
			return 2;
	}
	return 1;
}

int
whichcorner(Rectangle r, Point p)
{
	int i, j;
	
	i = portion(p.x, r.min.x, r.max.x);
	j = portion(p.y, r.min.y, r.max.y);
	return 3*j+i;
}

/* thread to allow fsysproc to synchronize window closing with main proc */
void
winclosethread(void*)
{
	Window *w;

	threadsetname("winclosethread");
	for(;;){
		w = recvp(winclosechan);
		wclose(w);
	}
}

/*
 * Button 6 - keyboard toggle - has been pressed.
 * Send event to keyboard, wait for button up, send that.
 * Note: there is no coordinate translation done here; this
 * is just about getting button 6 to the keyboard simulator.
 */
void
keyboardhide(void)
{
	send(wkeyboard->mc.c, mouse);
	do
		readmouse(mousectl);
	while(mouse->buttons & (1<<5));
	send(wkeyboard->mc.c, mouse);
}

void
mousethread(void*)
{
	int sending, inside, scrolling, moving, ev;
	Window *w, *winput;
	Image *i;
	Point xy;
	Mouse tmp;
	enum {
		MReshape,
		MMouse,
		MCmd,
		MGest,
		NALT
	};
	static Alt alts[NALT+1];
	ulong cmd;
	Gesture g;

	threadsetname("mousethread");
	sending = FALSE;
	scrolling = FALSE;

	alts[MReshape].c = mousectl->resizec;
	alts[MReshape].v = nil;
	alts[MReshape].op = CHANRCV;
	alts[MMouse].c = mousectl->c;
	alts[MMouse].v = &mousectl->Mouse;
	alts[MMouse].op = CHANRCV;
	alts[MCmd].c = cmdc;
	alts[MCmd].v = &cmd;
	alts[MCmd].op = CHANRCV;
	alts[MGest].c = gestc;
	alts[MGest].v = &g;
	alts[MGest].op = CHANRCV;
	alts[NALT].op = CHANEND;

	for(;;){
	    mousefree = TRUE;
	    ev = alt(alts);
	    mousefree = FALSE;
	    switch(ev){
		case MReshape:
			resized();
			break;
		case MGest:
			gesture(&g);
			break;
		case MCmd:
			runcmd(cmd);
			break;
		case MMouse:
			if(mouse->buttons)
				scrollstop();
			/* the monitor worked on is the mouse's */
			if(mouse->buttons == 0 && nmon > 1 && monat(mouse->xy) != curmonn()){
				setmon(monat(mouse->xy));
				barchanged();
			}
			if(barfloat(mouse))
				break;
			if(wkeyboard!=nil && (mouse->buttons & (1<<5))){
				keyboardhide();
				break;
			}
		Again:
			moving = FALSE;
			winput = input;
			/* override everything for the keyboard window */
			if(wkeyboard!=nil && ptinrect(mouse->xy, wkeyboard->screenr)){
				/* make sure it's on top; this call is free if it is */
				wtopme(wkeyboard);
				winput = wkeyboard;
			}
			if(winput!=nil && !winput->deleted && winput->i!=nil){
				/* convert to logical coordinates */
				xy.x = mouse->xy.x + (winput->i->r.min.x-winput->screenr.min.x);
				xy.y = mouse->xy.y + (winput->i->r.min.y-winput->screenr.min.y);

				/* the up and down scroll buttons are not subject to the usual rules */
				if((mouse->buttons&(8|16)) && !winput->mouseopen
				&& !(barunder(mouse->xy) && volat(mouse->xy)))
					goto Sending;

				inside = ptinrect(mouse->xy, insetrect(winput->screenr, Selborder));
				if(winput->mouseopen)
					scrolling = FALSE;
				else if(scrolling)
					scrolling = mouse->buttons;
				else
					scrolling = mouse->buttons && ptinrect(xy, winput->scrollr);
				/* topped will be zero or less if window has been bottomed */
				if(sending == FALSE && !scrolling && inborder(winput->screenr, mouse->xy) && winput->topped>0
				&& wpointto(mouse->xy) == winput)
					moving = TRUE;
				else if(inside && (scrolling || winput->mouseopen || (mouse->buttons&1)))
					sending = TRUE;
			}else
				sending = FALSE;
			if(sending){
			Sending:
				wsetcursor(winput, FALSE);
				if(mouse->buttons == 0)
					sending = FALSE;
				tmp = mousectl->Mouse;
				tmp.xy = xy;
				send(winput->mc.c, &tmp);
				continue;
			}
			if(moving && mouse->buttons == 2){
				/* button 2 on the border: fullscreen and back */
				wfullscreen(winput);
				goto Drain;
			}
			if(moving && (mouse->buttons&7)){
				incref(winput);
				sweeping = TRUE;
				if(mouse->buttons & 3)
					i = bandsize(winput);
				else
					i = drag(winput);
				sweeping = FALSE;
				if(i != nil){
					wcurrent(winput);
					wsendctlmesg(winput, Reshaped, i->r, i);
				}
				wclose(winput);
				continue;
			}
			w = wpointto(mouse->xy);
			if(w == nil && mouse->buttons && barclick(mouse))
				goto Drain;
			if(w!=nil && inborder(w->screenr, mouse->xy))
				riosetcursor(corners[whichcorner(w->screenr, mouse->xy)]);
			else
				wsetcursor(w, FALSE);
			/* we're not sending the event, but if button is down maybe we should */
			if(mouse->buttons){
				/* w->topped will be zero or less if window has been bottomed */
				if(w==nil || (w==winput && w->topped>0)){
					if(mouse->buttons & 1){
						if(w == nil)
							menuwith(1);
					}else if(mouse->buttons & 2){
						if(winput && !winput->deleted && !winput->mouseopen){
							incref(winput);
							button2menu(winput);
							wclose(winput);
						}
					}else if(mouse->buttons & 4)
						button3menu();
				}else{
					/* if button 1 event in the window, top the window and wait for button up. */
					/* otherwise, top the window and pass the event on */
					if(wtop(mouse->xy) && (mouse->buttons!=1 || inborder(w->screenr, mouse->xy)))
						goto Again;
					goto Drain;
				}
			}
			break;

		Drain:
			/* a menu or panel may have read the button up already */
			while(mousectl->buttons)
				readmouse(mousectl);
			goto Again;	/* recalculate mouse position, cursor */
		}
	}
}

int
wtopcmp(void *a, void *b)
{
	return (*(Window**)a)->topped - (*(Window**)b)->topped;
}

/*
 * the screen changed: the monitors read again, each window kept in
 * place on its monitor, moved and scaled with it if the monitor
 * moved or changed size; those on monitors gone to the first, on its
 * desktop shown
 */
void
resized(void)
{
	Image *im;
	int i, j, k, m, n, oldn, moved, shown, same;
	Rectangle r, oldr[Maxmon];
	Window *full[Maxmon];
	Image *fulli[Maxmon];
	Window *cur;
	static Mon old[Maxmon];
	Window *w;
	Mouse mm;
	Screen *ws;

	if(getwindow(display, Refnone) < 0)
		error("failed to re-attach window");
	freescrtemps();
	/* attached to a new screen, it is the same Image but another id */
	if(view->id == viewid && monsame()){
		/* at most the monitors' dpi, or samesize */
		moninit();
		barinit();
		themeto(theme);
		return;
	}
	same = view->id == viewid;
	view = screen;
	viewid = view->id;
	for(i=0; i<nmon; i++){
		freeimage(mon[i].mbar);
		mon[i].mbar = nil;
		oldr[i] = mon[i].r;
	}
	oldn = nmon;
	memmove(old, mon, sizeof old);
	moninit();
	dispresized();
	monlost(old, oldn, oldr);
	backdrop();
	/*
	 * the monitors laid out anew on the screen there was: it is kept.
	 * Another one on the same view would be composed together with it,
	 * and it, till its last window goes, over the new one's windows.
	 */
	if(!same){
		/* the new screen before the old goes, so the kernel's console stays off */
		ws = allocscreen(screen, background, 0);
		if(ws == nil)
			error("can't re-allocate screen");
		freescreen(wscreen);
		wscreen = ws;
		compinit();
	}
	draw(view, view->r, background, nil, ZP);
	barinit();
	qsort(window, nwindow, sizeof(window[0]), wtopcmp);
	n = 0;
	cur = nil;
	for(i=0; i<nwindow; i++){
		w = window[i];
		r = monmove(w, old, oldn, oldr, &moved);
		if(!w->fullscreen){
			r = rectonscreen(r);
			if(!goodrect(r))
				r = rectsubpt(w->i->r, subpt(w->i->r.min, r.min));
		}
		for(j=0; j<nhidden; j++)
			if(w == hidden[j])
				break;
		if(moved && !(w->panel && j < nhidden && !w->deskaway)){
			/* shown if on its monitor's desktop shown; a launcher's put away stays so */
			for(m=0; m<nmon; m++)
				for(k=0; k<Maxdesk; k++)
					if(mon[m].mdeskcur[k] == w)
						mon[m].mdeskcur[k] = nil;
			shown = w->desk == mon[w->mon].mcurdesk && !w->soloed;
			w->deskaway = !shown;
			if(shown && j < nhidden){
				--nhidden;
				memmove(hidden+j, hidden+j+1, (nhidden-j)*sizeof(Window*));
				j = nhidden;
			}else if(!shown && j == nhidden && nhidden < nelem(hidden)){
				if(w == input){
					/* a selection in it ends: it waits for the button, wuncurrent for it */
					if(mouse->buttons && w->i != nil){
						mm = *mouse;
						mm.buttons = 0;
						mm.xy = addpt(mm.xy, subpt(w->i->r.min, w->screenr.min));
						send(w->mc.c, &mm);
					}
					wuncurrent(w);
				}
				hidden[nhidden++] = w;
				j = nhidden-1;
			}
		}
		/* back where it was, it was current when it went: again */
		if(moved && w->home == 0 && w->homecur){
			w->homecur = 0;
			if(j == nhidden && cur == nil){
				incref(w);
				cur = w;
			}
		}
		incref(w);
		if(j < nhidden){
			im = allocimage(display, r, screen->chan, 0, DNofill);
			r = ZR;
		} else {
			im = allocwindow(wscreen, r, Refbackup, DNofill);
		}
		if(im!=nil){
			if(w->fullscreen && j == nhidden && n < nelem(full)){
				incref(w);
				full[n] = w;
				fulli[n++] = im;
			}
			wsendctlmesg(w, Reshaped, r, im);
		}
		wclose(w);
	}
	/*
	 * a fullscreen window shown is over its monitor's bar, once it
	 * has its new image: until then the bar goes on top
	 */
	for(i=0; i<n; i++){
		waitdrawn(full[i], fulli[i]);
		if(!full[i]->deleted && full[i]->i == fulli[i])
			wtopme(full[i]);
		wclose(full[i]);
	}
	if(n > 0)
		bartop();
	/* unless another window was made current meanwhile */
	if(cur != nil){
		if(!cur->deleted && input == nil)
			wcurrent(cur);
		wclose(cur);
	}
	/* desktops left for a monitor now back, and spaces left, go */
	m = curmonn();
	for(i=0; i<nmon; i++){
		setmon(i);
		deskguests();
	}
	setmon(m);
	viewr = view->r;
	barchanged();
	flushimage(display, 1);
}

int
obscured(Window *w, Rectangle r, int i)
{
	Window *t;

	if(Dx(r) < font->height || Dy(r) < font->height)
		return 1;
	if(!rectclip(&r, screen->r))
		return 1;
	for(; i<nwindow; i++){
		t = window[i];
		if(t == w || t->topped <= w->topped)
			continue;
		if(Dx(t->screenr) == 0 || Dy(t->screenr) == 0 || rectXrect(r, t->screenr) == 0)
			continue;
		if(r.min.y < t->screenr.min.y)
			if(!obscured(w, Rect(r.min.x, r.min.y, r.max.x, t->screenr.min.y), i))
				return 0;
		if(r.min.x < t->screenr.min.x)
			if(!obscured(w, Rect(r.min.x, r.min.y, t->screenr.min.x, r.max.y), i))
				return 0;
		if(r.max.y > t->screenr.max.y)
			if(!obscured(w, Rect(r.min.x, t->screenr.max.y, r.max.x, r.max.y), i))
				return 0;
		if(r.max.x > t->screenr.max.x)
			if(!obscured(w, Rect(t->screenr.max.x, r.min.y, r.max.x, r.max.y), i))
				return 0;
		return 1;
	}
	return 0;
}

char*
shortlabel(char *s)
{
	enum { NBUF=60 };
	static char buf[NBUF*UTFmax];
	int i, k, l;
	Rune r;

	l = utflen(s);
	if(l < NBUF-2)
		return estrdup(s);
	k = i = 0;
	while(i < NBUF/2){
		k += chartorune(&r, s+k);
		i++;
	}
	strncpy(buf, s, k);
	strcpy(buf+k, "...");
	while((l-i) >= NBUF/2-4){
		k += chartorune(&r, s+k);
		i++;
	}
	strcat(buf, s+k);
	return estrdup(buf);
}

/* the windows the button 3 menu lists: hidden ones, this desktop's first, then covered ones */
static Window	*menuw[Maxwin];
static int	nmenuhidden;

/*
 * the button the menu was opened with: its items pick windows,
 * sweep and drag with it, and any other button cancels
 */
int	menubut = 4;

void
button3menu(void)
{
	menuwith(3);
}

/* the button 3 menu, worked with button but */
void
menuwith(int but)
{
	int i, n;
	Window *w;

	n = hiddenwins(menuw, nelem(menuw));
	nmenuhidden = n;
	for(i=0; i<nwindow && n<nelem(menuw); i++){
		w = window[i];
		if(Dx(w->screenr) > 0 && obscured(w, w->screenr, 0))
			menuw[n++] = w;
	}
	if(n >= nelem(menu3str)-Hidden)
		n = nelem(menu3str)-Hidden-1;
	for(i=0; i<n; i++){
		free(menu3str[i+Hidden]);
		menu3str[i+Hidden] = shortlabel(menuw[i]->label);
	}
	for(i+=Hidden; menu3str[i]; i++){
		free(menu3str[i]);
		menu3str[i] = nil;
	}
	sweeping = TRUE;
	i = rmenuhit(but, mousectl, &menu3, wscreen, menu3str[Hidden] != nil? Hidden : 0);
	/* it sweeps and drags with the button that picked it */
	menubut = menupick;
	switch(i){
	case -1:
		break;
	case New:
		newwin();
		break;
	case Reshape:
		resize();
		break;
	case Move:
		move();
		break;
	case Delete:
		delete();
		break;
	case Hide:
		hide();
		break;
	case Overview:
		sweeping = FALSE;
		overview();
		break;
	case Exit:
		confirmexit();
		break;
	default:
		unhide(i);
		break;
	}
	sweeping = FALSE;
	menubut = 4;
}

void
button2menu(Window *w)
{
	if(w->scrolling)
		menu2str[Scroll] = "noscroll";
	else
		menu2str[Scroll] = "scroll";
	switch(rmenuhit(2, mousectl, &menu2, wscreen, 0)){
	case Cut:
		wsnarf(w);
		wcut(w);
		wscrdraw(w);
		break;

	case Snarf:
		wsnarf(w);
		break;

	case Paste:
		getsnarf();
		wpaste(w);
		wscrdraw(w);
		break;

	case Plumb:
		wplumb(w);
		break;

	case Look:
		wlook(w);
		break;

	case Send:
		wsend(w);
		break;

	case Scroll:
		if(w->scrolling ^= 1)
			wshow(w, w->nr);
		break;
	}
	flushimage(display, 1);
	wsendctlmesg(w, Wakeup, ZR, nil);
}

/* windows go below the status bar */
Point
onscreen(Point p)
{
	p.x = max(deskr.min.x, p.x);
	p.x = min(deskr.max.x-1, p.x);
	p.y = max(deskr.min.y, p.y);
	p.y = min(deskr.max.y-1, p.y);
	return p;
}

enum
{
	Bandwid	= 2,	/* the rubber band */
	Bracket	= 14,	/* Resize's corner brackets: length */
	Bracketwid	= 4,	/* and width */
};

/*
 * the rubber band of a sweep, drawn in a window over the whole
 * screen holding a picture of it taken as the sweep starts: New's
 * is filled faintly with the band's colour; Resize's is hollow,
 * with corner brackets.  Between mouse moves only what changes is
 * put back from the picture and drawn again, composed off screen
 * and flushed once, so no frame shows the band half gone
 */
static Image	*bandov, *bandunder, *bandtmp;
static Rectangle	bandr;
static int	bandresize;

static int
bandshown(Rectangle r)
{
	return Dx(r) > 2*Bracket && Dy(r) > 2*Bracket;
}

/* the band for r drawn into the scratch image, clipped to d */
static void
banddraw(Rectangle r, Rectangle d)
{
	static Image *faint;
	Rectangle b[4+8];
	Point c[4];
	int i, n;

	replclipr(bandtmp, 0, d);
	draw(bandtmp, d, bandunder, nil, d.min);
	if(bandshown(r)){
		if(!bandresize){
			if(faint == nil)
				faint = allocimage(display, Rect(0, 0, 1, 1), GREY8, 1, 0x26262626);
			draw(bandtmp, r, role[DOutlinehi], faint, ZP);
		}
		b[0] = Rect(r.min.x, r.min.y, r.max.x, r.min.y+Bandwid);
		b[1] = Rect(r.min.x, r.max.y-Bandwid, r.max.x, r.max.y);
		b[2] = Rect(r.min.x, r.min.y+Bandwid, r.min.x+Bandwid, r.max.y-Bandwid);
		b[3] = Rect(r.max.x-Bandwid, r.min.y+Bandwid, r.max.x, r.max.y-Bandwid);
		n = 4;
		if(bandresize){
			c[0] = r.min;
			c[1] = Pt(r.max.x-Bracket, r.min.y);
			c[2] = Pt(r.min.x, r.max.y-Bracket);
			c[3] = Pt(r.max.x-Bracket, r.max.y-Bracket);
			for(i=0; i<4; i++){
				b[n++] = Rect(c[i].x, (i<2? r.min.y : r.max.y-Bracketwid), c[i].x+Bracket, (i<2? r.min.y+Bracketwid : r.max.y));
				b[n++] = Rect((i&1? r.max.x-Bracketwid : r.min.x), c[i].y, (i&1? r.max.x : r.min.x+Bracketwid), c[i].y+Bracket);
			}
		}
		for(i=0; i<n; i++)
			draw(bandtmp, b[i], role[DOutlinehi], nil, ZP);
	}
	draw(bandov, d, bandtmp, nil, d.min);
}

/* the parts of a not in b, at most 4 */
static int
rectminus(Rectangle a, Rectangle b, Rectangle *out)
{
	int n;

	if(!rectXrect(a, b)){
		out[0] = a;
		return 1;
	}
	n = 0;
	if(a.min.y < b.min.y)
		out[n++] = Rect(a.min.x, a.min.y, a.max.x, b.min.y);
	if(a.max.y > b.max.y)
		out[n++] = Rect(a.min.x, b.max.y, a.max.x, a.max.y);
	if(a.min.x < b.min.x)
		out[n++] = Rect(a.min.x, max(a.min.y, b.min.y), b.min.x, min(a.max.y, b.max.y));
	if(a.max.x > b.max.x)
		out[n++] = Rect(b.max.x, max(a.min.y, b.min.y), a.max.x, min(a.max.y, b.max.y));
	return n;
}

/* the edges of r, Bracket wide inwards: where band and brackets are */
static int
rectedges(Rectangle r, Rectangle *out)
{
	int w;

	w = Bracket;
	out[0] = Rect(r.min.x, r.min.y, r.max.x, r.min.y+w);
	out[1] = Rect(r.min.x, r.max.y-w, r.max.x, r.max.y);
	out[2] = Rect(r.min.x, r.min.y, r.min.x+w, r.max.y);
	out[3] = Rect(r.max.x-w, r.min.y, r.max.x, r.max.y);
	return 4;
}

/* the sweep over: the band and its window go */
static void
bandend(void)
{
	freeimage(bandov);
	freeimage(bandunder);
	freeimage(bandtmp);
	bandov = bandunder = bandtmp = nil;
	bandr = ZR;
	flushimage(display, 1);
}

static void
band(Rectangle r, int resize)
{
	Rectangle d[16], s;
	int i, n;

	if(bandov == nil){
		s = screen->r;
		bandunder = allocimage(display, s, screen->chan, 0, DNofill);
		bandtmp = allocimage(display, s, screen->chan, 0, DNofill);
		if(bandunder == nil || bandtmp == nil)
			goto Out;
		draw(bandunder, s, screen, nil, s.min);
		bandov = allocwindow(wscreen, s, Refbackup, DNofill);
		if(bandov == nil)
			goto Out;
		draw(bandov, s, bandunder, nil, s.min);
		bandr = ZR;
	}
	bandresize = resize;
	if(!bandshown(r))
		r = ZR;
	n = 0;
	if(!bandshown(bandr))
		bandr = ZR;
	if(Dx(bandr) > 0 && Dx(r) > 0){
		n += rectminus(bandr, r, d+n);
		n += rectminus(r, bandr, d+n);
		n += rectedges(bandr, d+n);
		n += rectedges(r, d+n);
	}else if(Dx(bandr) > 0)
		d[n++] = bandr;
	else if(Dx(r) > 0)
		d[n++] = r;
	for(i=0; i<n; i++)
		if(Dx(d[i]) > 0 && Dy(d[i]) > 0)
			banddraw(r, d[i]);
	bandr = r;
	flushimage(display, 1);
	return;
Out:
	bandend();
}


/* what a click at p means to Resize or New */
enum
{
	Pnone,
	Pwin,	/* another window's size */
	Pback,	/* the desktop's: maximised */
	Pdesk,	/* that, on desktop *d */
	Pspace,	/* fullscreen */
	Pplus,	/* fullscreen, by the bar's + */
	Prestore,	/* out of fullscreen, back where it was */
};

static int	sizeat(Window*, Point, Rectangle*, int*);
static Rectangle	cascade(Rectangle);
static Rectangle	freearea(Window*, Point);
static Rectangle	spaced(Rectangle, Window*);
static int	sweepclick;	/* Resize's sweep ended in a click, */
static Point	sweepat;	/* there */

/* the cursor for Resize of w, or New if w is nil, at p, without a band */
static void
sizehint(Window *w, Point p)
{
	static Cursor *c[] = {
	[Pnone]	&sizecursor,
	[Pwin]	&copycursor,
	[Pback]	&maxcursor,
	[Pdesk]	&deskcursor,
	[Pspace]	&fullszcursor,
	[Pplus]	&fullszcursor,
	[Prestore]	&unfullcursor,
	};
	Rectangle r;
	int d;

	int k;

	k = sizeat(w, p, &r, &d);
	riosetcursor(k == Pnone && w == nil? &newcursor : c[k]);
}

/*
 * sweep a rectangle with button 3, or, from *start, button 1 (it
 * is down already); a new window's or, if w is not nil, w's new
 * size.  A click with button 3 that shows no band sets sweepclick
 */
Image*
sweep(Window *w, Point *start)
{
	Image *i;
	Rectangle r;
	Point p0, p;
	int but;

	menuing = TRUE;
	sweepclick = 0;
	riosetcursor(w!=nil? &sizecursor : &newcursor);
	if(w != nil){
		w->sizing = TRUE;
		wsendctlmesg(w, Repaint, ZR, nil);
	}
	if(start != nil){
		p0 = onscreen(*start);
		but = 1;
	}else{
		while(mouse->buttons == 0){
			sizehint(w, mouse->xy);
			readmouse(mousectl);
			setmon(monat(mouse->xy));
			barpush(mouse);
		}
		p0 = onscreen(mouse->xy);
		but = menubut;
	}
	p = p0;
	r = Rpt(p0, p0);
	if(start == nil)
		sizehint(w, mouse->xy);
	while(mouse->buttons == but){
		if(!eqpt(mouse->xy, p)){
			p = onscreen(mouse->xy);
			r = canonrect(Rpt(p0, p));
			band(r, w != nil);
			if(bandshown(r))
				riosetcursor(w != nil? &sizecursor : &newcursor);
			else if(start == nil)
				sizehint(w, mouse->xy);
		}
		readmouse(mousectl);
	}
	bandend();
	if(start == nil && mouse->buttons == 0 && !bandshown(r)){
		sweepclick = 1;
		sweepat = mouse->xy;
		goto Rescue;
	}
	if(mouse->buttons != 0 || !goodrect(r))
		goto Rescue;
	/* an old window's picture kept till it draws its new size */
	if(w != nil)
		i = liveimage(w, r);
	else
		i = allocwindow(wscreen, r, Refbackup, DNofill);
	if(i == nil)
		goto Rescue;
	riosetcursor(corners[whichcorner(i->r, mouse->xy)]);
	goto Return;

 Rescue:
	riosetcursor(nil);
	i = nil;
	flushimage(display, 1);
	while(mouse->buttons)
		readmouse(mousectl);

 Return:
	if(w != nil){
		w->sizing = FALSE;
		if(i == nil)
			wsendctlmesg(w, Repaint, ZR, nil);
	}
	menuing = FALSE;
	return i;
}

void
drawedge(Image **bp, Image *col, Rectangle r)
{
	Image *b = *bp;
	if(b != nil && Dx(b->r) == Dx(r) && Dy(b->r) == Dy(r))
		originwindow(b, r.min, r.min);
	else{
		freeimage(b);
		b = allocwindow(wscreen, r, Refbackup, DNofill);
		if(b != nil) draw(b, r, col, nil, ZP);
		*bp = b;
	}
}

void
drawborder(Rectangle r, Image *col)
{
	static Image *b[4], *lastcol;

	if(col != lastcol){
		freeimage(b[0]), b[0] = nil;
		freeimage(b[1]), b[1] = nil;
		freeimage(b[2]), b[2] = nil;
		freeimage(b[3]), b[3] = nil;
	}
	if(col != nil){
		r = canonrect(r);
		drawedge(&b[0], col, Rect(r.min.x, r.min.y, r.min.x+Borderwidth, r.max.y));
		drawedge(&b[1], col, Rect(r.min.x+Borderwidth, r.min.y, r.max.x-Borderwidth, r.min.y+Borderwidth));
		drawedge(&b[2], col, Rect(r.max.x-Borderwidth, r.min.y, r.max.x, r.max.y));
		drawedge(&b[3], col, Rect(r.min.x+Borderwidth, r.max.y-Borderwidth, r.max.x-Borderwidth, r.max.y));
	}
	lastcol = col;
}

/*
 * Live moves and resizes: the window itself follows the mouse,
 * where devdraw composes and the screen is near; else, or once
 * frames get slow, an outline does.  -l live or -l outline says
 * which, whatever the screen.
 */
enum
{
	Slowlink	= 8,	/* ms, a flush slower than this is far away */
	Slowframe	= 33,	/* ms, live frames slower than this on average */
	Liveevery	= 50,	/* ms at least between a live resize's new images */
	Liveheld	= 50,	/* ms at most the screen waits for a program to draw its new size */
};

static int	farscreen;	/* the screen is over a slow link */

/* how far the screen is: the time of a few flushes */
void
liveinit(void)
{
	Image *t;
	vlong t0;
	int i;

	farscreen = 0;
	t = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 0, DBlack);
	if(t == nil)
		return;
	flushimage(display, 1);
	t0 = nsec();
	for(i=0; i<4; i++){
		draw(t, t->r, display->white, nil, ZP);
		flushimage(display, 1);
	}
	if((nsec()-t0)/4000000 > Slowlink)
		farscreen = 1;
	freeimage(t);
}

static int
golive(void)
{
	if(livemode == Live)
		return 1;
	return livemode == Auto && composing && !farscreen;
}

/* the mean of the last frame times, in ms */
typedef struct Pace Pace;
struct Pace
{
	int	ms[4];
	int	n;
};

static int
paced(Pace *p, vlong t0)
{
	int i, n, sum;

	p->ms[p->n++ % nelem(p->ms)] = (nsec()-t0)/1000000;
	n = p->n < nelem(p->ms)? p->n : nelem(p->ms);
	sum = 0;
	for(i=0; i<n; i++)
		sum += p->ms[i];
	return livemode == Live || n < 2 || sum/n <= Slowframe;
}

/*
 * the latest of the mouse events waiting with the same buttons: a
 * button let go, or pressed, is never passed over
 */
static void
latestmouse(void)
{
	Mouse m;
	int b;

	readmouse(mousectl);
	b = mouse->buttons;
	while(mouse->buttons == b && nbrecv(mousectl->c, &m) > 0)
		mousectl->Mouse = m;
}

/*
 * on the bar, the outline of a window d big, held at dm, as small
 * as on the desktops there
 */
Rectangle
barsize(Point xy, Point dm, Point d)
{
	int h;

	h = Dy(insetrect(minir[0], 3));
	xy = subpt(xy, Pt(dm.x*h/Dy(deskr), dm.y*h/Dy(deskr)));
	return Rect(xy.x, xy.y, xy.x+d.x*h/Dy(deskr)+1, xy.y+d.y*h/Dy(deskr)+1);
}

/*
 * w at r at once, at another size: the screen held till its program
 * has drawn, so the frame, the picture and the shadow come together
 */
static int
dragsize(Window *w, Rectangle r)
{
	Image *i;

	i = liveimage(w, r);
	if(i == nil)
		return 0;
	comphold(1);
	flushimage(display, 1);
	wsendctlmesg(w, Reshaped, r, i);
	waitdrawn(w, i);
	comphold(0);
	flushimage(display, 1);
	return 1;
}

Image*
drag(Window *w)
{
	Point p, d, dm;
	Rectangle r, or, start;
	Pace pace;
	vlong t0;
	int live, moved, sized, to, onbar, home, m;

	menuing = TRUE;
	riosetcursor(&boxcursor);
	start = w->screenr;
	home = m = w->mon;
	dm = subpt(mouse->xy, start.min);
	d = subpt(start.max, start.min);
	or = start;
	live = golive();
	moved = 0;	/* its image is not where screenr has it */
	sized = 0;	/* it took another monitor's size on the way */
	onbar = 0;
	memset(&pace, 0, sizeof pace);
	if(!live)
		drawborder(or, sizecol);
	while(mouse->buttons==menubut && !w->deleted){
		/* on the bar: a drop on a desktop there sends it there */
		bardrag(w, mouse->xy);
		if(barunder(mouse->xy)){
			drawborder(barsize(mouse->xy, dm, d), sizecol);
			onbar = 1;
			latestmouse();
			continue;
		}
		if(onbar){
			onbar = 0;
			if(live)
				drawborder(ZR, nil);
			else
				drawborder(or, sizecol);
		}
		/* over to a monitor of another dpi: its size there, in the hand */
		m = mondrag(start, home, m, dm, mouse->xy, &r);
		if(!eqrect(r, or)){
			if(live && (Dx(r) != Dx(or) || Dy(r) != Dy(or))){
				monkeep(w, r, m);
				if(dragsize(w, r)){
					sized = 1;
					moved = 0;
				}else
					live = 0;
				memset(&pace, 0, sizeof pace);
			}else if(live){
				/* the window itself, its corners and shadow with it */
				t0 = nsec();
				originwindow(w->i, w->i->r.min, r.min);
				flushimage(display, 1);
				moved = 1;
				if(!paced(&pace, t0))
					live = 0;
			}
			if(!live)
				drawborder(r, sizecol);
			or = r;
		}
		latestmouse();
	}
	r = or;
	drawborder(r, nil);
	to = mouse->buttons == 0 && !w->deleted ? bardrag(w, mouse->xy) : -1;
	bardrag(nil, ZP);
	p = mouse->xy;
	riosetcursor(inborder(r, p) ? corners[whichcorner(r, p)] : nil);
	menuing = FALSE;
	if(to >= 0 || mouse->buttons!=0 || onbar || w->deleted || !goodrect(r)
	|| !sized && eqrect(r, w->screenr)){
		/* as it was; to that desktop so */
		if(!w->deleted){
			if(sized){
				monkeep(w, start, home);
				dragsize(w, start);
			}else if(moved)
				originwindow(w->i, w->i->r.min, w->screenr.min);
			if(to >= 0)
				deskdrop(w, to);
		}
		flushimage(display, 1);
		while(mouse->buttons)
			readmouse(mousectl);
		return nil;
	}
	monkeep(w, r, m);
	/* the picture moved with it, not an image not yet drawn */
	return liveimage(w, r);
}

/*
 * a window's new image at r while it is resized live: the old
 * picture at the top left, the back colour only where it was not
 */
Image*
liveimage(Window *w, Rectangle r)
{
	Image *i;
	int dx, dy;

	i = allocwindow(wscreen, r, Refbackup, rolecol(DBack));
	if(i == nil)
		return nil;
	wcompimage(w, i);
	dx = Dx(w->i->r);
	dy = Dy(w->i->r);
	/*
	 * a new size of a window that draws itself: the inside of the
	 * old border only, as the new border comes when the window takes
	 * its size, or a slow program's window collects one each step
	 */
	if((Dx(r) != dx || Dy(r) != dy) && w->mouseopen && w->drawsown){
		draw(i, insetrect(Rect(r.min.x, r.min.y, r.min.x+dx, r.min.y+dy), Selborder),
			w->i, nil, addpt(w->i->r.min, Pt(Selborder, Selborder)));
		return i;
	}
	draw(i, r, w->i, nil, w->i->r.min);
	return i;
}

/*
 * live, the window takes each new size as the mouse goes, as often
 * as every Liveevery ms, and its program redraws; the last comes
 * when the button is let go
 */
Image*
bandsize(Window *w)
{
	Rectangle r, or;
	Point p, startp;
	Image *i;
	Timer *tm;
	Pace pace;
	Alt alts[3];
	vlong t0, last, held;
	int which, owhich, but, live, pending, ms;

	owhich = -1;
	or = w->screenr;
	but = mouse->buttons;
	startp = onscreen(mouse->xy);
	live = golive() && !w->noliveresize;
	pending = 0;
	last = 0;
	held = 0;
	tm = nil;
	memset(&pace, 0, sizeof pace);
	if(!live)
		drawborder(or, sizecol);
	for(;;){
		p = onscreen(mouse->xy);
		which = whichcorner(or, p);
		if(which != owhich && which != 4 && (owhich|~which) & 1){
			owhich = which;
			riosetcursor(corners[which]);
		}
		r = whichrect(or, p, owhich);
		if(!eqrect(r, or) && goodrect(r)){
			if(live)
				pending = 1;
			else
				drawborder(r, sizecol);
			or = r;
		}
		if(mouse->buttons != but)
			break;
		/*
		 * the next size once the screen has waited for the last:
		 * until the program flushed, or Liveheld ms at most
		 */
		if(live && pending && held == 0 && mondiffers(w, or)){
			/* over to a monitor of another dpi: its fonts once, when let go */
			live = 0;
			pending = 0;
			drawborder(or, sizecol);
		}
		if(live && pending && held == 0 && nsec()/1000000-last >= Liveevery){
			t0 = nsec();
			/*
			 * the screen held while the window takes its new
			 * image and its program draws: the frame, the
			 * picture and the shadow come together
			 */
			comphold(1);
			i = liveimage(w, or);
			if(i != nil){
				flushimage(display, 1);
				if(w->mouseopen && w->drawsown)
					compholdfor(i);
				wsendctlmesg(w, Reshaped, or, i);
				held = nsec()/1000000;
			}else
				comphold(0);
			/* paced by riva's own work, not the wait */
			if(!paced(&pace, t0))
				live = 0;
			last = nsec()/1000000;
			pending = 0;
			if(!live)
				drawborder(or, sizecol);
		}
		/* what was drawn shown; the next mouse event, or time for the size waiting */
		flushimage(display, 1);
		alts[0].c = mousectl->c;
		alts[0].v = &mousectl->Mouse;
		alts[0].op = CHANRCV;
		alts[1].op = CHANEND;
		ms = 0;
		if(held != 0)
			ms = Liveheld - (nsec()/1000000-held);
		else if(live && pending)
			ms = Liveevery;
		if(ms != 0){
			if(ms < 1)
				ms = 1;
			tm = timerstart(ms);
			alts[1].c = tm->c;
			alts[1].v = nil;
			alts[1].op = CHANRCV;
			alts[2].op = CHANEND;
		}
		if(alt(alts) == 0){
			/* the latest with the same buttons: a button let go is never passed over */
			Mouse m;
			while(mouse->buttons == but && nbrecv(mousectl->c, &m) > 0)
				mousectl->Mouse = m;
			/* a timer that has not gone off is still the timer process's */
			if(tm != nil)
				timercancel(tm);
		}else
			timerstop(tm);
		tm = nil;
		/*
		 * let go, and shown: a hold let go in the same flush as the
		 * next one is taken would never be put up
		 */
		if(held != 0 && nsec()/1000000-held >= Liveheld){
			comphold(0);
			flushimage(display, 1);
			held = 0;
		}
	}
	if(held != 0)
		comphold(0);
	drawborder(or, nil);
	flushimage(display, 1);
	if(live && !pending && mouse->buttons == 0 && goodrect(or)){
		/* the window has its size already */
		flushimage(display, 1);
		return nil;
	}
	if(!goodrect(or))
		riosetcursor(nil);
	if(mouse->buttons!=0 || !goodrect(or) || eqrect(or, w->screenr)
	|| abs(p.x-startp.x)+abs(p.y-startp.y) <= 1){
		flushimage(display, 1);
		while(mouse->buttons)
			readmouse(mousectl);
		return nil;
	}
	/*
	 * the last size held as the others, until the program flushes
	 * (a second at most); it gets it as the button goes up.  After
	 * an outline too: the old picture and the back colour, never an
	 * image not yet drawn
	 */
	comphold(1);
	i = liveimage(w, or);
	flushimage(display, 1);
	if(i != nil && w->mouseopen && w->drawsown)
		compholdfor(i);
	else
		comphold(0);
	return i;
}

/* the desktop on the bar at p, -1 if none or the bar is not there */
static int
deskunder(Point p)
{
	setmon(monat(p));
	if(!barunder(p))
		return -1;
	return barmini(p);
}

/* the graph on the bar at p, -1 if none or the bar is not there */
static int
graphunder(Point p)
{
	setmon(monat(p));
	if(!barunder(p))
		return -1;
	return graphat(p);
}

/*
 * the window clicked with button 3; with d not nil, a click on a
 * desktop on the bar sets *d to it instead, and with g not nil, one
 * on a graph there *g
 */
static Window*
pointat(int wait, int *d, int *g)
{
	Window *w;
	int e, k;

	menuing = TRUE;
	riosetcursor(&sightcursor);
	while(mouse->buttons == 0){
		readmouse(mousectl);
		setmon(monat(mouse->xy));
		barpush(mouse);
	}
	w = nil;
	e = -1;
	k = -1;
	if(mouse->buttons == menubut){
		e = deskunder(mouse->xy);
		/* the bar may be down over a fullscreen window: not that */
		if(e < 0 && !barunder(mouse->xy))
			w = wpointto(mouse->xy);
		if(d == nil)
			e = -1;
		if(g != nil)
			k = graphunder(mouse->xy);
	}
	if(wait){
		while(mouse->buttons){
			if(mouse->buttons!=menubut && (w!=nil || e>=0 || k>=0)){	/* cancel */
				riosetcursor(nil);
				w = nil;
				e = -1;
				k = -1;
			}
			readmouse(mousectl);
		}
		if(w != nil && wpointto(mouse->xy) != w)
			w = nil;
		if(e >= 0 && deskunder(mouse->xy) != e)
			e = -1;
		if(k >= 0 && graphunder(mouse->xy) != k)
			k = -1;
	}
	riosetcursor(nil);
	menuing = FALSE;
	if(d != nil)
		*d = e;
	if(g != nil)
		*g = k;
	return w;
}

Window*
pointto(int wait)
{
	return pointat(wait, nil, nil);
}

/*
 * Delete: the window clicked goes.  A desktop clicked on the bar
 * goes as wsys/ctl's delete does, its windows to its neighbour's,
 * unless it is the last; a fullscreen space's window goes as the
 * window would.  A graph clicked there is dropped
 */
void
delete(void)
{
	Window *w;
	int d, g, i, n;

	w = pointat(TRUE, &d, &g);
	if(g >= 0){
		graphdrop(g);
		barchanged();
		return;
	}
	if(d >= 0 && deskfrom[d] != 0)
		w = spacewin(d);
	else if(d >= 0){
		n = 0;
		for(i=0; i<ndesk; i++)
			if(deskfrom[i] == 0)
				n++;
		if(n > 1)
			deskdelete(d);
	}
	if(w!=nil)
		wsendctlmesg(w, Deleted, ZR, nil);
}

/*
 * Exit asks first, as mothra does: the cursor turns to its confirm
 * cursor, and
 * only a click of button 3 alone exits; another button, or a key,
 * Escape among them, leaves riva running.  The click that answers
 * goes nowhere else.
 */
void
confirmexit(void)
{
	if(confirmclick(3))
		send(exitchan, nil);
}

/*
 * the confirm cursor until a click: 1 if it was of button but
 * alone, 0 for another button or a key
 */
int
confirmclick(int but)
{
	Channel *k;
	char *s;
	int ok, obut;
	Alt alts[3];

	obut = menubut;
	menubut = 1<<(but-1);
	menuing = TRUE;
	riosetcursor(but == 1? &confirm1cursor : &confirmcursor);
	k = chancreate(sizeof(char*), 16);
	kbdgrab = k;
	while(mouse->buttons)
		readmouse(mousectl);
	alts[0].c = mousectl->c;
	alts[0].v = &mousectl->Mouse;
	alts[0].op = CHANRCV;
	alts[1].c = k;
	alts[1].v = &s;
	alts[1].op = CHANRCV;
	alts[2].op = CHANEND;
	ok = 0;
	for(;;){
		if(alt(alts) == 0){
			if(mouse->buttons == 0)
				continue;
			ok = mouse->buttons == menubut;
			while(mouse->buttons){
				if(mouse->buttons != menubut)
					ok = 0;
				readmouse(mousectl);
			}
			break;
		}
		/* a key down, not one let go */
		if(*s == 'c' || *s == 'k' && s[1] != 0){
			free(s);
			break;
		}
		free(s);
	}
	kbdgrab = nil;
	while(nbrecv(k, &s) > 0)
		free(s);
	chanfree(k);
	riosetcursor(nil);
	menuing = FALSE;
	menubut = obut;
	return ok;
}

/*
 * what a click at p means to Resize of w, or New if w is nil:
 * another window's size, the largest free space around p, the
 * desktop's on desktop
 * *d on the bar (w's own monitor's only), or fullscreen for a
 * fullscreen space or the bar's +; *r the size
 */
static int
sizeat(Window *w, Point p, Rectangle *r, int *d)
{
	Window *v;
	int e;

	/* curmon is p's after it */
	e = deskunder(p);
	if(e >= 0){
		if(w != nil && curmonn() != w->mon)
			return Pnone;
		*d = e;
		*r = deskr;
		if(w != nil && w->fullscreen && w->desk == e)
			return Prestore;
		return deskfrom[e] != 0? Pspace : Pdesk;
	}
	if(barplus(p)){
		*r = deskr;
		return w == nil || curmonn() == w->mon? Pplus : Pnone;
	}
	if(barunder(p))
		return Pnone;
	v = wpointto(p);
	if(w != nil && v == w)
		return w->fullscreen? Prestore : Pnone;
	if(w == nil && v != nil && v->fullscreen){
		*r = deskr;
		return Pspace;
	}
	if(v != nil){
		*r = cascade(v->screenr);
		return Pwin;
	}
	*r = spaced(freearea(w, p), w);
	/* a gap too narrow for a window */
	return goodrect(*r)? Pback : Pnone;
}

/*
 * r moved on as the window command's windows are, 16 down and right,
 * or back where that would leave the desktop
 */
static Rectangle
cascade(Rectangle r)
{
	Point d;

	d = Pt(16, 16);
	if(r.max.x+d.x > deskr.max.x)
		d.x = r.min.x-d.x >= deskr.min.x? -d.x : 0;
	if(r.max.y+d.y > deskr.max.y)
		d.y = r.min.y-d.y >= deskr.min.y? -d.y : 0;
	return rectaddpt(r, d);
}

/*
 * the largest rectangle of the desktop shown around p that no window
 * but w lies over: of those bounded by the desktop's and the windows'
 * edges, the one of most area
 */
static Rectangle
freearea(Window *w, Point p)
{
	static Rectangle o[Maxwin];	/* not on the stack: too big */
	static int xs[2*Maxwin+2];
	Rectangle best, r;
	int i, j, k, n, nx, y0, y1;
	vlong a, besta;
	Window *v;

	n = 0;
	for(i=0; i<nwindow && n<Maxwin; i++){
		v = window[i];
		if(v == w || v->deleted || !onmon(v) || v->desk != curdesk || Dx(v->screenr) <= 0)
			continue;
		if(rectXrect(v->screenr, deskr))
			o[n++] = v->screenr;
	}
	nx = 0;
	xs[nx++] = deskr.min.x;
	xs[nx++] = deskr.max.x;
	for(i=0; i<n; i++){
		xs[nx++] = o[i].min.x;
		xs[nx++] = o[i].max.x;
	}
	best = deskr;
	besta = -1;
	for(i=0; i<nx; i++)
		for(j=0; j<nx; j++){
			r.min.x = max(xs[i], deskr.min.x);
			r.max.x = min(xs[j], deskr.max.x);
			if(r.min.x > p.x || r.max.x <= p.x)
				continue;
			y0 = deskr.min.y;
			y1 = deskr.max.y;
			for(k=0; k<n; k++){
				if(o[k].max.x <= r.min.x || o[k].min.x >= r.max.x)
					continue;
				if(o[k].max.y <= p.y)
					y0 = max(y0, o[k].max.y);
				else if(o[k].min.y > p.y)
					y1 = min(y1, o[k].min.y);
				else
					break;
			}
			if(k < n)
				continue;
			r.min.y = y0;
			r.max.y = y1;
			a = (vlong)Dx(r)*Dy(r);
			if(a > besta){
				besta = a;
				best = r;
			}
		}
	return best;
}

enum { Maxgap = 64 };	/* a space wider is not a spacing kept */

/* the gap most often seen, the narrower of a tie; -1 if none */
static int
commongap(int *n)
{
	int g, best;

	best = -1;
	for(g=0; g<=Maxgap; g++)
		if(n[g] > (best < 0? 0 : n[best]))
			best = g;
	return best;
}

/*
 * r, free, kept as far from the windows round it and from the
 * desktop's edges as the windows of the desktop keep from each other
 * and from those edges, most often, 0 if they touch; where only one
 * of the two is seen it does for both.  r as it is if neither is or
 * there is too little room
 */
static Rectangle
spaced(Rectangle r, Window *w)
{
	static int between[Maxgap+1], edge[Maxgap+1];
	Rectangle a, b, s;
	Window *u, *v;
	int i, j, g, e;

	memset(between, 0, sizeof between);
	memset(edge, 0, sizeof edge);
	for(i=0; i<nwindow; i++){
		u = window[i];
		if(u == w || u->deleted || !onmon(u) || u->desk != curdesk || Dx(u->screenr) <= 0)
			continue;
		a = u->screenr;
		/* from the desktop's edges */
		g = a.min.x - deskr.min.x; if(g >= 0 && g <= Maxgap) edge[g]++;
		g = deskr.max.x - a.max.x; if(g >= 0 && g <= Maxgap) edge[g]++;
		g = a.min.y - deskr.min.y; if(g >= 0 && g <= Maxgap) edge[g]++;
		g = deskr.max.y - a.max.y; if(g >= 0 && g <= Maxgap) edge[g]++;
		/* from the window facing it, beside or below */
		for(j=0; j<nwindow; j++){
			v = window[j];
			if(v == u || v == w || v->deleted || !onmon(v) || v->desk != curdesk || Dx(v->screenr) <= 0)
				continue;
			b = v->screenr;
			if(a.min.y < b.max.y && b.min.y < a.max.y){
				g = b.min.x - a.max.x;
				if(g >= 0 && g <= Maxgap)
					between[g]++;
			}
			if(a.min.x < b.max.x && b.min.x < a.max.x){
				g = b.min.y - a.max.y;
				if(g >= 0 && g <= Maxgap)
					between[g]++;
			}
		}
	}
	g = commongap(between);
	e = commongap(edge);
	if(g < 0)
		g = e;
	if(e < 0)
		e = g;
	if(g < 0)
		return r;
	s = r;
	s.min.x += r.min.x == deskr.min.x? e : g;
	s.max.x -= r.max.x == deskr.max.x? e : g;
	s.min.y += r.min.y == deskr.min.y? e : g;
	s.max.y -= r.max.y == deskr.max.y? e : g;
	return goodrect(s)? s : r;
}

/* w sized by a click at p, as sizeat says */
static void
sizeto(Window *w, Point p)
{
	Rectangle r;
	Image *i;
	int d, k, sp;

	k = sizeat(w, p, &r, &d);
	if(k == Pnone)
		return;
	if(k == Pspace || k == Pplus){
		if(!w->fullscreen)
			wfullscreen(w);
		return;
	}
	if(k == Prestore){
		setmon(w->mon);
		if(w->desk != curdesk)
			spaceleave(w->desk);
		else
			wfullscreen(w);
		return;
	}
	if(w->fullscreen){
		/* its space goes: the desktops after it move down one */
		sp = w->desk;
		fullresize(w);
		if(k == Pdesk && d > sp)
			d--;
	}
	i = allocwindow(wscreen, r, Refbackup, DNofill);
	if(i == nil)
		return;
	wcurrent(w);
	wsendctlmesg(w, Reshaped, i->r, i);
	if(k == Pdesk && d != w->desk){
		waitdrawn(w, i);
		deskmove(w, d);
	}
}

/*
 * New: a window swept, or sized by a click as Resize's (a click
 * on a window being only its size), with a shell
 */
static void
newwin(void)
{
	Window *w;
	Image *i;
	Rectangle r;
	int d, k;

	i = sweep(nil, nil);
	k = Pnone;
	if(i == nil && sweepclick){
		k = sizeat(nil, sweepat, &r, &d);
		if(k == Pnone || k == Prestore)
			return;
		i = allocwindow(wscreen, r, Refbackup, DNofill);
	}
	w = new(i, FALSE, scrolling, 0, nil, "/bin/rc", nil);
	if(w == nil)
		return;
	if(k == Pspace || k == Pplus)
		wfullscreen(w);
	else if(k == Pdesk && d != w->desk){
		waitdrawn(w, i);
		deskmove(w, d);
	}
}

/*
 * Resize: the window clicked, then its new size swept, or clicked:
 * on another window, its size; on the backdrop, the free space; on
 * a desktop on the bar, that and on that desktop; on a fullscreen
 * space or the bar's +, fullscreen; on itself fullscreen, back.
 * A click on a fullscreen space on the bar picks its window
 */
void
resize(void)
{
	Window *w;
	Image *i;
	int d;

	w = pointat(TRUE, &d, nil);
	if(d >= 0)
		w = spacewin(d);
	if(w == nil)
		return;
	incref(w);
	i = sweep(w, nil);
	if(i == nil && sweepclick)
		sizeto(w, sweepat);
	else if(i!=nil){
		if(w->fullscreen){
			fullresize(w);
			/* its desktop's windows came back over it */
			topwindow(i);
			bartop();
		}
		wcurrent(w);
		wsendctlmesg(w, Reshaped, i->r, i);
	}
	wclose(w);
}

/*
 * desktop or space d on the bar dragged along it with the button
 * held: it takes the place it is let go at
 */
static void
deskdrag(int d)
{
	Rectangle r;
	Point p;
	int t;

	r = minir[d];
	p = mouse->xy;
	while(mouse->buttons){
		drawborder(rectaddpt(r, Pt(mouse->xy.x-p.x, 0)), sizecol);
		readmouse(mousectl);
	}
	drawborder(ZR, nil);
	if(!barunder(mouse->xy))
		return;
	for(t=0; t<ndesk-1; t++)
		if(mouse->xy.x < (minir[t].max.x+minir[t+1].min.x)/2)
			break;
	deskorder(d, t);
	flushimage(display, 1);
}

/*
 * w out of fullscreen for a move begun at p: at the size and place it
 * had before, or held where p has it if that place is not under p
 */
static void
fullheld(Window *w, Point p)
{
	Rectangle r, s;

	r = w->normr;
	s = w->screenr;
	if(!ptinrect(p, r) && Dx(s) > 0 && Dy(s) > 0){
		r = rectaddpt(r, subpt(p, r.min));
		r = rectsubpt(r, Pt((p.x-s.min.x)*Dx(r)/Dx(s), (p.y-s.min.y)*Dy(r)/Dy(s)));
		w->normr = rectonscreen(r);
	}
	fullquit(w);
}

void
move(void)
{
	Window *w;
	Image *i;
	int d;

	w = pointat(FALSE, &d, nil);
	if(d >= 0){
		deskdrag(d);
		return;
	}
	if(w == nil)
		return;
	incref(w);
	if(w->fullscreen)
		fullheld(w, mouse->xy);
	i = drag(w);
	if(i!=nil){
		wcurrent(w);
		wsendctlmesg(w, Reshaped, i->r, i);
	}
	wclose(w);
}

int
ishidden(Window *w)
{
	int j;

	for(j=0; j<nhidden; j++)
		if(hidden[j] == w)
			return 1;
	return 0;
}

/*
 * the kernel prints to the screen, over the windows, unless
 * someone reads /dev/kprint: a hidden window does, with its own
 * cat, labelled kprint; the tiles on the bar has a dot while it has
 * news.  riva holds the file only until the cat has it.
 */
void
kprintinit(void)
{
	static char cmd[32];
	static char *argv[] = { "rc", "-c", cmd, nil };
	Rectangle r;
	Image *i;
	int fd;

	fd = open("#c/kprint", OREAD);
	if(fd < 0){
		fprint(2, "riva: kernel prints stay on the screen: %r\n");
		return;
	}
	snprint(cmd, sizeof cmd, "exec cat <[0=%d]", fd);
	r = deskr;
	r.min.x = r.max.x - Dx(r)/2;
	r.min.y = r.max.y - Dy(r)/3;
	i = allocimage(display, r, screen->chan, 0, DNofill);
	wkprint = new(i, TRUE, TRUE, 0, nil, "/bin/rc", argv);
	close(fd);
	if(wkprint != nil){
		free(wkprint->label);
		wkprint->label = estrdup("kprint");
	}
}

/* the kprint window's cat let go: the kernel prints to the screen */
void
kprintstop(void)
{
	if(wkprint != nil && wkprint->notefd >= 0)
		write(wkprint->notefd, "hangup", 6);
}

int
whide(Window *w)
{
	Image *i;
	int j;

	for(j=0; j<nhidden; j++)
		if(hidden[j] == w)	/* already hidden */
			return -1;
	if(nhidden >= nelem(hidden))
		return 0;
	incref(w);
	wuncurrent(w);
	if(w->fullscreen && w->i != nil && Dx(w->screenr) > 0 && Dx(w->screenr) == Dx(w->i->r)
	&& Dy(w->screenr) == Dy(w->i->r)){
		/*
		 * a fullscreen window, as a game or a video, goes off the
		 * screen as it is, and comes back so: its program, not told,
		 * draws on and has nothing to draw again
		 */
		w->parked = 1;
		w->parkr = w->screenr;
		hidden[nhidden++] = w;
		wsendctlmesg(w, Parked, ZR, nil);
		wclose(w);
		return 1;
	}
	i = allocimage(display, w->screenr, w->i->chan, 0, DNofill);
	if(i!=nil){
		/* its picture kept while away */
		draw(i, i->r, w->i, nil, w->i->r.min);
		hidden[nhidden++] = w;
		wsendctlmesg(w, Reshaped, ZR, i);
	}
	wclose(w);
	return i!=0;
}

/*
 * w hidden at r, as a window of a desktop not shown is: its program
 * draws there off the screen
 */
int
whideat(Window *w, Rectangle r)
{
	Image *i;
	int j;

	for(j=0; j<nhidden; j++)
		if(hidden[j] == w)
			break;
	if(j == nhidden && nhidden >= nelem(hidden))
		return 0;
	i = allocimage(display, r, w->i->chan, 0, DNofill);
	if(i == nil)
		return 0;
	draw(i, i->r, w->i, nil, w->i->r.min);
	if(j == nhidden)
		hidden[nhidden++] = w;
	incref(w);
	wuncurrent(w);
	wsendctlmesg(w, Reshaped, ZR, i);
	wclose(w);
	return 1;
}

int
wunhide(Window *w)
{
	return wback(w, 1);
}

/*
 * w back on the screen as it was hidden; made current only if cur,
 * so a desktop's windows come back without each being lit in turn
 */
int
wback(Window *w, int cur)
{
	return wbackat(w, cur, ZR);
}

/* w back as wback brings it, but at r if r is not empty */
int
wbackat(Window *w, int cur, Rectangle r)
{
	int j;
	Image *i;

	for(j=0; j<nhidden; j++)
		if(hidden[j] == w)
			break;
	if(j == nhidden)
		return -1;	/* not hidden */
	w->soloed = 0;
	w->mon = curmonn();
	w->desk = curdesk;
	incref(w);
	if(cur)
		wcurrent(w);
	if(Dx(r) <= 0)
		r = w->i->r;
	if(w->parked && eqrect(r, w->parkr)){
		/* back where it was, as it was */
		--nhidden;
		memmove(hidden+j, hidden+j+1, (nhidden-j)*sizeof(Window*));
		wsendctlmesg(w, Parked, w->parkr, nil);
		wclose(w);
		return 1;
	}
	i = allocwindow(wscreen, r, Refbackup, DNofill);
	if(i!=nil){
		/* back with the picture it had, before its program redraws */
		draw(i, i->r, w->i, nil, w->i->r.min);
		--nhidden;
		memmove(hidden+j, hidden+j+1, (nhidden-j)*sizeof(Window*));
		wsendctlmesg(w, Reshaped, r, i);
	}
	wclose(w);
	return i!=0;
}

void
hide(void)
{
	Window *w;

	w = pointto(TRUE);
	if(w == nil)
		return;
	incref(w);
	/* its space would stay, empty */
	if(w->fullscreen)
		fullquit(w);
	if(!w->deleted)
		whide(w);
	wclose(w);
}

void
unhide(int j)
{
	Window *w;

	if(j < Hidden)
		return;
	j -= Hidden;
	w = menuw[j];
	if(w == nil)
		return;
	if(j < nmenuhidden){
		wunhide(w);
		return;
	}
	/* uncover obscured window */
	for(j=0; j<nwindow; j++)
		if(window[j] == w){
			incref(w);
			wcurrent(w);
			wtopme(w);
			wsendctlmesg(w, Topped, ZR, nil);
			wclose(w);
			return;
		}
}

Window*
new(Image *i, int hideit, int scrollit, int pid, char *dir, char *cmd, char **argv)
{
	Window *w;
	Mousectl *mc;
	Channel *cm, *ck, *cctl, *cpid;
	void **arg;

	if(i == nil)
		return nil;
	if(hideit && nhidden >= nelem(hidden)){
		freeimage(i);
		return nil;
	}
	/* under Overview, if it is up */
	if(!hideit && overviewing)
		bartop();
	cm = chancreate(sizeof(Mouse), 0);
	ck = chancreate(sizeof(char*), 0);
	cctl = chancreate(sizeof(Wctlmesg), 4);
	cpid = chancreate(sizeof(int), 0);
	if(cm==nil || ck==nil || cctl==nil)
		error("new: channel alloc failed");
	mc = emalloc(sizeof(Mousectl));
	*mc = *mousectl;
	mc->image = i;
	mc->c = cm;
	w = wmk(i, mc, ck, cctl, scrollit);
	w->mon = monat(Pt((i->r.min.x+i->r.max.x)/2, (i->r.min.y+i->r.max.y)/2));
	w->desk = mon[w->mon].mcurdesk;
	if(mon[w->mon].mdeskfrom[w->desk] != 0){
		/* a fullscreen space takes no others: to its desktop, shown */
		setmon(w->mon);
		w->desk = deskfrom[curdesk]-1;
		if(!hideit)
			deskswitch(w->desk, 0);
	}
	free(mc);	/* wmk copies *mc */
	window = erealloc(window, ++nwindow*sizeof(Window*));
	window[nwindow-1] = w;
	if(hideit){
		hidden[nhidden++] = w;
		w->screenr = ZR;
	}
	threadcreate(winctl, w, STACK);
	if(!hideit)
		wcurrent(w);
	if(pid == 0){
		arg = emalloc(5*sizeof(void*));
		arg[0] = w;
		arg[1] = cpid;
		arg[2] = cmd;
		if(argv == nil)
			arg[3] = rcargv;
		else
			arg[3] = argv;
		arg[4] = dir;
		proccreate(winshell, arg, STACK);
		pid = recvul(cpid);
		free(arg);
	}
	if(pid == 0){
		/* window creation failed */
		wsendctlmesg(w, Deleted, ZR, nil);
		chanfree(cpid);
		return nil;
	}
	wsetpid(w, pid, 1);
	wsetname(w);
	if(dir){
		free(w->dir);
		w->dir = estrdup(dir);
	}
	chanfree(cpid);
	barchanged();
	overviewnote();
	return w;
}

static void
kbdproc(void *arg)
{
	Channel *c = arg;
	char buf[1024], *p, *e;
	int fd, cfd, kfd, n;

	threadsetname("kbdproc");

	if((fd = open("/dev/cons", OREAD)) < 0){
		chanprint(c, "%r");
		return;
	}
	if((cfd = open("/dev/consctl", OWRITE)) < 0){
		chanprint(c, "%r");
		return;
	}
	fprint(cfd, "rawon");

	if(sendp(c, nil) <= 0)
		return;

	if((kfd = open("/dev/kbd", OREAD)) >= 0){
		close(fd);

		/* only serve a kbd file per window when we got one */
		servekbd = 1;

		/* read kbd state */
		while((n = read(kfd, buf, sizeof(buf)-1)) > 0){
			e = buf+n;
			e[-1] = 0;
			e[0] = 0;
			for(p = buf; p < e; p += strlen(p)+1)
				chanprint(c, "%s", p);
		}
	} else {
		/* read single characters */
		p = buf;
		for(;;){
			Rune r;

			e = buf + sizeof(buf);
			if((n = read(fd, p, e-p)) <= 0)
				break;
			e = p + n;
			while(p < e && fullrune(p, e - p)){
				p += chartorune(&r, p);
				if(r)
					chanprint(c, "c%C", r);
			}
			n = e - p;
			memmove(buf, p, n);
			p = buf + n;
		}
	}
	send(exitchan, nil);
}

Channel*
initkbd(void)
{
	Channel *c;
	char *e;

	c = chancreate(sizeof(char*), 16);
	procrfork(kbdproc, c, STACK, RFCFDG);
	if(e = recvp(c)){
		chanfree(c);
		c = nil;
		werrstr("%s", e);
		free(e);
	}
	return c;
}
