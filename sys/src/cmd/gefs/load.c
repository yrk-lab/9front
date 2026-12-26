#include <u.h>
#include <libc.h>
#include <fcall.h>
#include <avl.h>

#include "dat.h"
#include "fns.h"

static int
rangecmp(Avl *a, Avl *b)
{
	if(((Arange*)a)->off < ((Arange*)b)->off)
		return -1;
	if(((Arange*)a)->off > ((Arange*)b)->off)
		return 1;
	return 0;
}

/* replaces a header or superblock that is damaged or old */
static Blk*
copyblk(Blk *g, vlong addr)
{
	Blk *b;

	b = cachepluck();
	memcpy(b->buf, g->buf, sizeof(b->buf));
	b->type = g->type;
	b->bp = (Bptr){addr, -1, -1};
	b->data = b->buf + (g->data - g->buf);
	finalize(b);
	return b;
}

void
loadarena(Arena *a, Bptr hd)
{
	Blk *h0, *h1, *b;
	Bptr bp;

	/* try to load block pointers, we only need one to succeed */
	bp = hd;
	h0 = getblk(bp, GBtry);
	bp.addr += Blksz;
	h1 = getblk(bp, GBtry);
	/* if neither head nor tail is consistent, we're hosed */
	b = (h0 != nil) ? h0 : h1;
	if(b == nil)
		error(Efs);
	if(h0 == nil || h1 == nil)
		fprint(2, "using fallback arena header %B\n", b->bp);

	/* otherwise, we could have crashed mid-pass: see repair() */
	if(h0 == nil)
		h0 = copyblk(b, hd.addr);
	if(h1 == nil)
		h1 = copyblk(b, hd.addr + Blksz);

	unpackarena(a, b->data, Arenasz);
	if((a->free = avlcreate(rangecmp)) == nil)
		error(Enomem);
	a->logbuf[0] = cachepluck();
	a->logbuf[1] = cachepluck();
	a->logbuf[0]->bp = (Bptr){-1, -1, -1};
	a->logbuf[1]->bp = (Bptr){-1, -1, -1};
	setflag(a->logbuf[0], Bstatic, 0);
	setflag(a->logbuf[1], Bstatic, 0);
	a->h0 = h0;
	a->h1 = h1;
	a->used = a->size;
}

static Blk*
loadsb(vlong addr)
{
	Blk *b;

	if((b = getblk((Bptr){addr, -1, -1}, GBnochk|GBtry)) == nil){
		fprint(2, "unable to read superblock at %llx: %s\n", addr, errmsg());
		return nil;
	}
	if(waserror()){
		fprint(2, "unable to load superblock at %llx: %s\n", addr, errmsg());
		cachedel(addr);
		dropblk(b);
		return nil;
	}
	unpacksb(fs, b->buf, Blksz);
	poperror();
	return b;
}

/*
 * A crash in the middle of a sync leaves one copy of the arena
 * headers and superblock behind the other. The next sync begins
 * with the first copy, so both have to be good by then, or a
 * second crash leaves none.
 */
static void
repair(void)
{
	Arena *a;
	int i, n;

	n = 0;
	for(i = 0; i < fs->narena; i++){
		a = &fs->arenas[i];
		if(checkflag(a->h0, Bdirty, 0)){
			syncblk(a->h0);
			n++;
		}
		if(checkflag(a->h1, Bdirty, 0)){
			syncblk(a->h1);
			n++;
		}
	}
	if(n > 0)
		flushdev();
	if(checkflag(fs->sb0, Bdirty, 0))
		syncblk(fs->sb0);
	else if(checkflag(fs->sb1, Bdirty, 0))
		syncblk(fs->sb1);
	else if(n == 0)
		return;
	flushdev();
	fprint(2, "repaired headers after a crash\n");
}

void
loadfs(char *dev)
{
	Mount *dump;
	Arena *a;
	Tree *t;
	Dir *d;
	int i;
	vlong eb;

	if((dump = mallocz(sizeof(*dump), 1)) == nil)
		sysfatal("malloc: %r");
	if(waserror())
		sysfatal("load fs: %s", errmsg());
	snprint(dump->name, sizeof(dump->name), "dump");
	aswapl(&dump->ref, 1);
	dump->gen = -1;
	aswapp(&dump->root, &fs->snap);

	fs->snapmnt = dump;
	fs->narena = 1;
	fs->dropdl.hd = Zb;
	fs->dropdl.tl = Zb;
	if((fs->fd = open(dev, ORDWR)) == -1)
		sysfatal("open %s: %r", dev);
	if((d = dirfstat(fs->fd)) == nil)
		sysfatal("stat %s: %r", dev);
	eb = d->length;
	free(d);
	eb = eb - (eb%Blksz) - Blksz;
	if((fs->sb0 = loadsb(0)) != nil){
		fs->sb1 = getblk((Bptr){eb, -1, -1}, GBnochk|GBtry);
		if(fs->sb1 != nil && memcmp(fs->sb0->buf, fs->sb1->buf, Blksz) != 0){
			cachedel(eb);
			dropblk(fs->sb1);
			fs->sb1 = nil;
		}
		if(fs->sb1 == nil)
			fs->sb1 = copyblk(fs->sb0, eb);
	}else{
		if((fs->sb1 = loadsb(eb)) == nil)
			exits("corrupt");
		fs->sb0 = copyblk(fs->sb1, 0);
	}

	if((fs->arenas = calloc(fs->narena, sizeof(Arena))) == nil)
		sysfatal("malloc: %r");
	for(i = 0; i < fs->narena; i++){
		a = &fs->arenas[i];
		loadarena(a, fs->arenabp[i]);
		/*
		 * estimates: about 5% of disk size can end up
		 * stuck in delete messages. This wasn't derived
		 * rigorously, and probably needs adjustment.
		 * TODO:
		 *  1) reduce this with more eager deletion
		 *  2) compute upper bound, don't estimate
		 */
		a->reserve = a->size / 20;
		if(a->reserve < 512*KiB)
			a->reserve = 512*KiB;
	}
	for(i = 0; i < fs->narena; i++){
		a = &fs->arenas[i];
		loadlog(a, a->loghd);
	}
	if(!checkonly && !agetl(&fs->rdonly)){
		probeflush();
		repair();
	}

	if((t = opensnap("adm", nil)) == nil)
		sysfatal("load users: no adm label");
	loadusers(t);
	poperror();

	fprint(2, "load %s:\n", dev);
	fprint(2, "\tsnaptree:\t%B\n", fs->snap.bp);
	fprint(2, "\tnarenas:\t%d\n", fs->narena);
	fprint(2, "\tfeatures:\t%lld\n", fs->flag);
	fprint(2, "\tnextqid:\t%lld\n", fs->nextqid);
	fprint(2, "\tlastqgen:\t%lld\n", agetv(&fs->qgen));
	fprint(2, "\tnextgen:\t%lld\n", fs->nextgen);
	fprint(2, "\tblocksize:\t%lld\n", Blksz);
	fprint(2, "\tcachesz:\t%lld MiB\n", fs->cmax*Blksz/MiB);
	closesnap(t);
}
