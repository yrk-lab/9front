#include <u.h>
#include <libc.h>
#include <keyboard.h>
#include <plumb.h>

static int lightstep = 5, volstep = 3;
static int light, vol, actl;
static int muted, unmute[2];
static char *volname;

static void
aplumb(char *s)
{
	int f;

	if((f = plumbopen("send", OWRITE)) >= 0){
		plumbsendtext(f, "shortcuts", "audio", "/", s);
		close(f);
	}
}

/*
 * read the "mix" volume, or "master" if there is no mixer.
 * steps are done here: not every driver takes "+3" or "-3".
 */
static int
getvol(int v[2])
{
	char b[1024], *l, *e, *f[4];
	int n, nf;

	if((n = pread(vol, b, sizeof(b)-1, 0)) <= 0)
		return -1;
	b[n] = 0;
	volname = nil;
	for(l = b; l < b+n; l = e+1){
		if((e = strchr(l, '\n')) == nil)
			e = b+n;
		*e = 0;
		if((nf = tokenize(l, f, nelem(f))) < 2)
			continue;
		if(strcmp(f[0], "mix") == 0 || strcmp(f[0], "master") == 0 && volname == nil){
			volname = strcmp(f[0], "mix") == 0 ? "mix" : "master";
			v[0] = atoi(f[1]);
			v[1] = nf > 2 ? atoi(f[2]) : v[0];
		}
	}
	return volname != nil ? 0 : -1;
}

static void
setvol(int v[2])
{
	int i;

	for(i = 0; i < 2; i++){
		if(v[i] < 0)
			v[i] = 0;
		if(v[i] > 100)
			v[i] = 100;
	}
	fprint(vol, "%s %d %d", volname, v[0], v[1]);
}

/*
 * an item of riva's bar, volume or brightness, if there is one: it
 * makes the change and shows it, and keeps the level when muted
 */
static int
rivaitem(char *file, char *fmt, ...)
{
	va_list arg;
	int f, n;

	if((f = open(file, OWRITE)) < 0)
		return 0;
	va_start(arg, fmt);
	n = vfprint(f, fmt, arg);
	va_end(arg);
	close(f);
	return n > 0;
}

static void
stepvol(int d)
{
	int v[2];

	if(rivaitem("/dev/wsys/bar/volume/ctl", "%s %d", d < 0 ? "down" : "up", d < 0 ? -d : d))
		return;

	if(getvol(v) < 0)
		return;
	if(muted){
		v[0] = unmute[0];
		v[1] = unmute[1];
		muted = 0;
	}
	v[0] += d;
	v[1] += d;
	setvol(v);
}

static void
togglemute(void)
{
	int v[2];

	if(rivaitem("/dev/wsys/bar/volume/ctl", "toggle"))
		return;
	/* audio drivers with a mute switch of their own */
	if(fprint(actl, "master toggle") > 0)
		return;

	if(getvol(v) < 0)
		return;
	if(muted){
		muted = 0;
		setvol(unmute);
	}else{
		muted = 1;
		unmute[0] = v[0];
		unmute[1] = v[1];
		v[0] = v[1] = 0;
		setvol(v);
	}
}

/*
 * the panel's light by d percent: /dev/light, or where there is none
 * the display driver's brightness, which takes 1 to 100
 */
static void
steplight(int d)
{
	char b[1024], *p;
	int f, n;

	if(light >= 0){
		fprint(light, "lcd %+d", d);
		return;
	}
	if(rivaitem("/dev/wsys/bar/brightness/ctl", "%s %d", d < 0 ? "down" : "up", d < 0 ? -d : d))
		return;
	if((f = open("/dev/vgactl", ORDWR)) < 0 && (f = open("#v/vgactl", ORDWR)) < 0)
		return;
	if((n = pread(f, b, sizeof(b)-1, 0)) > 0){
		b[n] = 0;
		if((p = strstr(b, "\nbrightness ")) != nil){
			n = atoi(p+12) + d;
			if(n < 1)
				n = 1;
			if(n > 100)
				n = 100;
			fprint(f, "brightness %d", n);
		}
	}
	close(f);
}

/*
 * the power button: a clean end, once
 */
static void
poweroff(void)
{
	static int done;

	if(done)
		return;
	done = 1;
	switch(rfork(RFPROC|RFFDG|RFNOTEG|RFNOWAIT)){
	case 0:
		dup(open("/dev/null", OREAD), 0);
		dup(open("/dev/cons", OWRITE), 1);
		dup(1, 2);
		execl("/bin/rc", "rc", "/rc/bin/fshalt", nil);
		exits("exec");
	case -1:
		done = 0;
	}
}

static void
process(char *s)
{
	char b[128], *p;
	int n, o, skip;
	Rune r;

	o = 0;
	b[o++] = *s;

	for(p = s+1; *p != 0; p += n){
		if((n = chartorune(&r, p)) == 1 && r == Runeerror){
			/* bail out */
			n = strlen(p);
			memmove(b+o, p, n);
			o += n;
			p += n;
			break;
		}

		if(skip = (*s == 'c')){
			if(r == Kbrtdn)
				steplight(-lightstep);
			else if(r == Kbrtup)
				steplight(lightstep);
			else if(r == Kpower)
				poweroff();
			else if(r == Kmute)
				togglemute();
			else if(r == Ksbwd)
				aplumb("key <");
			else if(r == Ksfwd)
				aplumb("key >");
			else if(r == Kpause)
				aplumb("key p");
			else if(r == Kvoldn)
				stepvol(-volstep);
			else if(r == Kvolup)
				stepvol(volstep);
			else{
				skip = 0;
			}
		}

		if(!skip){
			memmove(b+o, p, n);
			o += n;
		}
	}

	/* all runes filtered out - ignore completely */
	if(o == 1 && p-s > 1)
		return;

	b[o++] = 0;
	if(write(1, b, o) != o)
		exits(nil);
}

static void
usage(void)
{
	fprint(2, "usage: [-l light_step] [-v vol_step] %s\n", argv0);
	exits("usage");
}

void
main(int argc, char **argv)
{
	char b[128];
	int i, j, n;

	ARGBEGIN{
	case 'l':
		lightstep = atoi(EARGF(usage()));
		break;
	case 'v':
		volstep = atoi(EARGF(usage()));
		break;
	default:
		usage();
	}ARGEND

	light = open("/dev/light", OWRITE);
	vol = open("/dev/volume", ORDWR);
	actl = open("/dev/audioctl", OWRITE);
	for(i = 0;;){
		if((n = read(0, b+i, sizeof(b)-i)) <= 0)
			break;
		n += i;
		for(j = 0; j < n; j++){
			if(b[j] == 0){
				process(b+i);
				i = j+1;
			}
		}
		memmove(b, b+i, j-i);
		i = j-i;
	}

	exits(nil);
}
