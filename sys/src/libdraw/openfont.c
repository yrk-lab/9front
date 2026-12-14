#include <u.h>
#include <libc.h>
#include <draw.h>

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

/* a size in pixels at DefaultDPI, for the screen's dpi; as plan9port, only up */
int
scalesize(Display *d, int n)
{
	if(d == nil || d->dpi <= DefaultDPI)
		return n;
	return (n*d->dpi + DefaultDPI/2) / DefaultDPI;
}

/*
 * the name to open for the screen's dpi, as plan9port takes it:
 * of a pair a,b the second at twice DefaultDPI or more, and a
 * fontsrv name's size, /mnt/font/name/13a/font, scaled
 */
static char*
dpiname(Display *d, char *name)
{
	char *p, *q;
	int n;

	if((p = strchr(name, ',')) != nil){
		if(d != nil && d->dpi >= 2*DefaultDPI)
			return strdup(p+1);
		return smprint("%.*s", (int)(p-name), name);
	}
	if(strncmp(name, "/mnt/font/", 10) != 0 || (p = strchr(name+10, '/')) == nil)
		return strdup(name);
	n = strtol(p+1, &q, 10);
	if(n <= 0 || q == p+1 || scalesize(d, n) == n)
		return strdup(name);
	return smprint("%.*s%d%s", (int)(p+1-name), name, scalesize(d, n), q);
}

Font*
openfont(Display *d, char *name)
{
	Font *fnt;
	char *buf, *s;

	if((s = dpiname(d, name)) == nil)
		return nil;
	if((buf = readfile(s)) == nil){
		werrstr("openfont: %r");
		free(s);
		return nil;
	}
	fnt = buildfont(d, buf, s);
	free(buf);
	free(s);
	return fnt;
}
