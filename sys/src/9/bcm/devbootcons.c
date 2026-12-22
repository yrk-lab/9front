/*
 * #v/vgactl, the little of it the framebuffer has use for: the boot
 * screen's bootcons message (kbdfs, fshalt), and the screen's size and
 * dpi to read (riva), as the pc's devvga gives them
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"

enum {
	Qdir,
	Qvgactl,
};

/* a GPU's lines of vgactl and its messages, set by its driver */
char*	(*gpustat)(char*, char*);
int	(*gpuctl)(char*, char*);

static Dirtab vgadir[] = {
	".",		{ Qdir, 0, QTDIR },	0,	0550,
	"vgactl",	{ Qvgactl, 0 },		0,	0660,
};

enum {
	CMbootcons,
};

static Cmdtab vgactlmsg[] = {
	CMbootcons,	"bootcons",	2,
};

static Chan*
vgaattach(char *spec)
{
	if(*spec && strcmp(spec, "0"))
		error(Eio);
	return devattach('v', spec);
}

static Walkqid*
vgawalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, vgadir, nelem(vgadir), devgen);
}

static int
vgastat(Chan *c, uchar *dp, int n)
{
	return devstat(c, dp, n, vgadir, nelem(vgadir), devgen);
}

static Chan*
vgaopen(Chan *c, int omode)
{
	return devopen(c, omode, vgadir, nelem(vgadir), devgen);
}

static void
vgaclose(Chan*)
{
}

static long
vgaread(Chan *c, void *a, long n, vlong off)
{
	char buf[512], chan[30], *p, *e;

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, vgadir, nelem(vgadir), devgen);
	case Qvgactl:
		p = buf;
		e = buf+sizeof buf;
		p = seprint(p, e, "type bcm\n");
		if(gscreen != nil){
			p = seprint(p, e, "size %dx%dx%d %s\n",
				Dx(gscreen->r), Dy(gscreen->r), gscreen->depth,
				chantostr(chan, gscreen->chan));
			if(drawdpi > 0)
				p = seprint(p, e, "dpi %d\n", drawdpi);
		}
		if(gpustat != nil)
			p = gpustat(p, e);
		USED(p);
		return readstr(off, a, n, buf);
	}
	error(Egreg);
}

static long
vgawrite(Chan *c, void *a, long n, vlong off)
{
	Cmdbuf *cb;
	Cmdtab *ct;

	if((ulong)c->qid.path != Qvgactl)
		error(Egreg);
	if(off || n >= READSTR)
		error(Ebadarg);
	cb = parsecmd(a, n);
	if(waserror()){
		free(cb);
		nexterror();
	}
	if(cb->nf == 2 && gpuctl != nil && gpuctl(cb->f[0], cb->f[1])){
		poperror();
		free(cb);
		return n;
	}
	ct = lookupcmd(cb, vgactlmsg, nelem(vgactlmsg));
	switch(ct->index){
	case CMbootcons:
		bootcons(cb->f[1]);
		break;
	}
	poperror();
	free(cb);
	return n;
}

Dev bootconsdevtab = {
	'v',
	"vga",

	devreset,
	devinit,
	devshutdown,
	vgaattach,
	vgawalk,
	vgastat,
	vgaopen,
	devcreate,
	vgaclose,
	vgaread,
	devbread,
	vgawrite,
	devbwrite,
	devremove,
	devwstat,
};
