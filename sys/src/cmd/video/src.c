/*
 * A film's coded frames, one at a time and as a byte stream (H.264,
 * annex B), from a raw H.264 file or an MP4 one.
 */
#include <u.h>
#include <libc.h>
#include <draw.h>
#include <avc.h>
#include <h264.h>
#include "mp4.h"
#include "src.h"

static int
slurp(Src *s, int fd)
{
	vlong n;

	n = seek(fd, 0, 2);
	seek(fd, 0, 0);
	if(n <= 0 || n != (long)n){
		werrstr("empty, or too big");
		return -1;
	}
	s->start = malloc(n);
	if(s->start == nil || readn(fd, s->start, n) != n)
		return -1;
	s->p = s->start;
	s->e = s->p+n;
	return 0;
}

int
srcopen(Src *s, char *name)
{
	uchar h[8];
	int fd;

	memset(s, 0, sizeof *s);
	if((fd = open(name, OREAD)) < 0)
		return -1;
	if(pread(fd, h, 8, 0) != 8 || memcmp(h+4, "ftyp", 4) != 0){
		if(slurp(s, fd) < 0)
			return -1;
		close(fd);
		return 0;
	}
	if((s->mp4 = mp4open(fd)) == nil)
		return -1;
	if((s->t = mp4track(s->mp4, "vide")) == nil){
		werrstr("no video in it");
		return -1;
	}
	if(strcmp(s->t->codec, "avc1") != 0 && strcmp(s->t->codec, "avc3") != 0
	|| s->t->nconf < 7){
		werrstr("its video is %s, not H.264", s->t->codec);
		return -1;
	}
	return 0;
}

void
srcrewind(Src *s)
{
	s->p = s->start;
	s->i = 0;
}

/* a NAL unit to the end of buf */
static void
add(Src *s, uchar *p, ulong n)
{
	if(s->nbuf+n+4 > s->max){
		s->max = 2*(s->nbuf+n+4);
		if((s->buf = realloc(s->buf, s->max)) == nil)
			sysfatal("realloc: %r");
	}
	memmove(s->buf+s->nbuf, "\0\0\0\1", 4);
	memmove(s->buf+s->nbuf+4, p, n);
	s->nbuf += n+4;
}

/* the parameter sets avcC holds */
static void
params(Src *s)
{
	uchar *p, *e;
	int i, n, k;

	p = s->t->conf+5;
	e = s->t->conf+s->t->nconf;
	for(i = 0; i < 2 && p < e; i++)
		for(n = *p++ & (i == 0? 31: 255); n > 0 && e-p >= 2; n--){
			k = p[0]<<8 | p[1];
			p += 2;
			if(k > e-p)
				return;
			add(s, p, k);
			p += k;
		}
}

int
srcnext(Src *s, uchar **pp, ulong *np, vlong *when)
{
	Mp4sample *m;
	uchar *p, *e;
	ulong n;
	int i, size;

	if(s->mp4 == nil){
		if(s->p >= s->e)
			return 0;
		*pp = s->p;
		*np = avcunit(s->p, s->e - s->p);
		*when = -1;
		s->p += *np;
		return 1;
	}
	if(s->i >= s->t->ns)
		return 0;
	m = &s->t->s[s->i];
	if(m->n > s->maxraw){
		s->maxraw = 2*m->n;
		free(s->raw);
		if((s->raw = malloc(s->maxraw)) == nil)
			sysfatal("malloc: %r");
	}
	if(pread(s->mp4->fd, s->raw, m->n, m->off) != m->n)
		return 0;
	s->nbuf = 0;
	if(s->i == 0)
		params(s);
	size = (s->t->conf[4] & 3) + 1;	/* of the length before a unit */
	e = s->raw+m->n;
	for(p = s->raw; e-p >= size; p += n){
		n = 0;
		for(i = 0; i < size; i++)
			n = n<<8 | *p++;
		if(n > e-p)
			n = e-p;
		add(s, p, n);
	}
	*pp = s->buf;
	*np = s->nbuf;
	*when = m->when;
	s->i++;
	return 1;
}

/* an MP4 file's frames a second, over all of it */
double
srcrate(Src *s)
{
	Mp4sample *m;
	vlong lo, hi;
	double r;
	int i;

	m = s->t->s;
	lo = hi = m->when;
	for(i = 1; i < s->t->ns; i++){
		if(m[i].when < lo)
			lo = m[i].when;
		if(m[i].when > hi)
			hi = m[i].when;
	}
	r = hi > lo? (s->t->ns-1)*1e9/(hi-lo): 25;
	return r < 1? 1: r > 240? 240: r;
}
