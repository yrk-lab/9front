/*
 * page fonts from fontsrv(4); abaco builds it from here
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include "fsfont.h"

/* by style, best first: $font's family, then the map's own names, then Go */
static char *names[4][7] = {
	{"%s", "%s-Regular", "%sRegular", "%s-Roman", "sans", "GoRegular"},
	{"%s-Italic", "%sItalic", "%s-Oblique", "sans-Italic", "GoItalic"},
	{"%s-Bold", "%sBold", "sans-Bold", "GoBold"},
	{"%s-Mono", "%sMono", "mono", "GoMono"},
};

/*
 * The font of a style (roman, italic, bold, typewriter), size where
 * $font is 13; nil if fontsrv has none.
 */
Font*
fsfont(int style, int size)
{
	static char *fam, *smooth = "a";
	static int base = 13;
	char *s, *q, *f[3], **p, face[64], buf[128];
	Font *ft;
	int n;

	if(fam == nil){
		s = getenv("font");
		if(s != nil && strncmp(s, "/mnt/font/", 10) == 0
		&& getfields(s+10, f, nelem(f), 0, "/") == nelem(f)
		&& (n = strtol(f[1], &q, 10)) > 0){
			base = n;
			smooth = q;
			if((q = strstr(f[0], "-Regular")) != nil
			|| (q = strstr(f[0], "Regular")) != nil
			|| (q = strstr(f[0], "-Roman")) != nil)
				*q = 0;
			fam = f[0];
		}else
			fam = "sans";
	}
	for(p = names[style]; *p != nil; p++){
		snprint(face, sizeof face, *p, fam);
		snprint(buf, sizeof buf, "/mnt/font/%s/%d%s/font", face, (size*base + 6)/13, smooth);
		if((ft = openfont(display, buf)) != nil)
			return ft;
	}
	return nil;
}
