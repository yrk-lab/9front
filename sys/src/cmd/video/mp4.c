/*
 * MP4 (ISO/IEC 14496-12 and -14): the tables that say where each
 * track's samples are and when they are due. Fragmented files, whose
 * tables are spread through the file, are refused.
 */
#include <u.h>
#include <libc.h>
#include "mp4.h"

typedef struct Box Box;
struct Box
{
	uchar	*p, *e;	/* what is in it */
};

enum {
	Maxmoov	= 256*1024*1024,
	Maxsamples	= 1<<24,
};

static uint
get4(uchar *p)
{
	return (uint)p[0]<<24 | p[1]<<16 | p[2]<<8 | p[3];
}

static uvlong
get8(uchar *p)
{
	return (uvlong)get4(p)<<32 | get4(p+4);
}

/* the box at the start of b: its kind and contents; b moves past it */
static int
next(Box *b, char *kind, Box *in)
{
	uvlong n;
	int h;

	if(b->e - b->p < 8)
		return 0;
	n = get4(b->p);
	h = 8;
	if(n == 1){
		if(b->e - b->p < 16)
			return 0;
		n = get8(b->p+8);
		h = 16;
	}else if(n == 0)
		n = b->e - b->p;
	if(n < h || n > b->e - b->p)
		return 0;
	memmove(kind, b->p+4, 4);
	kind[4] = 0;
	in->p = b->p+h;
	in->e = b->p+n;
	b->p += n;
	return 1;
}

/* the first box named by path, as in "mdia/minf", within b */
static int
find(Box b, char *path, Box *in)
{
	char kind[5];

	while(next(&b, kind, in)){
		if(memcmp(kind, path, 4) != 0)
			continue;
		if(path[4] == 0)
			return 1;
		return find(*in, path+5, in);
	}
	return 0;
}

/*
 * A table: its number of rows of size bytes, *p at the first; skip
 * bytes come before the count.
 */
static ulong
table(Box b, char *kind, int skip, int size, uchar **p)
{
	Box in;
	ulong n;

	if(!find(b, kind, &in) || in.e - in.p < skip+4)
		return 0;
	n = get4(in.p+skip);
	*p = in.p+skip+4;
	if(n > (in.e - *p)/size)
		n = (in.e - *p)/size;
	return n;
}

/* a descriptor's length, 7 bits a byte */
static ulong
desclen(uchar **p, uchar *e)
{
	ulong n;
	int i, c;

	n = 0;
	for(i = 0; i < 4 && *p < e; i++){
		c = *(*p)++;
		n = n<<7 | c&0x7F;
		if((c & 0x80) == 0)
			break;
	}
	return n;
}

/* the decoder's own configuration within esds, for AAC */
static void
esds(Mp4track *t, Box b)
{
	uchar *p;
	int tag, f, type;
	ulong n;

	type = 0;
	for(p = b.p+4; p < b.e; ){
		tag = *p++;
		n = desclen(&p, b.e);
		if(n > b.e - p)
			return;
		switch(tag){
		case 3:		/* ES_Descriptor: the others are in it */
			if(n < 3)
				return;
			f = p[2];
			p += 3;
			if(f & 0x80)
				p += 2;
			if(f & 0x40 && p < b.e)
				p += 1+p[0];
			if(f & 0x20)
				p += 2;
			break;
		case 4:		/* DecoderConfigDescriptor */
			if(n < 13)
				return;
			type = p[0];
			p += 13;
			break;
		case 5:		/* DecoderSpecificInfo */
			if(type == 0x40){	/* MPEG-4 audio */
				t->conf = p;
				t->nconf = n;
			}
			return;
		default:
			p += n;
		}
	}
}

/* the first sample entry: the codec and its configuration */
static void
entry(Mp4track *t, Box stbl)
{
	Box b, e, c;
	int n;

	if(!find(stbl, "stsd", &b) || b.e - b.p < 8)
		return;
	b.p += 8;
	if(!next(&b, t->codec, &e))
		return;
	if(strcmp(t->kind, "vide") == 0)
		n = 78;
	else if(strcmp(t->kind, "soun") == 0){
		n = 28;
		if(e.e - e.p >= n && e.p[9] == 1)	/* QuickTime's version 1 */
			n += 16;
	}else
		return;
	if(e.e - e.p < n)
		return;
	e.p += n;
	if(find(e, "avcC", &c)){
		t->conf = c.p;
		t->nconf = c.e - c.p;
	}else if(find(e, "esds", &c) || find(e, "wave/esds", &c))
		esds(t, c);
}

/*
 * What the edit list moves the track by: a gap before it, less what is
 * left out of its start. Later edits are left out.
 */
static vlong
edit(Mp4track *t, Box trak, ulong moviescale)
{
	Box b;
	uchar *p;
	ulong n;
	vlong gap, from;
	int long8;

	gap = 0;
	if(!find(trak, "edts/elst", &b) || b.e - b.p < 8 || moviescale == 0)
		return 0;
	long8 = b.p[0] == 1;
	n = get4(b.p+4);
	for(p = b.p+8; n > 0 && b.e - p >= (long8? 20: 12); n--){
		if(long8)
			from = get8(p+8);
		else
			from = (int)get4(p+4);
		if(from >= 0)
			return gap - from*1000000000.0/t->scale;
		gap += (long8? get8(p): get4(p))*1000000000.0/moviescale;
		p += long8? 20: 12;
	}
	return gap;
}

/* the samples' sizes, places and times */
static int
samples(Mp4track *t, Box stbl, vlong shift, vlong size)
{
	Mp4sample *s;
	Box b;
	uchar *stsc, *co, *stts, *ctts;
	ulong nstsc, nco, nstts, nctts, all, i, j, k, per, left, cleft, c;
	vlong off, dts, cts;
	int wide;

	if(!find(stbl, "stsz", &b) || b.e - b.p < 12)
		return -1;
	all = get4(b.p+4);
	t->ns = get4(b.p+8);
	if(t->ns <= 0 || t->ns > Maxsamples || all == 0 && t->ns > (b.e - b.p - 12)/4)
		return -1;
	nstsc = table(stbl, "stsc", 4, 12, &stsc);
	wide = 0;
	nco = table(stbl, "stco", 4, 4, &co);
	if(nco == 0){
		wide = 1;
		nco = table(stbl, "co64", 4, 8, &co);
	}
	nstts = table(stbl, "stts", 4, 8, &stts);
	nctts = table(stbl, "ctts", 4, 8, &ctts);
	if(nstsc == 0 || nco == 0 || nstts == 0)
		return -1;
	t->s = mallocz(t->ns*sizeof(Mp4sample), 1);
	if(t->s == nil)
		return -1;

	i = 0;
	for(c = 0; c < nco && i < t->ns; c++){
		while(nstsc > 1 && get4(stsc+12) <= c+1){
			stsc += 12;
			nstsc--;
		}
		per = get4(stsc+4);
		off = wide? get8(co+8*c): get4(co+4*c);
		for(j = 0; j < per && i < t->ns; j++, i++){
			s = &t->s[i];
			s->off = off;
			s->n = all != 0? all: get4(b.p+12+4*i);
			off += s->n;
			if(s->off < 0 || off > size || off < s->off)
				goto Short;
		}
	}
Short:
	t->ns = i;	/* a file cut short plays as far as it goes */

	dts = 0;
	left = get4(stts);
	cleft = nctts > 0? get4(ctts): 0;
	for(k = 0; k < t->ns; k++){
		while(left == 0 && nstts > 1){
			stts += 8;
			nstts--;
			left = get4(stts);
		}
		while(cleft == 0 && nctts > 1){
			ctts += 8;
			nctts--;
			cleft = get4(ctts);
		}
		cts = dts;
		if(cleft > 0){
			cts += (int)get4(ctts+4);
			cleft--;
		}
		t->s[k].when = cts*1000000000.0/t->scale + shift;
		dts += get4(stts+4);
		if(left > 0)
			left--;
	}
	return t->ns > 0? 0: -1;
}

static int
track(Mp4track *t, Box trak, ulong moviescale, vlong size)
{
	Box b;

	if(!find(trak, "mdia/hdlr", &b) || b.e - b.p < 12)
		return -1;
	memmove(t->kind, b.p+8, 4);
	if(!find(trak, "mdia/mdhd", &b) || b.e - b.p < 24)
		return -1;
	t->scale = get4(b.p + (b.p[0] == 1? 20: 12));
	if(t->scale == 0 || !find(trak, "mdia/minf/stbl", &b))
		return -1;
	entry(t, b);
	return samples(t, b, edit(t, trak, moviescale), size);
}

Mp4*
mp4open(int fd)
{
	uchar h[16];
	char kind[5];
	vlong off, n, size;
	ulong scale;
	Box moov, b;
	Mp4 *m;
	int k;

	size = seek(fd, 0, 2);
	for(off = 0;; off += n){
		if(pread(fd, h, 16, off) < 8){
			werrstr("no table of contents (moov) in it");
			return nil;
		}
		n = get4(h);
		k = 8;
		if(n == 1){
			n = get8(h+8);
			k = 16;
		}else if(n == 0)
			n = size-off;
		if(n < k || n > size-off && memcmp(h+4, "moov", 4) == 0){
			werrstr("damaged, or cut short");
			return nil;
		}
		if(memcmp(h+4, "moov", 4) == 0)
			break;
	}
	off += k;
	n -= k;
	if(n > Maxmoov || (moov.p = malloc(n)) == nil){
		werrstr("its table of contents is too big");
		return nil;
	}
	for(moov.e = moov.p; moov.e < moov.p+n; moov.e += k)
		if((k = pread(fd, moov.e, moov.p+n-moov.e, off+(moov.e-moov.p))) <= 0){
			werrstr("cannot read its table of contents");
			return nil;
		}

	if(find(moov, "mvex", &b)){
		werrstr("a fragmented file");
		return nil;
	}
	scale = 0;
	if(find(moov, "mvhd", &b) && b.e - b.p >= 24)
		scale = get4(b.p + (b.p[0] == 1? 20: 12));
	m = mallocz(sizeof *m, 1);
	if(m == nil)
		return nil;
	m->fd = fd;
	while(next(&moov, kind, &b)){
		if(strcmp(kind, "trak") != 0)
			continue;
		m->t = realloc(m->t, (m->nt+1)*sizeof(Mp4track));
		if(m->t == nil)
			return nil;
		memset(&m->t[m->nt], 0, sizeof(Mp4track));
		if(track(&m->t[m->nt], b, scale, size) == 0)
			m->nt++;
	}
	if(m->nt == 0){
		werrstr("no track in it");
		return nil;
	}
	return m;
}

Mp4track*
mp4track(Mp4 *m, char *kind)
{
	int i;

	for(i = 0; i < m->nt; i++)
		if(strcmp(m->t[i].kind, kind) == 0)
			return &m->t[i];
	return nil;
}
