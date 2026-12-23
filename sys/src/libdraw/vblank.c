#include <u.h>
#include <libc.h>
#include <draw.h>

/*
 * Waits for the display's next vertical blank; -1 if the draw device
 * has no vblank file. The file's names a program doesn't know are to
 * be skipped, so that it can grow.
 */
int
waitvblank(Display *d, Vblank *v)
{
	char buf[256], *f[32];
	int i, n;

	if(d->vblankfd < 0){
		snprint(buf, sizeof buf, "%s/draw/%d/vblank", d->devdir, d->dirno);
		d->vblankfd = open(buf, OREAD|OCEXEC);
		if(d->vblankfd < 0)
			return -1;
	}
	n = read(d->vblankfd, buf, sizeof buf-1);
	if(n <= 0)
		return -1;
	buf[n] = 0;
	memset(v, 0, sizeof *v);
	n = tokenize(buf, f, nelem(f));
	for(i = 0; i+1 < n; i += 2)
		if(strcmp(f[i], "msc") == 0)
			v->msc = strtoull(f[i+1], nil, 10);
		else if(strcmp(f[i], "ust") == 0)
			v->ust = strtoll(f[i+1], nil, 10);
		else if(strcmp(f[i], "shown") == 0)
			v->shown = strtoul(f[i+1], nil, 10);
		else if(strcmp(f[i], "held") == 0)
			v->held = atoi(f[i+1]);
	return 0;
}
