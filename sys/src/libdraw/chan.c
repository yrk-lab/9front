#include <u.h>
#include <libc.h>
#include <draw.h>

static char channames[] = "rgbkamxzus";
static char digits[] = "0123456789ABCDEF";

/* the bits of c's last channel; 0 for a width that means nothing */
int
chanbits(ulong c)
{
	int n;

	n = NBITS(c);
	if(n <= 8)
		return n;
	return n >= __WC(2) && n <= __WC(4) ? 8*(n&7) : 0;
}

/* colours of floats, which only programs draw */
int
isfloatchan(ulong c)
{
	return c == ABGR64 || c == ABGR128;
}

/* the types a descriptor uses, as a bit mask; 0 if it is malformed */
static int
chantypes(ulong c)
{
	int t, isfloat;

	isfloat = isfloatchan(c);
	for(t=0; c; c>>=8){
		if(TYPE(c) >= NChan || chanbits(c) == 0)
			return 0;
		if(chanbits(c) > 8 && TYPE(c) != CDepth && !isfloat)
			return 0;
		t |= 1<<TYPE(c);
	}
	return t;
}

/* colour, depth and plain bytes do not mix; x may pad any, and a stencil goes with depth */
static int
chanmixed(int t)
{
	t &= ~(1<<CIgnore);
	if((t>>CStencil & 1) && !(t>>CDepth & 1))
		return 1;
	return ((t & ((1<<CDepth)-1)) != 0) + (t>>CDepth & 1) + (t>>CBuf & 1) > 1;
}

static int
chandepth(ulong c)
{
	int n, t;

	t = chantypes(c);
	if(t == 0 || chanmixed(t))
		return 0;
	for(n=0; c; c>>=8)
		n += chanbits(c);
	if(n==0 || (n>8 && n%8) || (n<8 && 8%n))
		return 0;
	return n;
}

/* what draw refuses, as it is no colour or one of floats */
int
isbufchan(ulong c)
{
	return isfloatchan(c) || (chantypes(c) >> CDepth) != 0;
}

char*
chantostr(char *buf, ulong cc)
{
	ulong c, rc;
	char *p;

	if(chandepth(cc) == 0)
		return nil;

	/* reverse the channel descriptor so we can easily generate the string in the right order */
	rc = 0;
	for(c=cc; c; c>>=8){
		rc <<= 8;
		rc |= c&0xFF;
	}

	p = buf;
	for(c=rc; c; c>>=8) {
		*p++ = channames[TYPE(c)];
		*p++ = digits[NBITS(c)];
	}
	*p = 0;

	return buf;
}

/* avoid pulling in ctype when using with drawterm etc. */
static int
isspace(char c)
{
	return c==' ' || c== '\t' || c=='\r' || c=='\n';
}

ulong
strtochan(char *s)
{
	char *p, *q;
	ulong c;
	int usedt, t, n, d;

	c = 0;
	d = usedt = 0;
	p = s;
	while(*p && isspace(*p))
		p++;

	while(*p && !isspace(*p)){
		if((q = strchr(channames, p[0])) == nil) 
			return 0;
		t = q-channames;
		if(t != CIgnore && usedt & (1<<t))
			return 0;
		if(p[1] == 0 || (q = strchr(digits, p[1])) == nil)
			return 0;
		n = q-digits;
		d += chanbits(n);
		c = (c<<8) | __DC(t, n);
		p += 2;
		usedt |= 1<<t;
	}
	if(d==0 || (d>8 && d%8) || (d<8 && 8%d))
		return 0;
	if(chandepth(c) == 0)
		return 0;
	return c;
}

int
chantodepth(ulong c)
{
	return isbufchan(c) ? 0 : chandepth(c);
}

int
buftodepth(ulong c)
{
	return isbufchan(c) ? chandepth(c) : 0;
}
