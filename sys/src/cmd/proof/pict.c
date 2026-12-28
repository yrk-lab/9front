/*
 * Pictures in PostScript, as tr2post(1) shows them.
 *
 * "x X PI:..." places one.  Before it the input may have the picture
 * itself, after a line "x X InlinePicture name size".  Ghostscript
 * draws them.
 */
#include	<u.h>
#include	<libc.h>
#include	<draw.h>
#include	"proof.h"

typedef struct Inline Inline;
typedef struct Pict Pict;

struct Inline
{
	char	*name;
	char	*data;
	long	n;
	Inline	*next;
};

struct Pict		/* drawn, for a frame of this size */
{
	char	*name;
	Point	size;
	Image	*image;		/* nil if it can't be */
	Pict	*next;
};

static Inline	*inlines;
static Pict	*picts;

/*
 * Keep the picture that begins at data, within n bytes; line is the
 * one before it.  Return its size.
 */
long
inlinepicture(char *line, char *data, long n)
{
	char buf[256], *f[5];
	Inline *p;

	snprint(buf, sizeof buf, "%.*s", (int)(data-line), line);
	if(tokenize(buf, f, nelem(f)) != 5)
		return 0;
	p = malloc(sizeof *p);
	if(p == nil || (p->name = strdup(f[3])) == nil)
		sysfatal("malloc: %r");
	p->data = data;
	p->n = atol(f[4]);
	if(p->n < 0 || p->n > n)
		p->n = n;
	p->next = inlines;
	inlines = p;
	return p->n;
}

/* the contents of a file and a null byte after them */
static char*
readfile(char *name, long *np)
{
	Dir *d;
	char *s;
	int fd;

	fd = open(name, OREAD);
	if(fd < 0)
		return nil;
	s = nil;
	d = dirfstat(fd);
	if(d != nil){
		s = malloc(d->length+1);
		if(s != nil){
			*np = readn(fd, s, d->length);
			if(*np < 0)
				*np = 0;
			s[*np] = '\0';
		}
		free(d);
	}
	close(fd);
	return s;
}

/* the lower left corner, and the size: in points */
static int
boundingbox(char *s, long n, double *box)
{
	char buf[256], *e, *f[5];
	int i;

	for(e = s+n; s < e && s != nil; s = memchr(s, '\n', e-s)){
		if(*s == '\n')
			s++;
		if(e-s < 14 || strncmp(s, "%%BoundingBox:", 14) != 0)
			continue;
		snprint(buf, sizeof buf, "%.*s", (int)strcspn(s, "\r\n"), s);
		if(tokenize(buf+14, f, nelem(f)) != 4)	/* it is at the end */
			continue;
		for(i = 0; i < 4; i++)
			box[i] = atof(f[i]);
		box[2] -= box[0];
		box[3] -= box[1];
		return box[2] > 0 && box[3] > 0;
	}
	return 0;
}

/* what gs gets: the picture, scaled to size and with its corner on the page's */
static int
gsinput(char *s, long n, double *box, Point size)
{
	char name[] = "/tmp/proof.XXXXXXXXXXX";
	int fd;

	fd = create(mktemp(name), ORDWR|ORCLOSE, 0600);
	if(fd < 0)
		return -1;
	fprint(fd, "%%!\n/proofsave save def\n/showpage {} def\n");
	fprint(fd, "%g %g scale\n", size.x/box[2], size.y/box[3]);
	fprint(fd, "%g %g translate\n", -box[0], -box[1]);
	write(fd, s, n);
	fprint(fd, "\nclear cleardictstack proofsave restore\nshowpage\n");
	seek(fd, 0, 0);
	return fd;
}

static Image*
gs(int in, Point size)
{
	Image *i;
	char dim[32];
	int p[2];

	if(pipe(p) < 0)
		return nil;
	switch(rfork(RFPROC|RFFDG|RFREND|RFNOWAIT)){
	case -1:
		close(p[0]);
		close(p[1]);
		return nil;
	case 0:
		dup(in, 0);
		dup(open("/dev/null", OWRITE), 1);
		dup(p[1], 3);
		for(in = 4; in < 30; in++)
			close(in);
		snprint(dim, sizeof dim, "-g%dx%d", size.x, size.y);
		execl("/bin/gs", "gs", "-q", "-sDEVICE=plan9", "-sOutputFile=/fd/3",
			"-dBATCH", "-dNOPAUSE", "-dSAFER", "-dTextAlphaBits=4", "-dGraphicsAlphaBits=4",
			"-dDOINTERPOLATE", "-r72", dim, "-", nil);
		sysfatal("can't run gs: %r");
	}
	close(p[1]);
	i = readimage(display, p[0], 0);
	close(p[0]);
	return i;
}

/* as large as fits into the frame */
static Image*
render(char *s, long n, Point frame)
{
	Image *i;
	Point size;
	double box[4], scale;
	int fd;

	if(!boundingbox(s, n, box))
		return nil;
	scale = frame.x/box[2];
	if(scale*box[3] > frame.y)
		scale = frame.y/box[3];
	size = Pt(scale*box[2]+.5, scale*box[3]+.5);
	if(size.x <= 0 || size.y <= 0)
		return nil;
	fd = gsinput(s, n, box, size);
	if(fd < 0)
		return nil;
	i = gs(fd, size);
	close(fd);
	return i;
}

static Image*
drawn(char *name, Point frame)
{
	Inline *p;
	Image *i;
	char *s;
	long n;

	for(p = inlines; p != nil; p = p->next)
		if(strcmp(p->name, name) == 0)
			return render(p->data, p->n, frame);
	s = readfile(name, &n);
	if(s == nil)
		return nil;
	i = render(s, n, frame);
	free(s);
	return i;
}

static Image*
lookup(char *name, Point frame)
{
	Pict *p;

	for(p = picts; p != nil; p = p->next)
		if(strcmp(p->name, name) == 0 && eqpt(p->size, frame))
			return p->image;
	p = malloc(sizeof *p);
	if(p == nil || (p->name = strdup(name)) == nil)
		sysfatal("malloc: %r");
	p->size = frame;
	p->image = drawn(name, frame);
	if(p->image == nil)
		fprint(2, "proof: can't show picture %s: %r\n", name);
	p->next = picts;
	picts = p;
	return p->image;
}

void
freepictures(void)
{
	Pict *p;

	while((p = picts) != nil){
		picts = p->next;
		freeimage(p->image);
		free(p->name);
		free(p);
	}
}

/*
 * s is PI:poffset:indent:length:totrap:name:height,width,y,x:flags
 * The first four are in troff's units, those of the frame in inches
 * unless a u follows.
 */
void
picture(char *s)
{
	char *f[8], *p;
	double d[4];	/* the frame: height, width, y, x */
	Rectangle r;
	Point size, room;
	Image *image;
	int i;

	memset(f, 0, sizeof f);
	if(getfields(s, f, nelem(f), 0, ":") < 7)
		return;
	p = strchr(f[5], '(');
	if(p != nil)
		*p = '\0';
	memset(d, 0, sizeof d);
	p = f[6];
	for(i = 0; i < 4 && *p != '\0'; i++){
		d[i] = strtod(p, &p);
		if(*p != 'u')
			d[i] *= res;
		while(*p != '\0' && *p++ != ',')
			;
	}
	if(d[0] <= 0)
		d[0] = atoi(f[4]);
	if(d[1] <= 0)
		d[1] = atoi(f[3]) - atoi(f[2]);

	r.min = scale(Pt(atoi(f[1]) + atoi(f[2]) + d[3], vpos + d[2]));
	size = Pt(d[1]/DIV, d[0]/DIV);
	r.max = addpt(r.min, size);
	image = lookup(f[5], size);
	if(image == nil){
		border(screen, r, 1, display->black, ZP);
		string(screen, addpt(r.min, Pt(4, 4)), display->black, ZP, font, f[5]);
		return;
	}

	/* in the middle, but for the flags */
	room = subpt(size, Pt(Dx(image->r), Dy(image->r)));
	size = divpt(room, 2);
	for(p = f[7]; p != nil && *p != '\0'; p++)
		switch(*p){
		case 'l':
			size.x = 0;
			break;
		case 'r':
			size.x = room.x;
			break;
		case 't':
			size.y = 0;
			break;
		case 'b':
			size.y = room.y;
			break;
		case 'o':
			border(screen, r, 1, display->black, ZP);
			break;
		}
	draw(screen, rectaddpt(image->r, subpt(addpt(r.min, size), image->r.min)), image, nil, image->r.min);
}
