#include <u.h>
#include <libc.h>
#include <draw.h>
#include <event.h>

/*
 * A round face in the theme: today's pale blue-green tint over the
 * background as a flat disc with a hint of dome filling the window,
 * in a hairline ring lit at the top left; twelve dots, an hour hand in the tint's deep shade
 * and a minute hand lighter, each with a thin lit edge; a seconds
 * hand in the focus colour.  All drawn as antialiased coverage:
 * the face once per size and theme, the hands each minute, the
 * seconds hand each second.
 */

enum
{
	Tint	= 0xAAFFFF,
};

typedef struct Look Look;
struct Look
{
	int	dark;
	ulong	bg;		/* the window */
	ulong	ring[3];	/* the ring's gradient: top left, middle, bottom right */
	ulong	dome[2];	/* the face: centre, edge */
	ulong	face;		/* between the two */
	ulong	dot;
	ulong	lit;		/* the hands' edges */
	ulong	hour;
	ulong	min;
	ulong	cap;		/* the dot in the seconds hand's cap */
};

static Look	look;
static Rectangle	facer;	/* screen->r when face was made */
static uchar	*facebuf;	/* r8g8b8 for the face, as made */
static Image	*minimg;	/* the face with the hands, this minute */
static Image	*frame;		/* and the seconds hand: what is shown */
static Image	*bgcol;
static int	minof = -1;
static Image	*focus, *capcol;
static double	cx, cy, R;

/* a role's colour, from its 1×1 image */
static ulong
rolecol(int r)
{
	uchar b[4];

	if(display->theme[r] == nil || unloadimage(display->theme[r], Rect(0,0,1,1), b, 3) != 3)
		return 0;
	return b[2]<<16 | b[1]<<8 | b[0];
}

/* a of c over b, out of 255 */
static ulong
mix(ulong c, ulong b, int a)
{
	ulong r;
	int s;

	r = 0;
	for(s=16; s>=0; s-=8)
		r |= (((c>>s&0xFF)*a + (b>>s&0xFF)*(255-a) + 127)/255) << s;
	return r;
}

/* t from 0 to 1 along c0, c1 */
static ulong
lerp(ulong c0, ulong c1, double t)
{
	if(t < 0)
		t = 0;
	if(t > 1)
		t = 1;
	return mix(c1, c0, t*255 + 0.5);
}

static void
lookinit(void)
{
	ulong back, alt, tn0, tn1;
	int d0, d1;

	back = rolecol(DBack);
	alt = rolecol(DBackalt);
	look.dark = ((back>>16&0xFF) + (back>>8&0xFF) + (back&0xFF)) < 3*128;
	look.bg = mix(Tint, alt, look.dark? 0x18 : 0x30);
	look.ring[0] = rolecol(DOutlinehi);
	look.ring[1] = rolecol(DOutline);
	look.ring[2] = rolecol(DOutlinelo);
	d0 = look.dark? 0x48 : 0x18;
	d1 = look.dark? 0x2C : 0x50;
	tn0 = mix(Tint, back, d0);
	tn1 = mix(Tint, back, d1);
	look.dome[0] = tn0;
	look.dome[1] = tn1;
	look.face = mix(Tint, back, (d0+d1)/2);
	look.hour = look.dark? 0xD6F2F2 : 0x14474D;
	look.min = mix(look.hour, look.face, 0xB8);
	look.dot = mix(look.hour, look.face, 0xA0);
	look.lit = look.dark? 0xFFFFFF : rolecol(DOutlinehi);
	look.cap = tn0;
	freeimage(capcol);
	capcol = allocimage(display, Rect(0,0,1,1), RGB24, 1, look.cap<<8|0xFF);
	freeimage(bgcol);
	bgcol = allocimage(display, Rect(0,0,1,1), RGB24, 1, look.bg<<8|0xFF);
	focus = display->theme[DFocus];
}

/* coverage of a disc of radius r at distance d from its middle */
static double
disc(double d, double r)
{
	d = r - d + 0.5;
	if(d < 0)
		return 0;
	if(d > 1)
		return 1;
	return d;
}

/* the distance from (x, y) to the segment from (x0, y0) to (x1, y1) */
static double
segdist(double x, double y, double x0, double y0, double x1, double y1)
{
	double dx, dy, t;

	dx = x1-x0;
	dy = y1-y0;
	t = ((x-x0)*dx + (y-y0)*dy)/(dx*dx + dy*dy);
	if(t < 0)
		t = 0;
	if(t > 1)
		t = 1;
	dx = x - (x0+t*dx);
	dy = y - (y0+t*dy);
	return sqrt(dx*dx + dy*dy);
}

/* colour c over pixel p, a of it */
static void
over(uchar *p, ulong c, double a)
{
	int i, s;

	if(a <= 0)
		return;
	if(a > 1)
		a = 1;
	for(i=0, s=0; i<3; i++, s+=8)
		p[i] = p[i]*(1-a) + (c>>s&0xFF)*a + 0.5;
}

/* a hand at angle a (degrees from 12, clockwise) to length l, w wide, colour c */
static void
hand(uchar *buf, int w, int h, double a, double l, double hw, ulong c)
{
	double s, co, x0, y0, x1, y1, d;
	int x, y, xa, xb, ya, yb;

	s = sin(a*PI/180);
	co = cos(a*PI/180);
	x0 = cx - 0.08*R*s;
	y0 = cy + 0.08*R*co;
	x1 = cx + l*s;
	y1 = cy - l*co;
	xa = (x0 < x1? x0 : x1) - hw - 2;
	xb = (x0 > x1? x0 : x1) + hw + 2;
	ya = (y0 < y1? y0 : y1) - hw - 2;
	yb = (y0 > y1? y0 : y1) + hw + 2;
	if(xa < 0)
		xa = 0;
	if(ya < 0)
		ya = 0;
	if(xb > w)
		xb = w;
	if(yb > h)
		yb = h;
	for(y=ya; y<yb; y++)
		for(x=xa; x<xb; x++){
			d = segdist(x+0.5, y+0.5, x0, y0, x1, y1);
			over(buf+3*(y*w+x), c, disc(d, hw/2));
		}
}

/* the face for screen->r: window, the ring, the tinted disc, the dots */
static void
mkface(void)
{
	double s, lw, rd, gx0, gy0, gx, gy, gl, t, d, dx, dy, dcx, dcy, dr, px, py, a, q;
	ulong g;
	uchar *p;
	int w, h, x, y, i;

	w = Dx(screen->r);
	h = Dy(screen->r);
	free(facebuf);
	facebuf = malloc(3*w*h);
	if(facebuf == nil)
		sysfatal("malloc: %r");
	facer = screen->r;
	s = w < h? w : h;
	cx = w/2.0;
	cy = h/2.0;
	R = s/2 - (s*0.015 > 2? s*0.015 : 2);
	lw = s/400 > 1? s/400 : 1;
	rd = R - lw;	/* the disc's radius, its hairline ring over its edge */
	/* the ring's gradient across the disc's box, (.15, .1) to (.85, .9) */
	gx0 = cx - rd + 0.15*2*rd;
	gy0 = cy - rd + 0.1*2*rd;
	gx = 0.7*2*rd;
	gy = 0.8*2*rd;
	gl = gx*gx + gy*gy;
	/* the dome about (.5, .44) of the box, .58 of it out */
	dcx = cx;
	dcy = cy - rd + 0.44*2*rd;
	dr = 0.58*2*rd;
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			p = facebuf + 3*(y*w+x);
			px = x+0.5;
			py = y+0.5;
			for(i=0; i<3; i++)
				p[i] = look.bg>>(8*i);
			dx = px-cx;
			dy = py-cy;
			d = sqrt(dx*dx + dy*dy);
			if(d > R+1)
				continue;
			t =((px-gx0)*gx + (py-gy0)*gy)/gl;
			if(t < 0.55)
				g = lerp(look.ring[0], look.ring[1], t/0.55);
			else
				g = lerp(look.ring[1], look.ring[2], (t-0.55)/0.45);
			over(p, g, disc(d, R));
			t = sqrt((px-dcx)*(px-dcx) + (py-dcy)*(py-dcy))/dr;
			over(p, lerp(look.dome[0], look.dome[1], t), disc(d, rd));
		}
	/* the dots, the quarters bigger */
	for(i=0; i<12; i++){
		a = i*30*PI/180;
		px = cx + 0.84*R*sin(a);
		py = cy - 0.84*R*cos(a);
		q = i%3 == 0? (R*0.058 > 1.8? R*0.058 : 1.8) : (R*0.03 > 1.1? R*0.03 : 1.1);
		for(y=py-q-2; y<py+q+2; y++)
			for(x=px-q-2; x<px+q+2; x++){
				if(x < 0 || y < 0 || x >= w || y >= h)
					continue;
				d = sqrt((x+0.5-px)*(x+0.5-px) + (y+0.5-py)*(y+0.5-py));
				over(facebuf+3*(y*w+x), look.dot, disc(d, q));
			}
	}
	minof = -1;
}

/* the face with the hands for hour hr, minute mn */
static void
mkminute(int hr, int mn)
{
	uchar *buf;
	double hw, mw, ew, ha, ma;
	int w, h;

	w = Dx(facer);
	h = Dy(facer);
	buf = malloc(3*w*h);
	if(buf == nil)
		sysfatal("malloc: %r");
	memmove(buf, facebuf, 3*w*h);
	hw = R*0.075 > 1.5? R*0.075 : 1.5;
	mw = R*0.05 > 1.5? R*0.05 : 1.5;
	ew = R*0.012 > 0.75? R*0.012 : 0.75;
	ha = (hr%12 + mn/60.0)*30;
	ma = mn*6;
	hand(buf, w, h, ha, 0.5*R, hw+2*ew, look.lit);
	hand(buf, w, h, ha, 0.5*R, hw, look.hour);
	hand(buf, w, h, ma, 0.8*R, mw+2*ew, look.lit);
	hand(buf, w, h, ma, 0.8*R, mw, look.min);
	if(minimg == nil || !eqrect(minimg->r, Rect(0, 0, w, h))){
		freeimage(minimg);
		minimg = allocimage(display, Rect(0, 0, w, h), RGB24, 0, DNofill);
		freeimage(frame);
		frame = allocimage(display, Rect(0, 0, w, h), RGB24, 0, DNofill);
		if(minimg == nil || frame == nil)
			sysfatal("allocimage: %r");
	}
	loadimage(minimg, minimg->r, buf, 3*w*h);
	free(buf);
	minof = hr*60 + mn;
}

/* the seconds hand at sec over the minute's picture, a mask over its box */
static void
seconds(int sec)
{
	Image *m, *dm;
	uchar *b, *db;
	double a, s, co, x0, y0, x1, y1, sw, cr, dr, d, px, py;
	int w, h, x, y;
	Rectangle r;

	a = sec*6*PI/180;
	s = sin(a);
	co = cos(a);
	x0 = cx - 0.2*R*s;
	y0 = cy + 0.2*R*co;
	x1 = cx + 0.86*R*s;
	y1 = cy - 0.86*R*co;
	sw = R*0.02 > 1? R*0.02 : 1;
	cr = R*0.05 > 2? R*0.05 : 2;
	dr = R*0.02 > 0.8? R*0.02 : 0.8;
	r.min.x = (x0 < x1? x0 : x1) - cr - 2;
	r.min.y = (y0 < y1? y0 : y1) - cr - 2;
	r.max.x = (x0 > x1? x0 : x1) + cr + 3;
	r.max.y = (y0 > y1? y0 : y1) + cr + 3;
	if(!rectclip(&r, Rect(0, 0, Dx(facer), Dy(facer))))
		return;
	w = Dx(r);
	h = Dy(r);
	b = malloc(w*h);
	db = malloc(w*h);
	if(b == nil || db == nil)
		sysfatal("malloc: %r");
	for(y=0; y<h; y++)
		for(x=0; x<w; x++){
			px = r.min.x+x+0.5;
			py = r.min.y+y+0.5;
			d = segdist(px, py, x0, y0, x1, y1);
			a = disc(d, sw/2);
			d = sqrt((px-cx)*(px-cx) + (py-cy)*(py-cy));
			if(disc(d, cr) > a)
				a = disc(d, cr);
			b[y*w+x] = a*255 + 0.5;
			db[y*w+x] = disc(d, dr)*255 + 0.5;
		}
	m = allocimage(display, r, GREY8, 0, DNofill);
	dm = allocimage(display, r, GREY8, 0, DNofill);
	if(m == nil || dm == nil)
		sysfatal("allocimage: %r");
	loadimage(m, r, b, w*h);
	loadimage(dm, r, db, w*h);
	free(b);
	free(db);
	draw(frame, frame->r, minimg, nil, ZP);
	draw(frame, r, focus, m, r.min);
	draw(frame, r, capcol, dm, r.min);
	draw(screen, facer, frame, nil, ZP);
	freeimage(m);
	freeimage(dm);
}

/*
 * the last frame again, in the middle of the window's new size, before
 * the slow work for that size: a window system that shows the window
 * as it is resized shows no empty window meanwhile
 */
static void
lastframe(void)
{
	Point d;

	if(frame == nil || bgcol == nil)
		return;
	d = divpt(addpt(screen->r.min, screen->r.max), 2);
	d = subpt(d, divpt(frame->r.max, 2));
	draw(screen, screen->r, bgcol, nil, ZP);
	draw(screen, rectaddpt(frame->r, d), frame, nil, ZP);
	flushimage(display, 1);
}

static void
redraw(void)
{
	Tm *t;

	if(!eqrect(screen->r, facer) || facebuf == nil)
		mkface();
	t = localtime(time(0));
	if(minof != t->hour*60 + t->min)
		mkminute(t->hour, t->min);
	seconds(t->sec);
	flushimage(display, 1);
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0)
		fprint(2, "can't reattach to window");
	lastframe();
	/* a theme switch comes as a resize: the colours again */
	lookinit();
	free(facebuf);
	facebuf = nil;
	redraw();
}

void
main(int, char**)
{
	Event e;
	Mouse m;
	Menu menu;
	char *mstr[] = {"exit", 0};
	int key, timer;

	if(initdraw(0, 0, "clock") < 0)
		sysfatal("initdraw failed");
	lookinit();
	redraw();

	einit(Emouse);
	timer = etimer(0, 1000);

	menu.item = mstr;
	menu.lasthit = 0;
	for(;;){
		key = event(&e);
		if(key == Emouse){
			m = e.mouse;
			if(m.buttons & 4){
				if(emenuhit(3, &m, &menu) == 0)
					exits(0);
			}
		}else if(key == timer)
			redraw();
	}
}
