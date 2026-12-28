/*
 * tpm 2.0.  what is sealed hangs off a primary key that the chip
 * remakes from its own seed each time, so there is nothing to set up.
 */
#include <u.h>
#include <libc.h>
#include <mp.h>
#include <libsec.h>
#include <tpm.h>
#include "impl.h"

enum {
	Tnosess		= 0x8001,
	Tsess		= 0x8002,

	Cprimary	= 0x131,
	Cstartup	= 0x144,
	Cshutdown	= 0x145,
	Ccreate		= 0x153,
	Cload		= 0x157,
	Cunseal		= 0x15E,
	Cflush		= 0x165,
	Cgetcap		= 0x17A,

	Howner		= 0x40000001,
	Hpassword	= 0x40000009,

	Aecc		= 0x23,
	Akeyedhash	= 0x08,
	Asha256		= 0x0B,
	Aaes		= 0x06,
	Acfb		= 0x43,
	Anull		= 0x10,
	P256		= 3,

	/* object attributes */
	Fixedtpm	= 1<<1,
	Fixedparent	= 1<<4,
	Tpmmade		= 1<<5,
	Userauth	= 1<<6,
	Nolockout	= 1<<10,
	Restricted	= 1<<16,
	Decrypt		= 1<<17,

	/* properties */
	Pmaker		= 0x105,
	Pflags		= 0x200,
		Lockedout	= 1<<9,
	Pwrong		= 0x20E,
	Pmaxwrong	= 0x20F,
};

static int
fail20(ulong rc)
{
	if(rc == 0x921){
		werrstr("tpm locked after too many wrong pins");
		return -1;
	}
	if(rc != ~0 && (rc & 0x80))
		rc &= 0xBF;		/* drop which argument it was */
	switch(rc){
	case 0x8E:
	case 0xA2:
		werrstr("%s", Etpmpin);
		return -1;
	case 0x9F:
		werrstr("not sealed by this tpm");
		return -1;
	}
	return fail(rc);
}

/* self tests and the like make a command wait */
static ulong
rpc20(Tpm *t)
{
	uchar cmd[1024];
	ulong rc;
	int i, n;

	n = t->p - t->buf;
	memmove(cmd, t->buf, n);
	rc = ~0;
	for(i = 0; i < 100; i++){
		rc = rpc(t);
		if(rc != 0x922 && rc != 0x90A && rc != 0x908)
			break;
		sleep(50);
		t->p = t->buf;
		putn(t, cmd, n);
	}
	memset(cmd, 0, sizeof cmd);
	return rc;
}

/* authorize with a secret; nil for the empty one */
static void
putauth(Tpm *t, uchar *auth)
{
	int n;

	n = auth != nil? SHA2_256dlen: 0;
	put4(t, 9+n);
	put4(t, Hpassword);
	put2(t, 0);
	put1(t, 0);
	put2(t, n);
	putn(t, auth, n);
}

/* no outside info, no pcrs */
static void
putrest(Tpm *t)
{
	put2(t, 0);
	put4(t, 0);
}

static uchar*
pinauth(char *pin, uchar *d)
{
	if(pin == nil)
		return nil;
	sha2_256((uchar*)pin, strlen(pin), d, nil);
	return d;
}

static ulong
handle(Tpm *t)
{
	uchar *p;

	p = take(t, 4);
	return p != nil? get4(p): 0;
}

static ulong
getcap(Tpm *t, ulong prop, ulong *v)
{
	uchar *p;
	ulong rc;

	start(t, Tnosess, Cgetcap);
	put4(t, 6);
	put4(t, prop);
	put4(t, 1);
	rc = rpc20(t);
	/* more[1] cap[4] count[4] prop[4] value[4] */
	if(rc == 0 && v != nil){
		p = take(t, 17);
		*v = p != nil && get4(p+9) == prop? get4(p+13): 0;
	}
	return rc;
}

ulong
probe20(Tpm *t)
{
	return getcap(t, Pmaker, nil);
}

ulong
startup20(Tpm *t)
{
	start(t, Tnosess, Cstartup);
	put2(t, 0);
	return rpc20(t);
}

/*
 * leave the chip as before power off: if it loses power otherwise,
 * it takes that for a wrong pin.
 */
void
shutdown20(Tpm *t)
{
	start(t, Tnosess, Cshutdown);
	put2(t, 0);
	rpc20(t);
}

static void
flush(Tpm *t, ulong h)
{
	start(t, Tnosess, Cflush);
	put4(t, h);
	rpc20(t);
}

/* free the few slots for keys of what someone may have left there */
void
flush20(Tpm *t)
{
	int i;

	for(i = 0; i < 3; i++)
		flush(t, 0x80000000 + i);
}

static ulong
primary(Tpm *t, ulong *h)
{
	ulong rc;

	start(t, Tsess, Cprimary);
	put4(t, Howner);
	putauth(t, nil);
	/* no secret, no data */
	put2(t, 4);
	put4(t, 0);
	/* the usual storage key */
	put2(t, 26);
	put2(t, Aecc);
	put2(t, Asha256);
	put4(t, Fixedtpm|Fixedparent|Tpmmade|Userauth|Nolockout|Restricted|Decrypt);
	put2(t, 0);
	put2(t, Aaes);
	put2(t, 128);
	put2(t, Acfb);
	put2(t, Anull);
	put2(t, P256);
	put2(t, Anull);
	put4(t, 0);
	putrest(t);
	rc = rpc20(t);
	if(rc == 0)
		*h = handle(t);
	return rc;
}

int
seal20(Tpm *t, char *pin, void *data, int ndata, uchar *blob, int nblob)
{
	uchar d[SHA2_256dlen], *auth, *b;
	ulong rc, h;
	int n, na;

	if((rc = primary(t, &h)) != 0)
		return fail20(rc);
	auth = pinauth(pin, d);
	na = auth != nil? sizeof d: 0;

	start(t, Tsess, Ccreate);
	put4(t, h);
	putauth(t, nil);
	put2(t, 2+na+2+ndata);
	put2(t, na);
	putn(t, auth, na);
	put2(t, ndata);
	putn(t, data, ndata);
	put2(t, 14);
	put2(t, Akeyedhash);
	put2(t, Asha256);
	put4(t, Fixedtpm|Fixedparent|Userauth|(auth != nil? 0: Nolockout));
	put2(t, 0);
	put2(t, Anull);
	put2(t, 0);
	putrest(t);
	rc = rpc20(t);
	n = -1;
	if(rc != 0)
		fail20(rc);
	/* the private and public parts, each after its length */
	else if(take(t, 4) != nil && (b = take(t, 2)) != nil
	&& take(t, get2(b)) != nil && take(t, 2) != nil
	&& take(t, get2(t->p-2)) != nil){
		n = t->p - b;
		if(n > nblob){
			werrstr("no room for sealed data");
			n = -1;
		}else
			memmove(blob, b, n);
	}
	flush(t, h);
	memset(d, 0, sizeof d);
	return n;
}

int
unseal20(Tpm *t, char *pin, uchar *blob, int nblob, void *data, int ndata)
{
	uchar d[SHA2_256dlen], *p;
	ulong rc, h, key;
	int n;

	if((rc = primary(t, &h)) != 0)
		return fail20(rc);
	start(t, Tsess, Cload);
	put4(t, h);
	putauth(t, nil);
	putn(t, blob, nblob);
	rc = rpc20(t);
	key = rc == 0? handle(t): 0;
	flush(t, h);
	if(rc != 0){
		/* whatever it dislikes, it is in the blob */
		if(rc != ~0 && (rc & 0x80))
			rc = 0x9F;
		return fail20(rc);
	}

	start(t, Tsess, Cunseal);
	put4(t, key);
	putauth(t, pinauth(pin, d));
	memset(d, 0, sizeof d);
	rc = rpc20(t);
	n = -1;
	if(rc != 0)
		fail20(rc);
	else if(take(t, 4) != nil && (p = take(t, 2)) != nil && take(t, get2(p)) != nil){
		n = get2(p);
		if(n > ndata){
			werrstr("no room for unsealed data");
			n = -1;
		}else
			memmove(data, p+2, n);
	}
	flush(t, key);
	return n;
}

char*
state20(Tpm *t, char *s, char *e)
{
	ulong maker, flags, wrong, max;
	char m[5];

	if(getcap(t, Pmaker, &maker) != 0
	|| getcap(t, Pflags, &flags) != 0
	|| getcap(t, Pwrong, &wrong) != 0
	|| getcap(t, Pmaxwrong, &max) != 0)
		return seprint(s, e, "version 2.0\nstate not working\n");
	m[0] = maker>>24;
	m[1] = maker>>16;
	m[2] = maker>>8;
	m[3] = maker;
	m[4] = '\0';
	s = seprint(s, e, "version 2.0\nmaker %s\n", m);
	s = seprint(s, e, "state %s\n", (flags & Lockedout)? "locked": "ready");
	return seprint(s, e, "wrong pins %lud of %lud\n", wrong, max);
}
