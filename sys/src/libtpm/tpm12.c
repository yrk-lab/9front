/*
 * tpm 1.2.  what is sealed hangs off the storage root key, which
 * exists once someone has taken ownership; if nobody has, sealing does.
 */
#include <u.h>
#include <libc.h>
#include <mp.h>
#include <libsec.h>
#include <tpm.h>
#include "impl.h"

enum {
	Treq		= 0xC1,
	Tauth1		= 0xC2,
	Tauth2		= 0xC3,

	Coiap		= 0x0A,
	Cosap		= 0x0B,
	Ctakeowner	= 0x0D,
	Cseal		= 0x17,
	Cunseal		= 0x18,
	Cselftest	= 0x53,
	Cgetcap		= 0x65,
	Creadpubek	= 0x7C,
	Cstartup	= 0x99,

	Hsrk		= 0x40000000,

	Rauthfail	= 0x01,
	Rnosrk		= 0x12,
	Rauth2fail	= 0x1D,

	Eklen		= 2048/8,
};

typedef struct Sess Sess;
struct Sess
{
	ulong	h;
	uchar	even[SHA1dlen];		/* the chip's nonce */
};

/* the well-known secret, usual for the root key; also for no pin */
static uchar nosecret[SHA1dlen];

static int
fail12(ulong rc)
{
	switch(rc){
	case Rauth2fail:
		werrstr("%s", Etpmpin);
		break;
	case Rauthfail:
		werrstr("tpm belongs to another system");
		break;
	case 0x06:
	case 0x07:
		werrstr("tpm turned off in the bios");
		break;
	case 0x13:
	case 0x21:
		werrstr("not sealed by this tpm");
		break;
	case 0x23:
		werrstr("tpm has no endorsement key");
		break;
	case 0x803:
		werrstr("tpm locked after too many wrong pins");
		break;
	default:
		return fail(rc);
	}
	return -1;
}

/*
 * chips may want their self test finished first.  the sessions a
 * command names live on when it is refused for that.
 */
static ulong
rpc12(Tpm *t)
{
	uchar cmd[1536];
	ulong rc;
	int i, n;

	n = t->p - t->buf;
	memmove(cmd, t->buf, n);
	rc = ~0;
	for(i = 0; i < 100; i++){
		rc = rpc(t);
		if(rc == 0x801){
			start(t, Treq, Cselftest);
			rpc(t);
		}else if(rc != 0x800 && rc != 0x802)
			break;
		sleep(50);
		t->p = t->buf;
		putn(t, cmd, n);
	}
	memset(cmd, 0, sizeof cmd);
	return rc;
}

ulong
startup12(Tpm *t)
{
	start(t, Treq, Cstartup);
	put2(t, 1);
	return rpc12(t);
}

static ulong
oiap(Tpm *t, Sess *s)
{
	uchar *p;
	ulong rc;

	start(t, Treq, Coiap);
	if((rc = rpc12(t)) != 0)
		return rc;
	if((p = take(t, 4+SHA1dlen)) == nil)
		return ~0;
	s->h = get4(p);
	memmove(s->even, p+4, SHA1dlen);
	return 0;
}

/* a session for the root key that can carry a new secret; key authorizes in it */
static ulong
osap(Tpm *t, Sess *s, uchar *key)
{
	uchar odd[SHA1dlen], *p;
	DigestState *ds;
	ulong rc;

	genrandom(odd, sizeof odd);
	start(t, Treq, Cosap);
	put2(t, 4);
	put4(t, Hsrk);
	putn(t, odd, sizeof odd);
	if((rc = rpc12(t)) != 0)
		return rc;
	if((p = take(t, 4+2*SHA1dlen)) == nil)
		return ~0;
	s->h = get4(p);
	memmove(s->even, p+4, SHA1dlen);
	ds = hmac_sha1(p+4+SHA1dlen, SHA1dlen, nosecret, SHA1dlen, nil, nil);
	hmac_sha1(odd, sizeof odd, nosecret, SHA1dlen, key, ds);
	return 0;
}

/* digest of what is authorized: the command code and everything past the key handle */
static void
cmddigest(Tpm *t, uchar *args, uchar *d)
{
	DigestState *ds;

	ds = sha1(t->buf+6, 4, nil, nil);
	sha1(args, t->p-args, d, ds);
}

/* prove that key is known, in a session that ends with the command */
static void
putauth(Tpm *t, Sess *s, uchar *key, uchar *digest)
{
	uchar m[3*SHA1dlen+1], mac[SHA1dlen];

	memmove(m, digest, SHA1dlen);
	memmove(m+SHA1dlen, s->even, SHA1dlen);
	genrandom(m+2*SHA1dlen, SHA1dlen);
	m[3*SHA1dlen] = 0;
	hmac_sha1(m, sizeof m, key, SHA1dlen, mac, nil);

	put4(t, s->h);
	putn(t, m+2*SHA1dlen, SHA1dlen+1);
	putn(t, mac, sizeof mac);
}

static void
mask(uchar *p, int n, uchar *seed, int nseed)
{
	uchar c[4], d[SHA1dlen];
	DigestState *ds;
	int i;

	memset(c, 0, sizeof c);
	for(i = 0; i < n; i++){
		if(i % SHA1dlen == 0){
			ds = sha1(seed, nseed, nil, nil);
			sha1(c, sizeof c, d, ds);
			c[3]++;
		}
		p[i] ^= d[i % SHA1dlen];
	}
}

/* encrypt a secret to the chip: rsa, oaep padding with sha1 */
static void
putsecret(Tpm *t, RSApub *ek, uchar *secret)
{
	uchar m[Eklen], *seed, *db;
	mpint *b;
	int ndb;

	memset(m, 0, sizeof m);
	seed = m+1;
	db = seed+SHA1dlen;
	ndb = m+sizeof m-db;
	genrandom(seed, SHA1dlen);
	sha1((uchar*)"TCPA", 4, db, nil);
	db[ndb-SHA1dlen-1] = 1;
	memmove(db+ndb-SHA1dlen, secret, SHA1dlen);
	mask(db, ndb, seed, SHA1dlen);
	mask(seed, SHA1dlen, db, ndb);

	b = betomp(m, sizeof m, nil);
	b = rsaencrypt(ek, b, b);
	put4(t, Eklen);
	mptober(b, t->p, Eklen);
	t->p += Eklen;
	mpfree(b);
	memset(m, 0, sizeof m);
}

/*
 * an owner's secret is needed for nothing here, and the bios can
 * clear the chip without it, so make one up and forget it.
 */
static ulong
takeowner(Tpm *t)
{
	uchar owner[SHA1dlen], d[SHA1dlen], *p, *args;
	RSApub *ek;
	ulong rc;
	Sess s;

	genrandom(owner, sizeof owner);
	start(t, Treq, Creadpubek);
	putn(t, owner, sizeof owner);		/* any nonce */
	if((rc = rpc12(t)) != 0)
		return rc;
	/* algorithm[4] encoding[2] signing[2] nparms[4] parms[] nkey[4] key[] */
	if((p = take(t, 12)) == nil || take(t, get4(p+8)) == nil
	|| (p = take(t, 4)) == nil)
		return ~0;
	if(get4(p) != Eklen){
		werrstr("odd tpm endorsement key");
		return ~0;
	}
	if((p = take(t, Eklen)) == nil)
		return ~0;
	ek = rsapuballoc();
	ek->n = betomp(p, Eklen, nil);
	ek->ek = uitomp(0x10001, nil);

	genrandom(owner, sizeof owner);
	if((rc = oiap(t, &s)) != 0)
		goto Out;
	start(t, Tauth1, Ctakeowner);
	args = t->p;
	put2(t, 5);
	putsecret(t, ek, owner);
	putsecret(t, ek, nosecret);
	/* the root key wanted: version 1.1, storage, rsa, oaep, no signing */
	put4(t, 0x01010000);
	put2(t, 0x11);
	put4(t, 0);
	put1(t, 1);
	put4(t, 1);
	put2(t, 3);
	put2(t, 1);
	put4(t, 12);
	put4(t, 2048);
	put4(t, 2);
	put4(t, 0);
	put4(t, 0);
	put4(t, 0);
	put4(t, 0);
	cmddigest(t, args, d);
	putauth(t, &s, owner, d);
	rc = rpc12(t);
Out:
	memset(owner, 0, sizeof owner);
	rsapubfree(ek);
	return rc;
}

static uchar*
pinauth(char *pin, uchar *d)
{
	if(pin == nil)
		return nosecret;
	sha1((uchar*)pin, strlen(pin), d, nil);
	return d;
}

int
seal12(Tpm *t, char *pin, void *data, int ndata, uchar *blob, int nblob)
{
	uchar d[SHA1dlen], enc[SHA1dlen], key[SHA1dlen], *auth, *args, *b;
	DigestState *ds;
	ulong rc;
	Sess s;
	int i, n;

	rc = osap(t, &s, key);
	if(rc == Rnosrk){
		if((rc = takeowner(t)) == 0)
			rc = osap(t, &s, key);
	}
	if(rc != 0)
		return fail12(rc);

	auth = pinauth(pin, d);
	ds = sha1(key, sizeof key, nil, nil);
	sha1(s.even, sizeof s.even, enc, ds);
	for(i = 0; i < SHA1dlen; i++)
		enc[i] ^= auth[i];

	start(t, Tauth1, Cseal);
	put4(t, Hsrk);
	args = t->p;
	putn(t, enc, sizeof enc);
	put4(t, 0);		/* no pcrs */
	put4(t, ndata);
	putn(t, data, ndata);
	cmddigest(t, args, d);
	putauth(t, &s, key, d);
	memset(key, 0, sizeof key);
	if((rc = rpc12(t)) != 0)
		return fail12(rc);

	/* version[4] npcr[4] pcr[] ndata[4] data[] */
	if((b = take(t, 8)) == nil || take(t, get4(b+4)) == nil
	|| take(t, 4) == nil || take(t, get4(t->p-4)) == nil)
		return -1;
	n = t->p - b;
	if(n > nblob){
		werrstr("no room for sealed data");
		return -1;
	}
	memmove(blob, b, n);
	return n;
}

int
unseal12(Tpm *t, char *pin, uchar *blob, int nblob, void *data, int ndata)
{
	uchar d[SHA1dlen], digest[SHA1dlen], *args, *p;
	Sess s1, s2;
	ulong rc;
	int n;

	if((rc = oiap(t, &s1)) != 0 || (rc = oiap(t, &s2)) != 0)
		return fail12(rc);
	start(t, Tauth2, Cunseal);
	put4(t, Hsrk);
	args = t->p;
	putn(t, blob, nblob);
	cmddigest(t, args, digest);
	putauth(t, &s1, nosecret, digest);
	putauth(t, &s2, pinauth(pin, d), digest);
	memset(d, 0, sizeof d);
	rc = rpc12(t);
	if(rc == Rnosrk)
		rc = 0x21;
	if(rc != 0)
		return fail12(rc);
	if((p = take(t, 4)) == nil || take(t, get4(p)) == nil)
		return -1;
	n = get4(p);
	if(n > ndata){
		werrstr("no room for unsealed data");
		return -1;
	}
	memmove(data, p+4, n);
	return n;
}

static uchar*
getcap(Tpm *t, ulong cap, ulong sub, int n)
{
	uchar *p;

	start(t, Treq, Cgetcap);
	put4(t, cap);
	put4(t, 4);
	put4(t, sub);
	if(rpc12(t) != 0 || (p = take(t, 4)) == nil || get4(p) < n)
		return nil;
	return take(t, n);
}

char*
state12(Tpm *t, char *s, char *e)
{
	uchar *p;
	char *st;

	s = seprint(s, e, "version 1.2\n");
	if((p = getcap(t, 5, 0x103, 4)) != nil)
		s = seprint(s, e, "maker %.4s\n", (char*)p);
	/* tag[2] disabled ownable deactivated ... */
	st = "ready";
	if((p = getcap(t, 4, 0x108, 5)) == nil)
		st = "not working";
	else if(p[2])
		st = "disabled in the bios";
	else if(p[4])
		st = "inactive in the bios";
	else if((p = getcap(t, 5, 0x111, 1)) == nil || p[0] == 0)
		st = "ready, not used yet";
	return seprint(s, e, "state %s\n", st);
}
