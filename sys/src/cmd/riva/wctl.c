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
#include <ctype.h>

char	Ebadwr[]		= "bad rectangle in wctl request";
char	Ewalloc[]		= "window allocation failed in wctl request";

/* >= Top are disallowed if mouse button is pressed */
enum
{
	New,
	Resize,
	Move,
	Scroll,
	Noscroll,
	Set,
	Top,
	Bottom,
	Current,
	Hide,
	Unhide,
	Delete,
	Desktop,
	Fullscreen,
	Nofullscreen,
	Solo,
	Nosolo,
	Liveresize,
	Noliveresize,
	Icon,
	Panel,
	Nopanel,
};

static char *cmds[] = {
	[New]	= "new",
	[Resize]	= "resize",
	[Move]	= "move",
	[Scroll]	= "scroll",
	[Noscroll]	= "noscroll",
	[Set]		= "set",
	[Top]	= "top",
	[Bottom]	= "bottom",
	[Current]	= "current",
	[Hide]	= "hide",
	[Unhide]	= "unhide",
	[Delete]	= "delete",
	[Desktop]	= "desktop",
	[Fullscreen]	= "fullscreen",
	[Nofullscreen]	= "nofullscreen",
	[Solo]	= "solo",
	[Nosolo]	= "nosolo",
	[Liveresize]	= "liveresize",
	[Noliveresize]	= "noliveresize",
	[Icon]	= "icon",
	[Panel]	= "panel",
	[Nopanel]	= "nopanel",
	nil
};

enum
{
	Cd,
	Deltax,
	Deltay,
	Hidden,
	Id,
	Maxx,
	Maxy,
	Minx,
	Miny,
	PID,
	R,
	Scrolling,
	Noscrolling,
	Desk,
};

static int	newdesk;	/* new's -desktop, 0 for none */

static char *params[] = {
	[Cd]	 			= "-cd",
	[Deltax]			= "-dx",
	[Deltay]			= "-dy",
	[Hidden]			= "-hide",
	[Id]				= "-id",
	[Maxx]			= "-maxx",
	[Maxy]			= "-maxy",
	[Minx]			= "-minx",
	[Miny]			= "-miny",
	[PID]				= "-pid",
	[R]				= "-r",
	[Scrolling]			= "-scroll",
	[Noscrolling]		= "-noscroll",
	[Desk]			= "-desktop",
	nil
};

/*
 * Check that newly created window will be of manageable size
 */
int
goodrect(Rectangle r)
{
	Rectangle d;

	if(badrect(r) || !eqrect(canonrect(r), r))
		return 0;
	/* reasonable sizes only please */
	if(Dx(r) > BIG*Dx(screen->r))
		return 0;
	if(Dy(r) > BIG*Dy(screen->r))
		return 0;
	/*
	 * the height has to be big enough to fit one line of text.
	 * that includes the border on each side with an extra pixel
	 * so that the text is still drawn
	 */
	if(Dx(r) < 100 || Dy(r) < 2*(Borderwidth+1)+font->height)
		return 0;
	/* window must be on screen, below the status bar of the monitor it is on */
	d = mon[monat(Pt((r.min.x+r.max.x)/2, (r.min.y+r.max.y)/2))].mdeskr;
	if(!rectXrect(d, r))
		return 0;
	/* must have some screen and border visible so we can move it out of the way */
	if(rectinrect(d, insetrect(r, Borderwidth)))
		return 0;
	return 1;
}

static
int
word(char **sp, char *tab[])
{
	char *s, *t;
	int i;

	s = *sp;
	while(isspace(*s))
		s++;
	t = s;
	while(*s!='\0' && !isspace(*s))
		s++;
	for(i=0; tab[i]!=nil; i++)
		if(strncmp(tab[i], t, strlen(tab[i])) == 0){
			*sp = s;
			return i;
	}
	return -1;
}

int
set(int sign, int neg, int abs, int pos)
{
	if(sign < 0)
		return neg;
	if(sign > 0)
		return pos;
	return abs;
}

Rectangle
newrect(void)
{
	static int i = 0;
	int minx, miny, dx, dy;

	dx = min(600, Dx(deskr) - 2*Borderwidth);
	dy = min(400, Dy(deskr) - 2*Borderwidth);
	minx = 32 + 16*i;
	miny = barheight + 32 + 16*i;
	i++;
	i %= 10;

	return Rect(minx, miny, minx+dx, miny+dy);
}

void
shift(int *minp, int *maxp, int min, int max)
{
	if(*maxp > max){
		*minp += max-*maxp;
		*maxp = max;
	}
	if(*minp < min){
		*maxp += min-*minp;
		if(*maxp > max)
			*maxp = max;
		*minp = min;
	}
}

Rectangle
rectonscreen(Rectangle r)
{
	Rectangle d;

	/* on the monitor its middle is on, below its bar */
	d = mon[monat(Pt((r.min.x+r.max.x)/2, (r.min.y+r.max.y)/2))].mdeskr;
	shift(&r.min.x, &r.max.x, d.min.x, d.max.x);
	shift(&r.min.y, &r.max.y, d.min.y, d.max.y);
	return r;
}

/* permit square brackets, in the manner of %R */
int
riostrtol(char *s, char **t)
{
	int n;

	while(*s!='\0' && (*s==' ' || *s=='\t' || *s=='['))
		s++;
	if(*s == '[')
		s++;
	n = strtol(s, t, 10);
	if(*t != s)
		while((*t)[0] == ']')
			(*t)++;
	return n;
}


int
parsewctl(char **argp, Rectangle r, Rectangle *rp, int *pidp, int *idp, int *hiddenp, int *scrollingp, char **cdp, char *s, char *err)
{
	int cmd, n, nt, param, xy, sign;
	char *f[2], *t;

	*pidp = 0;
	*hiddenp = 0;
	*scrollingp = scrolling;
	*cdp = nil;
	newdesk = 0;
	cmd = word(&s, cmds);
	if(cmd < 0){
		strcpy(err, "unrecognized wctl command");
		return -1;
	}
	if(cmd == New)
		r = newrect();

	strcpy(err, "missing or bad wctl parameter");
	while((param = word(&s, params)) >= 0){
		switch(param){	/* special cases */
		case Hidden:
			*hiddenp = 1;
			continue;
		case Scrolling:
			*scrollingp = 1;
			continue;
		case Noscrolling:
			*scrollingp = 0;
			continue;
		case R:
			r.min.x = riostrtol(s, &t);
			if(t == s)
				return -1;
			s = t;
			r.min.y = riostrtol(s, &t);
			if(t == s)
				return -1;
			s = t;
			r.max.x = riostrtol(s, &t);
			if(t == s)
				return -1;
			s = t;
			r.max.y = riostrtol(s, &t);
			if(t == s)
				return -1;
			s = t;
			continue;
		}
		while(isspace(*s))
			s++;
		if(param == Cd){
			*cdp = s;
			if((nt = gettokens(*cdp, f, nelem(f), " \t\r\n\v\f")) < 1)
				return -1;
			n = strlen(*cdp);
			if((*cdp)[0] == '\'' && (*cdp)[n-1] == '\'')
				((*cdp)++)[n-1] = '\0'; /* drop quotes */
			s += n+(nt-1);
			continue;
		}
		sign = 0;
		if(*s == '-'){
			sign = -1;
			s++;
		}else if(*s == '+'){
			sign = +1;
			s++;
		}
		if(!isdigit(*s))
			return -1;
		xy = riostrtol(s, &s);
		switch(param){
		case -1:
			strcpy(err, "unrecognized wctl parameter");
			return -1;
		case Minx:
			r.min.x = set(sign, r.min.x-xy, xy, r.min.x+xy);
			break;
		case Miny:
			r.min.y = set(sign, r.min.y-xy, xy, r.min.y+xy);
			break;
		case Maxx:
			r.max.x = set(sign, r.max.x-xy, xy, r.max.x+xy);
			break;
		case Maxy:
			r.max.y = set(sign, r.max.y-xy, xy, r.max.y+xy);
			break;
		case Desk:
			if(sign != 0 || xy < 1 || xy > Maxdesk){
				strcpy(err, "no such desktop");
				return -1;
			}
			newdesk = xy;
			break;
		case Deltax:
			r.max.x = set(sign, r.max.x-xy, r.min.x+xy, r.max.x+xy);
			break;
		case Deltay:
			r.max.y = set(sign, r.max.y-xy, r.min.y+xy, r.max.y+xy);
			break;
		case Id:
			if(idp != nil)
				*idp = xy;
			break;
		case PID:
			if(pidp != nil)
				*pidp = xy;
			break;
		}
	}

	*rp = rectonscreen(rectaddpt(r, screen->r.min));

	while(isspace(*s))
		s++;
	if(cmd!=New && cmd!=Desktop && cmd!=Icon && *s!='\0'){
		strcpy(err, "extraneous text in wctl message");
		return -1;
	}

	if(argp)
		*argp = s;

	return cmd;
}

int
wctlnew(Rectangle rect, char *arg, int pid, int hideit, int scrollit, char *dir, char *err)
{
	char **argv, *e;
	Image *i;
	Window *w;

	if(!goodrect(rect)){
		strcpy(err, Ebadwr);
		return -1;
	}
	argv = emalloc(4*sizeof(char*));
	argv[0] = "rc";
	argv[1] = "-c";
	while(isspace(*arg))
		arg++;
	if(*arg == '\0'){
		argv[1] = "-i";
		argv[2] = nil;
	}else{
		argv[2] = arg;
		argv[3] = nil;
	}
	if(hideit)
		i = allocimage(display, rect, screen->chan, 0, DNofill);
	else
		i = allocwindow(wscreen, rect, Refbackup, DNofill);
	if(i == nil){
		strcpy(err, Ewalloc);
		return -1;
	}

	w = new(i, hideit, scrollit, pid, dir, "/bin/rc", argv);
	free(argv);	/* when new() returns, argv and args have been copied */
	if(w != nil && newdesk > 0){
		/* on desktop n, made if need be, staying where we are */
		while(ndesk < newdesk && ndesk < Maxdesk)
			ndesk++;
		if((e = deskmove(w, newdesk-1)) != nil){
			strcpy(err, e);
			return -1;
		}
	}
	return 1;
}

int
wctlcmd(Window *w, Rectangle r, int cmd, char *err)
{
	Image *i;

	switch(cmd){
	case Move:
		r = Rect(r.min.x, r.min.y, r.min.x+Dx(w->screenr), r.min.y+Dy(w->screenr));
		if(Dx(w->screenr) > 0)
			r = monsize(w, r);
		r = rectonscreen(r);
		/* fall through */
	case Resize:
		if(w->fullscreen)
			fullout(w);
		w->fullscreen = 0;
		if(!goodrect(r)){
			strcpy(err, Ebadwr);
			return -1;
		}
		if(Dx(w->screenr) > 0){
			if(eqrect(r, w->screenr))
				return 1;
			if(w != input){
				strcpy(err, "window not current");
				return -1;
			}
			/*
			 * the old picture till the program draws its new
			 * size, held as at the end of a resize by hand
			 */
			comphold(1);
			i = liveimage(w, r);
			flushimage(display, 1);
			if(i != nil && w->mouseopen && w->drawsown)
				compholdfor(i);
			else
				comphold(0);
		} else { /* hidden */
			if(eqrect(r, w->i->r))
				return 1;
			wuncurrent(w);
			i = allocimage(display, r, w->i->chan, 0, DNofill);
			r = ZR;
		}
		if(i == nil){
			strcpy(err, Ewalloc);
			return -1;
		}
		wsendctlmesg(w, Reshaped, r, i);
		return 1;
	case Scroll:
		w->scrolling = 1;
		wshow(w, w->nr);
		wsendctlmesg(w, Wakeup, ZR, nil);
		return 1;
	case Noscroll:
		w->scrolling = 0;
		wsendctlmesg(w, Wakeup, ZR, nil);
		return 1;
	case Top:
		wtopme(w);
		return 1;
	case Bottom:
		wbottomme(w);
		return 1;
	case Current:
		if(w->deskaway && !onmon(w))
			setmon(w->mon);
		if(w->deskaway && w->desk != curdesk){
			/* its desktop shown, with it current */
			deskcur[w->desk] = w;
			nbsendul(cmdc, Cdesk+w->desk);
			return 1;
		}
		if(Dx(w->screenr)<=0){
			strcpy(err, "window is hidden");
			return -1;
		}
		wcurrent(w);
		wtopme(w);
		wsendctlmesg(w, Topped, ZR, nil);
		return 1;
	case Hide:
		if(w->fullscreen && Dx(w->screenr) > 0)
			fullquit(w);
		switch(whide(w)){
		case -1:
			strcpy(err, "window already hidden");
			return -1;
		case 0:
			strcpy(err, "hide failed");
			return -1;
		default:
			break;
		}
		return 1;
	case Unhide:
		switch(wunhide(w)){
		case -1:
			strcpy(err, "window not hidden");
			return -1;
		case 0:
			strcpy(err, "hide failed");
			return -1;
		default:
			break;
		}
		return 1;
	case Delete:
		wsendctlmesg(w, Deleted, ZR, nil);
		return 1;
	case Fullscreen:
	case Nofullscreen:
		if(Dx(w->screenr)<=0){
			strcpy(err, "window is hidden");
			return -1;
		}
		if(w->fullscreen != (cmd == Fullscreen))
			wfullscreen(w);
		return 1;
	}

	strcpy(err, "invalid wctl message");
	return -1;
}

int
writewctl(Xfid *x, char *err)
{
	int cnt, cmd, id, hideit, scrollit, pid, n;
	char *arg, *dir;
	Rectangle r;
	Window *w;

	w = x->f->w;
	cnt = x->count;
	x->data[cnt] = '\0';
	id = 0;

	if(w == nil)
		r = ZR;
	else
		r = rectsubpt(w->screenr, screen->r.min);
	cmd = parsewctl(&arg, r, &r, &pid, &id, &hideit, &scrollit, &dir, x->data, err);
	if(cmd < 0)
		return -1;

	if(id != 0){
		w = wlookid(id);
		if(w == 0){
			strcpy(err, "no such window id");
			return -1;
		}
	}

	if(w == nil && cmd != New){
		strcpy(err, "command needs to be run within a window");
		return -1;
	}

	switch(cmd){
	case New:
		return wctlnew(r, arg, pid, hideit, scrollit, dir, err);
	case Desktop:
		/* this window to desktop n, counted from 1 */
		while(isspace(*arg))
			arg++;
		n = atoi(arg);
		if(!isdigit(*arg) || n < 1 || n > ndesk){
			strcpy(err, "no such desktop");
			return -1;
		}
		if((arg = deskmove(w, n-1)) != nil){
			strcpy(err, arg);
			return -1;
		}
		return 1;
	case Set:
		if(pid > 0)
			wsetpid(w, pid, 0);
		return 1;
	case Solo:
	case Nosolo:
		if((arg = desksolo(w, cmd == Solo)) != nil){
			strcpy(err, arg);
			return -1;
		}
		return 1;
	case Liveresize:
	case Noliveresize:
		/* a program that can't take every size as it comes: an outline */
		w->noliveresize = cmd == Noliveresize;
		return 1;
	case Icon:
		/* its face, an image(6) file; none without one */
		return wseticon(w, arg, err);
	case Panel:
	case Nopanel:
		/* a launcher's: it goes when another window is current */
		setpanel(w, cmd == Panel);
		return 1;
	}

	incref(w);
	id = wctlcmd(w, r, cmd, err);
	wclose(w);

	return id;
}

/* w's face from the image file named in arg, relative to its directory; none for no name */
int
wseticon(Window *w, char *arg, char *err)
{
	char *e, *p;
	Image *i;
	int fd;

	while(isspace(*arg))
		arg++;
	for(e=arg+strlen(arg); e>arg && isspace(e[-1]); e--)
		;
	*e = 0;
	i = nil;
	if(*arg){
		if(*arg == '/' || w->dir == nil)
			p = estrdup(arg);
		else
			p = smprint("%s/%s", w->dir, arg);
		fd = open(p, OREAD);
		free(p);
		if(fd < 0){
			rerrstr(err, ERRMAX);
			return -1;
		}
		i = readimage(display, fd, 0);
		close(fd);
		if(i == nil){
			strcpy(err, "bad icon image");
			return -1;
		}
	}
	freeimage(w->icon);
	w->icon = i;
	barchanged();
	overviewnote();
	return 1;
}
