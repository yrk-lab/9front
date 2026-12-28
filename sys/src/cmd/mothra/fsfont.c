/*
 * page fonts from fontsrv(4); abaco builds it from here
 */
#include <u.h>
#include <libc.h>
#include "fsfont.h"

/* a font whose file is missing is there too, but has no height */
static int
isface(char *name)
{
	char buf[128];
	int fd, n;

	snprint(buf, sizeof buf, "/mnt/font/%s/13a/font", name);
	if((fd = open(buf, OREAD)) < 0)
		return 0;
	n = read(fd, buf, 12);
	close(fd);
	if(n <= 0)
		return 0;
	buf[n] = 0;
	return atoi(buf) > 0;
}

static char*
either(char *a, char *b)
{
	return isface(a)? a : isface(b)? b : nil;
}

/* fam's face style, such as GoBold or Helvetica-Bold */
static char*
member(char *fam, char *style)
{
	char *sep[] = {"-", ""}, *s;
	int i;

	for(i = 0; i < nelem(sep); i++){
		s = smprint("%s%s%s", fam, sep[i], style);
		if(s != nil && isface(s))
			return s;
		free(s);
	}
	return nil;
}

/*
 * The family's plain, italic, bold and monospace faces, going by the
 * plain one's name.  A missing italic or bold is the plain face, a
 * missing monospace the map's mono, or Go's; nil if there is none.
 */
static void
family(char *name, char *face[4])
{
	static char *plain[] = {"Regular", "Roman"};
	char *fam;
	int i, n, m;

	fam = strdup(name);
	if(fam == nil)
		return;
	n = strlen(fam);
	for(i = 0; i < nelem(plain); i++){
		m = strlen(plain[i]);
		if(n > m && strcmp(fam+n-m, plain[i]) == 0){
			n -= m;
			if(fam[n-1] == '-')
				n--;
			fam[n] = 0;
			break;
		}
	}
	face[Fsplain] = name;
	if((face[Fsitalic] = member(fam, "Italic")) == nil
	&& (face[Fsitalic] = member(fam, "Oblique")) == nil)
		face[Fsitalic] = name;
	if((face[Fsbold] = member(fam, "Bold")) == nil)
		face[Fsbold] = name;
	if(strstr(name, "Mono") != nil)
		face[Fsmono] = name;
	else if((face[Fsmono] = member(fam, "Mono")) == nil)
		face[Fsmono] = either("mono", "GoMono");
	free(fam);
}

/*
 * The name of the font for a style, size at a base font of 13; nil if
 * fontsrv has none.  The family is that of the base font if fontsrv
 * serves it (/mnt/font/GoRegular/13a/font), and the sizes go by its
 * size; otherwise it is the map's sans, or Go.
 */
char*
fsfont(char *base, int style, int size)
{
	static char *face[4], *aa = "a";
	static int tried, basesize = 13;
	char *p, *q, *name;
	int n;

	if(!tried){
		tried = 1;
		name = nil;
		if(base != nil && strncmp(base, "/mnt/font/", 10) == 0
		&& (p = strchr(base+10, '/')) != nil
		&& (n = strtol(p+1, &q, 10)) > 0
		&& (p = smprint("%.*s", (int)(p-(base+10)), base+10)) != nil){
			if(isface(p)){
				name = p;
				basesize = n;
				aa = smprint("%.*s", (int)strcspn(q, "/"), q);
			}else
				free(p);
		}
		if(name == nil)
			name = either("sans", "GoRegular");
		if(name != nil)
			family(name, face);
	}
	if(face[style] == nil)
		return nil;
	return smprint("/mnt/font/%s/%d%s/font", face[style], (size*basesize + 6)/13, aa);
}
