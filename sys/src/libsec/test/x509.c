#include <u.h>
#include <libc.h>
#include <mp.h>
#include <libsec.h>

/* X509verifychain and oktrust, on certificates good from 2020 to 2090 */

static char root[] =
	"MIIBJzCBz6ADAgECAghCXCrQ71+C6TAKBggqhkjOPQQDAjAPMQ0wCwYDVQQDDARy"
	"b290MCAXDTIwMDEwMTAwMDAwMFoYDzIwOTAwMTAxMDAwMDAwWjAPMQ0wCwYDVQQD"
	"DARyb290MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEeYWukmvqJeDYXDOCU7/V"
	"TC9uaBZVSur8FjhpNoGJR2eCotMDeMoiw53VZwzsvvAdTcHixgn1YMTpYGT1kl8I"
	"C6MTMBEwDwYDVR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAgNHADBEAiBrg/sKPF7d"
	"Rny/o43bTznNQDzHHExCusP4s+PKNZ91ywIgNigTyqyVxzvig3FLLhl2SBXL6tmR"
	"m7EXyItxUW9kHDU=";

static char ca[] =
	"MIIBKjCB0KADAgECAghlURD38QiYBjAKBggqhkjOPQQDAjAPMQ0wCwYDVQQDDARy"
	"b290MCAXDTIwMDEwMTAwMDAwMFoYDzIwOTAwMTAxMDAwMDAwWjANMQswCQYDVQQD"
	"DAJjYTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABHL2kya7iJRAgF9yNL+s0nLy"
	"8G+WxlehBjPZM94EYBckSGcSIjCpv9s62BtJQGGOwtM48UnY1Y9vo5bzBMW+Rtmj"
	"FjAUMBIGA1UdEwEB/wQIMAYBAf8CAQAwCgYIKoZIzj0EAwIDSQAwRgIhANbXQQ/8"
	"vmctdqJtVE1sI0YnOwf01ZnhYLndzujf92JhAiEAmxqcK7hGRXRdXDlr4lnF4rTI"
	"Z16fAbG34RqQywPj+sQ=";

static char server[] =
	"MIIBTTCB9KADAgECAgh0XXLIdedzzTAKBggqhkjOPQQDAjANMQswCQYDVQQDDAJj"
	"YTAgFw0yMDAxMDEwMDAwMDBaGA8yMDkwMDEwMTAwMDAwMFowDDEKMAgGA1UEAwwB"
	"czBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABA11vnR2yUbuWHDGbNSr8WOVuFjN"
	"83XIs4HXWb+dC11Ep9kLHpi/WYdTUFiFBb3DE0YV4OeLht2fIhX2lBG1VmWjPTA7"
	"MDkGA1UdEQQyMDCCCWdvb2QudGVzdIILKi53aWxkLnRlc3SHBAoAAAGHECABDbgA"
	"AAAAAAAAAAAAAAEwCgYIKoZIzj0EAwIDSAAwRQIhAMkpLfwJI1cZTPVWp6DkF+27"
	"xG5XDK9B9HrbFc064kKXAiBLcUF6LRgw67/hm+aBVo8PHE0o/ike/UpSj4DkBs8R"
	"fQ==";

static char expired[] =
	"MIIBTDCB8qADAgECAghkwlenQjPzfTAKBggqhkjOPQQDAjANMQswCQYDVQQDDAJj"
	"YTAeFw0yMDAxMDEwMDAwMDBaFw0yMTAxMDEwMDAwMDBaMAwxCjAIBgNVBAMMAXMw"
	"WTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAQNdb50dslG7lhwxmzUq/FjlbhYzfN1"
	"yLOB11m/nQtdRKfZCx6Yv1mHU1BYhQW9wxNGFeDni4bdnyIV9pQRtVZloz0wOzA5"
	"BgNVHREEMjAwgglnb29kLnRlc3SCCyoud2lsZC50ZXN0hwQKAAABhxAgAQ24AAAA"
	"AAAAAAAAAAABMAoGCCqGSM49BAMCA0kAMEYCIQCz6e2H5imWH9oqRqZ86AvqyLbb"
	"xeSp+yzBOjkzsyLiZAIhAIZM4MB5o85g2NGgPzjkYDPQLCEEk470bx+56/ShmzsE";

static char future[] =
	"MIIBUDCB9qADAgECAggonsXExMq2yTAKBggqhkjOPQQDAjANMQswCQYDVQQDDAJj"
	"YTAiGA8yMDg5MDEwMTAwMDAwMFoYDzIwOTAwMTAxMDAwMDAwWjAMMQowCAYDVQQD"
	"DAFzMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEDXW+dHbJRu5YcMZs1KvxY5W4"
	"WM3zdcizgddZv50LXUSn2QsemL9Zh1NQWIUFvcMTRhXg54uG3Z8iFfaUEbVWZaM9"
	"MDswOQYDVR0RBDIwMIIJZ29vZC50ZXN0ggsqLndpbGQudGVzdIcECgAAAYcQIAEN"
	"uAAAAAAAAAAAAAAAATAKBggqhkjOPQQDAgNJADBGAiEAvtLrULTYiSzwX9gT6i0n"
	"Yb/GdwLu1V1/1vlYVymnGFcCIQDv6LWg6Q0o2j8pL0quU36BJK56DinBqdiBSRYC"
	"EQdi2A==";

static char client[] =
	"MIIBYjCCAQmgAwIBAgIIGvm+vrWHgg4wCgYIKoZIzj0EAwIwDTELMAkGA1UEAwwC"
	"Y2EwIBcNMjAwMTAxMDAwMDAwWhgPMjA5MDAxMDEwMDAwMDBaMAwxCjAIBgNVBAMM"
	"AXMwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAQNdb50dslG7lhwxmzUq/FjlbhY"
	"zfN1yLOB11m/nQtdRKfZCx6Yv1mHU1BYhQW9wxNGFeDni4bdnyIV9pQRtVZlo1Iw"
	"UDA5BgNVHREEMjAwgglnb29kLnRlc3SCCyoud2lsZC50ZXN0hwQKAAABhxAgAQ24"
	"AAAAAAAAAAAAAAABMBMGA1UdJQQMMAoGCCsGAQUFBwMCMAoGCCqGSM49BAMCA0cA"
	"MEQCIHDQJhyD8c1pd5biFFS3q//IIUh9F9Czi9UXCcibN71uAiA34+xGCAzkMSUE"
	"aLRnCGJ7KFZS1ow5vrZYm09cJgftYw==";

static char forged[] =
	"MIIBTTCB9KADAgECAghZJhfpiIngnzAKBggqhkjOPQQDAjANMQswCQYDVQQDDAJj"
	"YTAgFw0yMDAxMDEwMDAwMDBaGA8yMDkwMDEwMTAwMDAwMFowDDEKMAgGA1UEAwwB"
	"czBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABA11vnR2yUbuWHDGbNSr8WOVuFjN"
	"83XIs4HXWb+dC11Ep9kLHpi/WYdTUFiFBb3DE0YV4OeLht2fIhX2lBG1VmWjPTA7"
	"MDkGA1UdEQQyMDCCCWdvb2QudGVzdIILKi53aWxkLnRlc3SHBAoAAAGHECABDbgA"
	"AAAAAAAAAAAAAAEwCgYIKoZIzj0EAwIDSAAwRQIgYFRf3sMrg9tka1hcWdHKwd77"
	"Uenq8/zjAckd3KDPlc4CIQD6SX9iw6K6H8auFJEWlAIwafWDQBh3Bon3vZu7QB+V"
	"2g==";

static char below[] =
	"MIIBSzCB86ADAgECAghyOsIG2Pl+ZzAKBggqhkjOPQQDAjAMMQowCAYDVQQDDAFz"
	"MCAXDTIwMDEwMTAwMDAwMFoYDzIwOTAwMTAxMDAwMDAwWjAMMQowCAYDVQQDDAFz"
	"MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEkbVPyUySCLarjkGEFYyf4sqXKP8x"
	"9CbjNZLSLdm4sLK9PYOljKx4qnzUIaOBZIaHHz90PSXtNK67ROcWXLTLBaM9MDsw"
	"OQYDVR0RBDIwMIIJZ29vZC50ZXN0ggsqLndpbGQudGVzdIcECgAAAYcQIAENuAAA"
	"AAAAAAAAAAAAATAKBggqhkjOPQQDAgNHADBEAiA1+5E9RhISb2F3xkgupUGxomt+"
	"WfsiuQKsA0YNxHHQIQIgKxgr7bpCu6ODfcT+pjyt670GW/WwrP7x9V0J6waafiM=";

static char deepca[] =
	"MIIBJjCBzaADAgECAghI8/grZLgMgzAKBggqhkjOPQQDAjANMQswCQYDVQQDDAJj"
	"YTAgFw0yMDAxMDEwMDAwMDBaGA8yMDkwMDEwMTAwMDAwMFowDzENMAsGA1UEAwwE"
	"ZGVlcDBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABM+a2Q+NpTXjF8L1qJNTaAh/"
	"XkebCCmla3ndwSMyVTuJoJs4+wJ67eHcZUUNJdZrxmLd52NQSqn36Dk1IxUlc3Cj"
	"EzARMA8GA1UdEwEB/wQFMAMBAf8wCgYIKoZIzj0EAwIDSAAwRQIgLA5esZABeOVX"
	"I0hf6YhpQWK4wfk6mlAotkDWbLoL6PcCIQCXBMI/iDBMuEhNtYOQBWJc0eLfmC/F"
	"9ZsgsFAhlKFkSg==";

static char deep[] =
	"MIIBTzCB9qADAgECAghUp6/qlWhkAjAKBggqhkjOPQQDAjAPMQ0wCwYDVQQDDARk"
	"ZWVwMCAXDTIwMDEwMTAwMDAwMFoYDzIwOTAwMTAxMDAwMDAwWjAMMQowCAYDVQQD"
	"DAFzMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEDXW+dHbJRu5YcMZs1KvxY5W4"
	"WM3zdcizgddZv50LXUSn2QsemL9Zh1NQWIUFvcMTRhXg54uG3Z8iFfaUEbVWZaM9"
	"MDswOQYDVR0RBDIwMIIJZ29vZC50ZXN0ggsqLndpbGQudGVzdIcECgAAAYcQIAEN"
	"uAAAAAAAAAAAAAAAATAKBggqhkjOPQQDAgNIADBFAiBZBqnuWx+dQM4nawH7CcBj"
	"/pGoJ7hRrciR+xoMQRV1rAIhAPHqS2KmnCHUc90gvHij5Q/e+luFnsFfoFBdD7Qg"
	"U4IZ";

static char narrowca[] =
	"MIIBcTCCARigAwIBAgIISgtG1moFcaEwCgYIKoZIzj0EAwIwDzENMAsGA1UEAwwE"
	"cm9vdDAgFw0yMDAxMDEwMDAwMDBaGA8yMDkwMDEwMTAwMDAwMFowETEPMA0GA1UE"
	"AwwGbmFycm93MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEz5rZD42lNeMXwvWo"
	"k1NoCH9eR5sIKaVred3BIzJVO4mgmzj7Anrt4dxlRQ0l1mvGYt3nY1BKqffoOTUj"
	"FSVzcKNaMFgwDwYDVR0TAQH/BAUwAwEB/zBFBgNVHR4BAf8EOzA5oCYwC4IJZ29v"
	"ZC50ZXN0MAuCCXdpbGQudGVzdDAKhwgKAAAA/wAAAKEPMA2CC2Iud2lsZC50ZXN0"
	"MAoGCCqGSM49BAMCA0cAMEQCIGEWcPn8sLrodAz+52xZKNT3ElvS7OxHzCjB6Kqr"
	"hlH7AiBHkNDRD+TR7tgW93TFnNH3d+ZovT9E52xVWfrKUQSY3g==";

static char narrow[] =
	"MIIBXTCCAQSgAwIBAgIIC8MnrPe4LeAwCgYIKoZIzj0EAwIwETEPMA0GA1UEAwwG"
	"bmFycm93MCAXDTIwMDEwMTAwMDAwMFoYDzIwOTAwMTAxMDAwMDAwWjAMMQowCAYD"
	"VQQDDAFzMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEDXW+dHbJRu5YcMZs1Kvx"
	"Y5W4WM3zdcizgddZv50LXUSn2QsemL9Zh1NQWIUFvcMTRhXg54uG3Z8iFfaUEbVW"
	"ZaNJMEcwRQYDVR0RBD4wPIIJZ29vZC50ZXN0ggsqLndpbGQudGVzdIcECgAAAYcQ"
	"IAENuAAAAAAAAAAAAAAAAYIKb3RoZXIudGVzdDAKBggqhkjOPQQDAgNHADBEAiBU"
	"YnqvNsFEgx+mau3VUgAhC/eqiZ82kMqwcRNRKRxt8wIgO729qY/eVfyFGKHQO6/M"
	"LW7PcjDEjeo1WixaWonDNKI=";

static char big[] =
	"MIICGTCCAb+gAwIBAgIIHVBFyZ80/GUwCgYIKoZIzj0EAwIwDTELMAkGA1UEAwwC"
	"Y2EwIBcNMjAwMTAxMDAwMDAwWhgPMjA5MDAxMDEwMDAwMDBaMAwxCjAIBgNVBAMM"
	"AXMwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQDUUzGcI8qpAl3fFINO"
	"mf4wk08sdXYiudowgloCLXE/1aMA+StXywfJkPsymapVyLqwiBSpVC+HpyOT4T1d"
	"gFc/qfJSMdAxkWIbkuilH4LHHjC6T2hDEPs9cKhyjTt+ZVJZxAT1L7qAVA2OvElZ"
	"Q6G0XUWtafkPc76S8t5EUzHAwIsxSYitYSyz5bVXlVUpPUcIdrrHMN+0XgEPUbmg"
	"QNji0MOS+VWy/PE9wE0DXuPgPooH+K44O+g3+Jreys1J8fewN04gSmRMB32jIY45"
	"Wx5fix2QfbOvN+ZrqSLgoGeEzNu1fHis0yH+C+QH/ywkaw5+Oik396XJUM7fhMKL"
	"afalAgMBAAGjPTA7MDkGA1UdEQQyMDCCCWdvb2QudGVzdIILKi53aWxkLnRlc3SH"
	"BAoAAAGHECABDbgAAAAAAAAAAAAAAAEwCgYIKoZIzj0EAwIDSAAwRQIgFcBwoi8n"
	"zCoYCP+4BdPeFRZwW66b1cfsTHiGOO5mjBgCIQD/z0XM3v43HZsm0l+RPvBZaYKS"
	"CDToyKUAy7faZ0odfg==";

static char small[] =
	"MIIBlTCCATugAwIBAgIIC8EvEKUX9mgwCgYIKoZIzj0EAwIwDTELMAkGA1UEAwwC"
	"Y2EwIBcNMjAwMTAxMDAwMDAwWhgPMjA5MDAxMDEwMDAwMDBaMAwxCjAIBgNVBAMM"
	"AXMwgZ8wDQYJKoZIhvcNAQEBBQADgY0AMIGJAoGBAK/dukNZsFeUGRirAgGU/P7M"
	"ZttRw4TJWfLllusHL6Fs0MPCdwVUdDBAii/hS6OJ5rz6K7NZyE6rPezJFSDxbhzO"
	"W1SXhpXWNNwmCl+tda4KnD05MR913L1rX9R2Y6l7XqBA/E1BMjNhIo2WtigctXqk"
	"WS4DXUEbwrtuNk+waMubAgMBAAGjPTA7MDkGA1UdEQQyMDCCCWdvb2QudGVzdIIL"
	"Ki53aWxkLnRlc3SHBAoAAAGHECABDbgAAAAAAAAAAAAAAAEwCgYIKoZIzj0EAwID"
	"SAAwRQIgJ+p8LzpkFm+dJyoIOduhHITckjYaWnXLsAVps229D7oCIQCUs+qmrMIv"
	"gHNer16l7MVckOBuk2f49byJlpOgwjqksw==";

static struct {
	char	*host;
	int	ok;
	char	*chain[5];
} tests[] = {
	{"good.test", 1, {server, ca}},
	{"GOOD.test.", 1, {server, ca}},
	{"good.test", 1, {server, client, deepca, ca, root}},
	{"a.wild.test", 1, {server, ca}},
	{"10.0.0.1", 1, {server, ca}},
	{"2001:db8::1", 1, {server, ca}},
	{"2001:DB8:0:0:0:0:0:1", 1, {server, ca}},
	{"", 0, {server, ca}},
	{nil, 0, {server, ca}},
	{"other.test", 0, {server, ca}},
	{"xgood.test", 0, {server, ca}},
	{"a.good.test", 0, {server, ca}},
	{"wild.test", 0, {server, ca}},
	{".wild.test", 0, {server, ca}},
	{"a.b.wild.test", 0, {server, ca}},
	{"10.0.0.2", 0, {server, ca}},
	{"10.0.0.1.", 1, {server, ca}},
	{"012.0.0.1", 0, {server, ca}},
	{"010.0.0.1", 0, {server, ca}},
	{"2001:db8::1:0", 0, {server, ca}},
	{"::ffff:10.0.0.1", 0, {server, ca}},
	{"good.test", 0, {server}},
	{"good.test", 0, {ca, server}},
	{"good.test", 0, {expired, ca}},
	{"good.test", 0, {future, ca}},
	{"good.test", 0, {client, ca}},
	{"good.test", 0, {forged, ca}},
	{"good.test", 0, {below, server, ca}},
	{"good.test", 0, {deep, deepca, ca}},
	{"good.test", 1, {big, ca}},
	{"good.test", 0, {small, ca}},
	{"good.test", 1, {narrow, narrowca}},
	{"a.wild.test", 1, {narrow, narrowca}},
	{"10.0.0.1", 1, {narrow, narrowca}},
	{"b.wild.test", 0, {narrow, narrowca}},
	{"other.test", 0, {narrow, narrowca}},
	{"2001:db8::1", 0, {narrow, narrowca}},
};

static PEMChain*
mkchain(char **s, int n)
{
	PEMChain *p;
	int len;

	if(n == 0 || *s == nil)
		return nil;
	len = strlen(*s);
	p = mallocz(sizeof *p, 1);
	p->pem = malloc(len);
	p->pemlen = dec64(p->pem, len, *s, len);
	p->next = mkchain(s+1, n-1);
	return p;
}

/* does inittrust, given these, trust chain for host? */
static int
trusts(char *ca, PEMChain *ok, PEMChain *bad, PEMChain *chain, char *host)
{
	static char *name[] = {"ca", "ok", "bad"};
	char file[3][32];
	uchar hash[SHA2_256dlen];
	int fd[3], i, r;
	Trust *t;

	for(i = 0; i < 3; i++){
		snprint(file[i], sizeof file[i], "/tmp/x509.%d.%s", getpid(), name[i]);
		if((fd[i] = create(file[i], OWRITE|ORCLOSE, 0600)) < 0)
			sysfatal("create: %r");
	}
	fprint(fd[0], "-----BEGIN CERTIFICATE-----\n%s\n-----END CERTIFICATE-----\n", ca);
	if(ok != nil){
		sha2_256(ok->pem, ok->pemlen, hash, nil);
		fprint(fd[1], "x509 sha256=%.*H\n", sizeof hash, hash);
	}
	if(bad != nil){
		X509digestSPKI(bad->pem, bad->pemlen, sha2_256, hash);
		fprint(fd[2], "x509 sha256=%.*H\n", sizeof hash, hash);
	}
	if((t = inittrust(file[0], file[1], file[2])) == nil)
		sysfatal("inittrust: %r");
	r = oktrust(chain, host, t);
	freetrust(t);
	for(i = 0; i < 3; i++)
		close(fd[i]);
	return r;
}

void
main(void)
{
	PEMChain *roots, *chain;
	char *s, *err;
	int i, n;

	fmtinstall('H', encodefmt);
	s = root;
	roots = mkchain(&s, 1);
	for(i = 0; i < nelem(tests); i++){
		chain = mkchain(tests[i].chain, nelem(tests[i].chain));
		err = X509verifychain(chain, roots, tests[i].host);
		if((err == nil) != tests[i].ok)
			sysfatal("test %d, %s: %s", i, tests[i].host, err);
		if(X509verifychain(chain, nil, tests[i].host) == nil)
			sysfatal("test %d: good without a root", i);

		/* nor is it good with a bit changed */
		n = chain->pemlen/2 + i;
		chain->pem[n] ^= 1;
		if(X509verifychain(chain, roots, tests[i].host) == nil)
			sysfatal("test %d: good with byte %d changed", i, n);
		freecertchain(chain);
	}

	chain = mkchain(tests[0].chain, 2);
	if(!trusts(root, nil, nil, chain, "good.test"))
		sysfatal("not trusted: %r");
	if(trusts(root, nil, nil, chain, "other.test"))
		sysfatal("trusted for another name");
	if(trusts(small, nil, nil, chain, "good.test"))
		sysfatal("trusted with an unrelated root");
	if(!trusts(small, chain, nil, chain, "other.test"))
		sysfatal("listed as ok, but: %r");
	if(trusts(small, chain->next, nil, chain, "good.test"))
		sysfatal("trusted with only its CA listed as ok");
	if(trusts(root, chain, chain, chain, "good.test"))
		sysfatal("trusted, but listed as bad");
	if(trusts(root, nil, chain->next, chain, "good.test"))
		sysfatal("trusted, but its CA is listed as bad");
	if(trusts(root, nil, roots, chain, "good.test"))
		sysfatal("trusted, but the root is listed as bad");
	exits(nil);
}
