/*
 * aacdec: AAC with ADTS headers on standard input to 16-bit stereo at
 * 44.1 kHz on standard output, by way of faad2 and audio/pcmconv, as
 * audio/mp3dec does for MP3. video plays an MP4 file's sound with it.
 *
 * APE, for faad2's sake.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <neaacdec.h>

enum {
	Header	= 7,		/* ADTS's */
	Maxframe	= 1<<13,
};

static unsigned char	buf[4*Maxframe];
static int	nbuf;
static int	conv = -1;	/* to pcmconv */

/* make buf hold n bytes, if there are so many left */
static int
fill(int n)
{
	int k;

	while(nbuf < n){
		k = read(0, buf+nbuf, sizeof buf - nbuf);
		if(k <= 0)
			return 0;
		nbuf += k;
	}
	return 1;
}

static void
drop(int n)
{
	nbuf -= n;
	memmove(buf, buf+n, nbuf);
}

/* the length of the frame at the start of buf; 0 if none starts there */
static int
framelen(void)
{
	int n;

	if(buf[0] != 0xFF || (buf[1] & 0xF6) != 0xF0)
		return 0;
	n = (buf[3]&3)<<11 | buf[4]<<3 | buf[5]>>5;
	return n < Header ? 0 : n;
}

static void
endconv(void)
{
	int status;

	if(conv < 0)
		return;
	close(conv);
	wait(&status);
	conv = -1;
}

static void
startconv(int rate, int chans)
{
	char fmt[32];
	int p[2];

	endconv();
	sprintf(fmt, "f32r%dc%d", rate, chans);
	if(pipe(p) < 0){
		perror("aacdec: pipe");
		exit(1);
	}
	switch(fork()){
	case -1:
		perror("aacdec: fork");
		exit(1);
	case 0:
		dup2(p[0], 0);
		close(p[0]);
		close(p[1]);
		execl("/bin/audio/pcmconv", "pcmconv", "-i", fmt, NULL);
		perror("aacdec: pcmconv");
		exit(1);
	}
	close(p[0]);
	conv = p[1];
}

/*
 * Faad2 mixes 5.1 channels to two with the centre and surrounds 3 dB
 * down, as is usual, and then all of it 9.9 dB down, for the loudest
 * possible case. Films then are very quiet, so that is undone here;
 * pcmconv clips the rare peak.
 */
static void
louder(float *p, int n)
{
	while(n-- > 0)
		*p++ *= 1 + 1.41421356 + 0.70710678;
}

static void
put(void *p, int n)
{
	if(write(conv, p, n) != n)
		exit(1);
}

int
main(void)
{
	NeAACDecHandle h;
	NeAACDecConfigurationPtr c;
	NeAACDecFrameInfo f;
	unsigned long rate;
	unsigned char chans;
	void *pcm;
	char *quiet;
	int n, mixed, started, held, nowrate, nowchans;

	h = NeAACDecOpen();
	c = NeAACDecGetCurrentConfiguration(h);
	c->outputFormat = FAAD_FMT_FLOAT;
	c->downMatrix = 1;
	NeAACDecSetConfiguration(h, c);

	started = held = 0;
	nowrate = nowchans = 0;
	while(fill(Header)){
		n = framelen();
		if(n == 0){
			drop(1);
			continue;
		}
		if(!fill(n))
			break;
		if(!started){
			if(NeAACDecInit(h, buf, n, &rate, &chans) < 0){
				drop(n);
				continue;
			}
			started = 1;
		}
		mixed = ((buf[2]&1)<<2 | buf[3]>>6) > 2;	/* the channels */
		pcm = NeAACDecDecode(h, &f, buf, n);
		drop(n);
		/*
		 * The first frame gives nothing, a damaged one neither: they
		 * are made up with silence, for what follows to be in time.
		 */
		if(f.error != 0 || f.samples == 0 || pcm == NULL){
			held++;
			continue;
		}
		if(conv < 0 || f.samplerate != nowrate || f.channels != nowchans){
			nowrate = f.samplerate;
			nowchans = f.channels;
			startconv(nowrate, nowchans);
		}
		n = f.samples*sizeof(float);
		if(held > 0){
			quiet = calloc(1, n);
			if(quiet == NULL)
				exit(1);
			for(; held > 0; held--)
				put(quiet, n);
			free(quiet);
		}
		if(mixed && nowchans == 2)
			louder(pcm, f.samples);
		put(pcm, n);
	}
	endconv();
	return 0;
}
