/*
 * A sequence parameter set of H.264 (7.3.2.1.1, E.1.1) changed so
 * that the firmware's decoder gives each frame as soon as it is
 * decoded, and all of it: the stream says that no frame is reordered
 * and that nothing is cropped. Otherwise it holds frames back for as
 * long as the level allows. The one who shows them knows the order.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

typedef struct Bits Bits;
struct Bits
{
	uchar	*p;
	int	i, n;	/* bits: the next, and how many */
	int	bad;
};

enum {
	Maxsps	= 1024,		/* bytes; one with all its lists has less than 700 */
};

static ulong
get(Bits *b, int n)
{
	ulong v;

	for(v = 0; n > 0; n--){
		if(b->i >= b->n){
			b->bad = 1;
			return 0;
		}
		v = v<<1 | b->p[b->i>>3]>>(7 - (b->i&7)) & 1;
		b->i++;
	}
	return v;
}

static ulong
ue(Bits *b)
{
	int n;

	for(n = 0; get(b, 1) == 0; n++)
		if(b->bad || n == 31){
			b->bad = 1;
			return 0;
		}
	return (1UL<<n) - 1 + get(b, n);
}

static void
put(Bits *b, ulong v, int n)
{
	while(--n >= 0){
		if(b->i >= b->n){
			b->bad = 1;
			return;
		}
		if(b->i%8 == 0)
			b->p[b->i/8] = 0;
		b->p[b->i/8] |= (v>>n & 1) << 7-b->i%8;
		b->i++;
	}
}

static void
putue(Bits *b, ulong v)
{
	int n;

	v++;
	for(n = 0; v>>n > 1; n++)
		;
	put(b, 0, n);
	put(b, v, n+1);
}

/* what was read of b since bit i, to o */
static void
copy(Bits *o, Bits *b, int i)
{
	Bits r;

	r = *b;
	for(r.i = i; r.i < b->i; )
		put(o, get(&r, 1), 1);
}

static void
lists(Bits *b, int n)
{
	int i, j, last, next, d;
	ulong v;

	for(i = 0; i < n; i++){
		if(!get(b, 1))
			continue;
		last = next = 8;
		for(j = 0; j < (i < 6 ? 16 : 64) && next != 0; j++){
			v = ue(b);
			d = v & 1 ? v/2 + 1 : -(int)(v/2);
			next = last + d & 255;
			if(next != 0)
				last = next;
		}
	}
}

static void
hrd(Bits *b)
{
	int n;

	n = ue(b);
	get(b, 8);
	for(; n >= 0 && !b->bad; n--){
		ue(b);
		ue(b);
		get(b, 1);
	}
	get(b, 20);
}

/* the usability information, as far as its bitstream restriction */
static void
vui(Bits *b)
{
	int nal, vcl;

	if(get(b, 1) && get(b, 8) == 255)	/* aspect ratio */
		get(b, 32);
	if(get(b, 1))		/* overscan */
		get(b, 1);
	if(get(b, 1)){		/* video signal type */
		get(b, 4);
		if(get(b, 1))
			get(b, 24);
	}
	if(get(b, 1)){		/* chroma location */
		ue(b);
		ue(b);
	}
	if(get(b, 1)){		/* timing */
		get(b, 32);
		get(b, 32);
		get(b, 1);
	}
	if(nal = get(b, 1))
		hrd(b);
	if(vcl = get(b, 1))
		hrd(b);
	if(nal || vcl)
		get(b, 1);
	get(b, 1);
}

/*
 * The NAL unit p of n bytes, header byte first, changed, to d: its new
 * size, or 0 if it does not fit in max or makes no sense
 */
int
vcsps(uchar *d, int max, uchar *p, int n)
{
	uchar in[Maxsps], out[Maxsps+16];
	Bits b, o;
	int i, k, zeros, profile, nref;

	if(n < 5 || n > Maxsps)
		return 0;
	/* without the bytes that keep start codes out */
	zeros = 0;
	k = 0;
	for(i = 1; i < n; i++){
		if(zeros >= 2 && p[i] == 3){
			zeros = 0;
			continue;
		}
		zeros = p[i] == 0 ? zeros+1 : 0;
		in[k++] = p[i];
	}
	b.p = in;
	b.i = 0;
	b.n = k*8;
	b.bad = 0;
	o.p = out;
	o.i = 0;
	o.n = sizeof(out)*8;
	o.bad = 0;

	profile = get(&b, 8);
	get(&b, 16);
	ue(&b);
	switch(profile){
	case 100: case 110: case 122: case 244: case 44:
	case 83: case 86: case 118: case 128:
		if(ue(&b) == 3)
			return 0;
		ue(&b);
		ue(&b);
		get(&b, 1);
		if(get(&b, 1))
			lists(&b, 8);
	}
	ue(&b);
	i = ue(&b);		/* the kind of order count */
	if(i == 0)
		ue(&b);
	else if(i == 1){
		get(&b, 1);
		ue(&b);
		ue(&b);
		for(i = ue(&b); i > 0 && !b.bad; i--)
			ue(&b);
	}
	nref = ue(&b);
	get(&b, 1);
	ue(&b);
	ue(&b);
	if(!get(&b, 1))
		get(&b, 1);
	get(&b, 1);
	copy(&o, &b, 0);

	if(get(&b, 1))
		for(i = 0; i < 4; i++)
			ue(&b);
	put(&o, 0, 1);		/* no cropping */

	put(&o, 1, 1);
	if(get(&b, 1)){
		i = b.i;
		vui(&b);
		copy(&o, &b, i);
	}else
		put(&o, 0, 8);	/* nothing vui() reads: 5 flags, 2 hrds, 1 */
	if(b.bad || nref > 16)
		return 0;
	put(&o, 1, 1);
	put(&o, 1, 1);		/* vectors may leave the picture */
	putue(&o, 0);		/* any size of picture and macroblock */
	putue(&o, 0);
	putue(&o, 15);
	putue(&o, 15);
	putue(&o, 0);		/* frames reordered, */
	putue(&o, nref);	/* and kept */
	put(&o, 1, 1);
	put(&o, 0, -o.i & 7);
	if(o.bad)
		return 0;

	k = o.i/8;
	zeros = 0;
	n = 0;
	if(max < 1)
		return 0;
	d[n++] = p[0];
	for(i = 0; i < k; i++){
		if(n+2 > max)
			return 0;
		if(zeros >= 2 && out[i] <= 3){
			d[n++] = 3;
			zeros = 0;
		}
		d[n++] = out[i];
		zeros = out[i] == 0 ? zeros+1 : 0;
	}
	return n;
}
