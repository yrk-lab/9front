/*
 * A film's sound, which also keeps the film's time. One process hands
 * the file's AAC frames to audio/aacdec, another copies what comes out
 * to /dev/audio: 16-bit stereo at 44.1 kHz. What is written less what
 * the device still holds is where the film is.
 */
#include <u.h>
#include <libc.h>
#include "mp4.h"
#include "sound.h"

enum {
	Rate	= 44100,
	Frame	= 4,		/* bytes */
	Block	= Rate/100*Frame,	/* 10 ms: soundtime is as fine as that */
};

static int	afd = -1;
static int	kid[3];		/* feeder, decoder, writer */
static vlong	written;	/* bytes; since the film's start */
static int	playing;	/* -1 it has ended */
static int	paused;

/* bytes that last t ns */
static vlong
bytes(vlong t)
{
	return (vlong)(t*(Rate/1e9))*Frame;
}

/*
 * The seven bytes ADTS puts before each frame of n bytes, from the
 * AudioSpecificConfig: 5 bits of object type, 4 of rate, 4 of channels.
 */
static int
adts(uchar *h, Mp4track *t, ulong n)
{
	int type, rate, chans;

	type = t->conf[0]>>3;
	rate = (t->conf[0]&7)<<1 | t->conf[1]>>7;
	chans = t->conf[1]>>3 & 15;
	if(type == 5 || type == 29)	/* SBR: the decoder finds it by itself */
		type = 2;
	n += 7;
	if(type < 1 || type > 4 || rate > 12 || n >= 1<<13)
		return -1;
	h[0] = 0xFF;
	h[1] = 0xF1;
	h[2] = (type-1)<<6 | rate<<2 | chans>>2;
	h[3] = chans<<6 | n>>11;
	h[4] = n>>3;
	h[5] = n<<5 | 0x1F;
	h[6] = 0xFC;
	return 0;
}

static void
feed(Mp4 *m, Mp4track *t, int fd)
{
	static uchar buf[1<<13];
	Mp4sample *s;

	for(s = t->s; s < t->s+t->ns; s++){
		if(adts(buf, t, s->n) < 0)
			continue;
		if(pread(m->fd, buf+7, s->n, s->off) != s->n
		|| write(fd, buf, s->n+7) != s->n+7)
			break;
	}
}

/* from is when the track starts: silence before, or less of it */
static void
play(int fd, vlong from)
{
	static uchar buf[Block];
	vlong skip;
	long n;

	for(skip = bytes(from); skip > 0; skip -= n){
		n = skip > Block? Block: skip;
		if(write(afd, buf, n) != n)
			return;
		written += n;
		playing = 1;
	}
	while((n = readn(fd, buf, Block)) > 0){
		if(skip < 0){
			skip += n;
			if(skip <= 0)
				continue;
			memmove(buf, buf+n-skip, skip);
			n = skip;
			skip = 0;
		}
		while(paused)
			sleep(10);
		if(write(afd, buf, n) != n)
			break;
		written += n;
		playing = 1;
	}
}

/* start the film's sound from its beginning, if it has any we can play */
void
soundstart(Mp4 *m)
{
	Mp4track *t;
	int in[2], out[2], i;

	soundstop();
	if(m == nil || (t = mp4track(m, "soun")) == nil || t->nconf < 2)
		return;
	if((afd = open("/dev/audio", OWRITE)) < 0)
		return;
	if(pipe(in) < 0 || pipe(out) < 0)
		sysfatal("pipe: %r");
	written = 0;
	playing = 0;
	paused = 0;
	if((kid[0] = rfork(RFPROC|RFMEM|RFFDG|RFNOWAIT)) == 0){
		close(in[0]);
		close(out[0]);
		close(out[1]);
		feed(m, t, in[1]);
		_exits(nil);
	}
	if((kid[1] = rfork(RFPROC|RFFDG|RFNOWAIT)) == 0){
		dup(in[0], 0);
		dup(out[1], 1);
		for(i = 3; i < 100; i++)
			close(i);
		execl("/bin/audio/aacdec", "aacdec", nil);
		fprint(2, "no sound: audio/aacdec: %r\n");
		_exits("exec");
	}
	if((kid[2] = rfork(RFPROC|RFMEM|RFFDG|RFNOWAIT)) == 0){
		close(in[0]);
		close(in[1]);
		close(out[1]);
		play(out[0], t->s[0].when);
		playing = -1;
		_exits(nil);
	}
	close(in[0]);
	close(in[1]);
	close(out[1]);
	close(out[0]);
	for(i = 0; i < 200 && playing == 0; i++)
		sleep(5);
}

vlong
soundtime(void)
{
	Dir *d;
	vlong n;

	if(playing <= 0 || paused || (d = dirfstat(afd)) == nil)
		return -1;
	n = written - d->length;
	free(d);
	return n < 0? 0: n*1000000000LL/(Rate*Frame);
}

void
soundpause(int on)
{
	paused = on;
}

void
soundstop(void)
{
	int i;

	for(i = 0; i < nelem(kid); i++)
		if(kid[i] > 0)
			postnote(PNPROC, kid[i], "kill");
	memset(kid, 0, sizeof kid);
	if(afd >= 0)
		close(afd);
	afd = -1;
	playing = 0;
}
