/*
 * Pictures in files, as encapsulated PostScript.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <draw.h>
#include <memdraw.h>
#include "md.h"

enum
{
	Dpi = 100,		/* of pictures, which don't say */
	Maxdpi = 300,		/* finer ones are averaged down */
	Perline = 36,		/* bytes on a line of hex */
};

typedef struct Kind Kind;
struct Kind
{
	char	*magic;
	char	*prog;
};

static Kind kinds[] = {		/* programs that write an image(6) */
	"\x89PNG", "png",
	"\xFF\xD8", "jpg",
	"GIF8", "gif",
	"BM", "bmp",
	"II*", "tif",
	"MM", "tif",
	nil,
};

static char*
program(char *file)
{
	Kind *k;
	char buf[8];
	int fd;

	fd = open(file, OREAD);
	if(fd < 0)
		return nil;
	memset(buf, 0, sizeof buf);
	read(fd, buf, sizeof buf);
	close(fd);
	if(memcmp(buf, "%!", 2) == 0)
		return "eps";
	for(k = kinds; k->magic != nil; k++)
		if(memcmp(buf, k->magic, strlen(k->magic)) == 0)
			return k->prog;
	return "";
}

/* prog's output for file is on the descriptor returned */
static int
convert(char *prog, char *file)
{
	int fd[2];
	char *path;

	if(pipe(fd) < 0)
		sysfatal("pipe: %r");
	switch(fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		close(fd[0]);
		dup(fd[1], 1);
		close(fd[1]);
		path = smprint("/bin/%s", prog);
		execl(path, prog, "-9t", file, nil);
		exits("exec");
	}
	close(fd[1]);
	return fd[0];
}

static Memimage*
readpicture(char *file)
{
	Memimage *i, *rgb;
	char *prog;
	int fd;

	prog = program(file);
	if(prog == nil){
		warn("can't open picture %s: %r", file);
		return nil;
	}
	fd = *prog == '\0' ? open(file, OREAD) : convert(prog, file);
	i = readmemimage(fd);
	close(fd);
	if(*prog != '\0')
		waitpid();
	if(i == nil){
		warn("can't read picture %s: %r", file);
		return nil;
	}
	rgb = allocmemimage(i->r, RGB24);
	if(rgb == nil)
		sysfatal("allocmemimage: %r");
	memfillcolor(rgb, DWhite);
	memimagedraw(rgb, rgb->r, i, i->r.min, nil, ZP, SoverD);
	freememimage(i);
	return rgb;
}

/* average squares of n by n pixels; the bytes are r, g, b from here on */
static uchar*
shrink(Memimage *i, int n, int *wp, int *hp)
{
	uchar *line, *data, *d;
	int w, h, x, y, k, bpl;
	ulong *sum;

	w = Dx(i->r)/n;
	h = Dy(i->r)/n;
	bpl = Dx(i->r)*3;
	line = emalloc(bpl);
	data = emalloc(w*h*3);
	sum = emalloc(w*3*sizeof sum[0]);
	d = data;
	for(y = 0; y < h*n; y++){
		unloadmemimage(i, Rect(i->r.min.x, i->r.min.y+y, i->r.max.x, i->r.min.y+y+1), line, bpl);
		for(x = 0; x < w*n; x++)
			for(k = 0; k < 3; k++)
				sum[x/n*3+k] += line[x*3+2-k];
		if(y%n != n-1)
			continue;
		for(x = 0; x < w*3; x++)
			*d++ = sum[x]/(n*n);
		memset(sum, 0, w*3*sizeof sum[0]);
	}
	*wp = w;
	*hp = h;
	return data;
}

static int
isgrey(uchar *p, int n)
{
	for(; n > 0; n--){
		if(p[0] != p[1] || p[1] != p[2])
			return 0;
		p += 3;
	}
	return 1;
}

static void
imageeps(Pict *p, Memimage *i, double maxwid)
{
	static char hex[] = "0123456789abcdef";
	uchar *data;
	Str *o;
	double wid;
	int n, w, h, k, step;

	p->wid = Dx(i->r)*72/Dpi;
	p->ht = Dy(i->r)*72/Dpi;
	wid = p->wid/72.;
	if(wid > maxwid)
		wid = maxwid;
	n = Dx(i->r)/(wid*Maxdpi);
	if(n < 1)
		n = 1;
	data = shrink(i, n, &w, &h);
	step = isgrey(data, w*h) ? 3 : 1;
	o = &p->eps;
	sputs(o, smprint("%%!PS-Adobe-3.0 EPSF-3.0\n%%%%BoundingBox: 0 0 %d %d\n%%%%EndComments\n", p->wid, p->ht));
	sputs(o, smprint("gsave\n%d %d scale\n/line %d string def\n", p->wid, p->ht, step == 3 ? w : 3*w));
	sputs(o, smprint("%d %d 8 [%d 0 0 -%d 0 %d]\n{ currentfile line readhexstring pop }\n", w, h, w, h, h));
	sputs(o, step == 3 ? "image\n" : "false 3 colorimage\n");
	n = 0;
	for(k = 0; k < w*h*3; k += step){
		sputc(o, hex[data[k]>>4]);
		sputc(o, hex[data[k]&15]);
		if(++n%Perline == 0)
			sputc(o, '\n');
	}
	sputs(o, "\ngrestore\nshowpage\n%%EOF\n");
	free(data);
}

/* a file that is encapsulated PostScript already */
static int
fileeps(Pict *p, char *file)
{
	Biobuf *b;
	char *l;
	double x0, y0, x1, y1;
	char *f[5];

	b = Bopen(file, OREAD);
	if(b == nil)
		return 0;
	while((l = Brdstr(b, '\n', 1)) != nil){
		sputs(&p->eps, l);
		sputc(&p->eps, '\n');
		if(p->wid != 0 || strncmp(l, "%%BoundingBox:", 14) != 0)
			continue;
		if(tokenize(l+14, f, nelem(f)) < 4)
			continue;
		x0 = atof(f[0]);
		y0 = atof(f[1]);
		x1 = atof(f[2]);
		y1 = atof(f[3]);
		p->wid = x1 - x0;
		p->ht = y1 - y0;
	}
	Bterm(b);
	if(p->wid <= 0 || p->ht <= 0){
		warn("no bounding box in %s", file);
		return 0;
	}
	return 1;
}

/* nil if there is no such picture here */
Pict*
picture(char *file)
{
	static int n, ready;
	Pict *p;
	Memimage *i;
	char *prog;

	if(strstr(file, "://") != nil || strncmp(file, "data:", 5) == 0){
		warn("picture isn't local: %s", file);
		return nil;
	}
	p = emalloc(sizeof *p);
	p->name = smprint("picture%d", ++n);
	prog = program(file);
	if(prog != nil && strcmp(prog, "eps") == 0)
		return fileeps(p, file) ? p : nil;
	if(!ready){
		memimageinit();
		ready = 1;
	}
	i = readpicture(file);
	if(i == nil)
		return nil;
	imageeps(p, i, 6);
	freememimage(i);
	return p;
}
