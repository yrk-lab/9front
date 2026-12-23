#include <u.h>
#include <libc.h>
#include <draw.h>

extern void	_freefont(Font*);

static char*
readfile(char *name)
{
	enum { HUNK = 8*1024, };
	int f, n, r;
	char *s, *p;

	n = 0;
	r = -1;
	if((s = malloc(HUNK)) != nil){
		if((f = open(name, OREAD|OCEXEC)) >= 0){
			while((r = read(f, s+n, HUNK)) > 0){
				n += r;
				r = -1;
				if((p = realloc(s, n+HUNK)) == nil)
					break;
				s = p;
			}
			close(f);
		}
	}
	if(r < 0 || (p = realloc(s, n+1)) == nil){
		free(s);
		return nil;
	}
	p[n] = 0;
	return p;
}

/*
 * a size in pixels at DefaultDPI, for dpi: for the screen's scaled as
 * plan9port does, only up, and then as dpi is to the screen's, so it
 * measures the same on each of its monitors
 */
int
scaledpi(Display *d, int n, int dpi)
{
	int base, up;
	vlong v;

	if(d == nil || d->basedpi <= 0 || dpi <= 0)
		return n;
	base = d->basedpi;
	up = base > DefaultDPI? base : DefaultDPI;
	if(up == DefaultDPI && dpi == base)
		return n;
	v = (vlong)DefaultDPI*base;
	v = ((vlong)n*up*dpi + v/2) / v;
	if(v == 0 && n > 0)
		return 1;
	return v;
}

int
scalesize(Display *d, int n)
{
	if(d == nil)
		return n;
	return scaledpi(d, n, d->dpi);
}

/*
 * the name to open for a dpi, as plan9port takes it: of a pair a,b
 * the second at twice DefaultDPI or more, and a fontsrv name's size,
 * /mnt/font/name/13a/font, scaled.  Its a, smoothed in grey, becomes
 * r or b on a monitor with stripes in that order, sub.
 */
static char*
dpiname(Display *d, char *name, int dpi, int sub)
{
	char *p, *q;
	int n, m;

	if((p = strchr(name, ',')) != nil){
		if(dpi >= 2*DefaultDPI)
			return strdup(p+1);
		return smprint("%.*s", (int)(p-name), name);
	}
	if(strncmp(name, "/mnt/font/", 10) != 0 || (p = strchr(name+10, '/')) == nil)
		return strdup(name);
	n = strtol(p+1, &q, 10);
	if(n <= 0 || q == p+1)
		return strdup(name);
	m = scaledpi(d, n, dpi);
	if(sub != 0 && q[0] == 'a' && q[1] == '/')
		return smprint("%.*s%d%c%s", (int)(p+1-name), name, m, sub == Subbgr? 'b' : 'r', q+1);
	if(m == n)
		return strdup(name);
	return smprint("%.*s%d%s", (int)(p+1-name), name, m, q);
}

static Font*
readfont(Display *d, char *s)
{
	Font *f;
	char *buf;

	if((buf = readfile(s)) == nil){
		werrstr("openfont: %r");
		return nil;
	}
	f = buildfont(d, buf, s);
	free(buf);
	return f;
}

/*
 * name at the size for dpi and smoothed for stripes in the order sub,
 * and kept so; 0: as name has it.  A fontsrv without those: in grey.
 */
Font*
openfontdpi(Display *d, char *name, int dpi, int sub)
{
	Font *f;
	char *s;

	if((s = dpiname(d, name, dpi, sub)) == nil)
		return nil;
	f = readfont(d, s);
	free(s);
	if(f == nil && sub != 0)
		return openfontdpi(d, name, dpi, 0);
	return f;
}

/* the fonts that follow the window's dpi, by the names they were asked for */
typedef struct Follow Follow;
struct Follow
{
	Font	*f;
	char	*name;
	Follow	*next;
};
static Follow	*follow;
static QLock	followlk;

Font*
openfont(Display *d, char *name)
{
	Font *f;
	Follow *w;

	f = openfontdpi(d, name, d != nil? d->dpi : 0, d != nil? d->subpix : 0);
	if(f == nil || d == nil)
		return f;
	if(strchr(name, ',') == nil && strncmp(name, "/mnt/font/", 10) != 0)
		return f;	/* the same at any dpi */
	w = malloc(sizeof *w);
	if(w == nil || (w->name = strdup(name)) == nil){
		free(w);
		return f;	/* it stays at this size */
	}
	w->f = f;
	qlock(&followlk);
	w->next = follow;
	follow = w;
	qunlock(&followlk);
	return f;
}

/* f is going */
void
_unfollowfont(Font *f)
{
	Follow *w, **l;

	qlock(&followlk);
	for(l=&follow; (w = *l) != nil; l=&w->next)
		if(w->f == f){
			*l = w->next;
			free(w->name);
			free(w);
			break;
		}
	qunlock(&followlk);
}

/*
 * d's dpi or stripes changed: each font that follows them opened again
 * in place as it is now; one that can't be stays as it was
 */
void
_refonts(Display *d)
{
	Follow *w;
	Font *f, t;
	char *s;

	qlock(&followlk);
	for(w=follow; w!=nil; w=w->next){
		if(w->f->display != d || (s = dpiname(d, w->name, d->dpi, d->subpix)) == nil)
			continue;
		if(strcmp(s, w->f->name) != 0 && (f = openfontdpi(d, w->name, d->dpi, d->subpix)) != nil){
			t = *w->f;
			*w->f = *f;
			*f = t;
			_freefont(f);
		}
		free(s);
	}
	qunlock(&followlk);
}
