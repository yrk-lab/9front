/*
 * talk to the tpm behind tpm(3): what both versions share
 */
#include <u.h>
#include <libc.h>
#include <tpm.h>
#include "impl.h"

char Etpmpin[] = "wrong tpm pin";

/* begin a command */
void
start(Tpm *t, int tag, ulong code)
{
	t->p = t->buf;
	put2(t, tag);
	put4(t, 0);		/* length, in rpc */
	put4(t, code);
}

void
put1(Tpm *t, int v)
{
	*t->p++ = v;
}

void
put2(Tpm *t, int v)
{
	put1(t, v>>8);
	put1(t, v);
}

void
put4(Tpm *t, ulong v)
{
	put2(t, v>>16);
	put2(t, v);
}

void
putn(Tpm *t, void *a, int n)
{
	memmove(t->p, a, n);
	t->p += n;
}

/*
 * send the command and wait for its reply; returns the tpm's
 * result code, 0 for success, ~0 with errstr set if there was none.
 */
ulong
rpc(Tpm *t)
{
	int n;

	n = t->p - t->buf;
	t->p = t->buf+2;
	put4(t, n);
	if(write(t->fd, t->buf, n) != n)
		return ~0;
	n = read(t->fd, t->buf, sizeof t->buf);
	if(n < 0)
		return ~0;
	if(n < 10){
		werrstr("short reply from tpm");
		return ~0;
	}
	t->p = t->buf+10;
	t->ep = t->buf+n;
	return get4(t->buf+6);
}

/* the next n bytes of the reply, nil if it hasn't as many */
uchar*
take(Tpm *t, int n)
{
	uchar *p;

	if(n < 0 || n > t->ep - t->p){
		werrstr("short reply from tpm");
		return nil;
	}
	p = t->p;
	t->p += n;
	return p;
}

/* set errstr from a result code */
int
fail(ulong rc)
{
	if(rc != ~0)
		werrstr("tpm error %#lux", rc);
	return -1;
}

Tpm*
tpmopen(void)
{
	char err[ERRMAX];
	ulong rc;
	Tpm *t;
	int i;

	t = mallocz(sizeof *t, 1);
	if(t == nil)
		return nil;
	/* only one can have it at a time */
	for(i = 0; (t->fd = open("#T/tpm", ORDWR|OCEXEC)) < 0; i++){
		rerrstr(err, sizeof err);
		if(i >= 300 || strstr(err, "in use") == nil){
			free(t);
			return nil;
		}
		sleep(100);
	}

	/* a 1.2 chip refuses, in its own format */
	rc = probe20(t);
	if(rc != ~0){
		t->vers = 20;
		if(get2(t->buf) == 0xC4)
			t->vers = 12;
		if(t->vers == 12 && rc == 0x26)
			rc = startup12(t);
		else if(t->vers == 20 && rc == 0x100)
			rc = startup20(t);
		else
			rc = 0;
	}
	if(rc != 0){
		fail(rc);
		close(t->fd);
		free(t);
		return nil;
	}
	if(t->vers == 20)
		flush20(t);
	return t;
}

void
tpmclose(Tpm *t)
{
	if(t == nil)
		return;
	if(t->vers == 20)
		shutdown20(t);
	close(t->fd);
	memset(t, 0, sizeof *t);
	free(t);
}

int
tpmseal(Tpm *t, char *pin, void *data, int ndata, uchar *blob, int nblob)
{
	if(ndata < 1 || ndata > Tpmmaxdata){
		werrstr("bad length to seal");
		return -1;
	}
	if(pin != nil && *pin == '\0')
		pin = nil;
	if(t->vers == 12)
		return seal12(t, pin, data, ndata, blob, nblob);
	return seal20(t, pin, data, ndata, blob, nblob);
}

int
tpmunseal(Tpm *t, char *pin, uchar *blob, int nblob, void *data, int ndata)
{
	if(nblob < 8 || nblob > 1024){
		werrstr("bad sealed data");
		return -1;
	}
	if(pin != nil && *pin == '\0')
		pin = nil;
	if(t->vers == 12)
		return unseal12(t, pin, blob, nblob, data, ndata);
	return unseal20(t, pin, blob, nblob, data, ndata);
}

char*
tpmstate(Tpm *t, char *s, char *e)
{
	if(t->vers == 12)
		return state12(t, s, e);
	return state20(t, s, e);
}
