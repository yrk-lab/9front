/*
 * multicast dns (rfc6762) on the local link: names under .local
 * and link-local reverse names.
 */
#include <u.h>
#include <libc.h>
#include <ip.h>
#include "dns.h"

enum
{
	Mdnsport=	5353,
	Mdnswait=	1000,	/* ms to collect answers per send */
	Mdnssends=	2,
};

static uchar v4group[IPaddrlen] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 224, 0, 0, 251
};
static uchar v6group[IPaddrlen] = {
	0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xfb
};

static uchar v6loop[IPaddrlen] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1
};

static char *mdnszones[] = {
	"local",
	"254.169.in-addr.arpa",
	"8.e.f.ip6.arpa",
	"9.e.f.ip6.arpa",
	"a.e.f.ip6.arpa",
	"b.e.f.ip6.arpa",
};

/*
 *  is name looked up with multicast dns?
 */
int
mdnsname(char *name)
{
	int i, n, l;

	n = strlen(name);
	if(n > 0 && name[n-1] == '.')
		n--;
	for(i = 0; i < nelem(mdnszones); i++){
		l = strlen(mdnszones[i]);
		if(n < l || cistrncmp(name+n-l, mdnszones[i], l) != 0)
			continue;
		if(n == l || name[n-l-1] == '.')
			return 1;
	}
	return 0;
}

static int
isloopback(uchar *ip)
{
	return isv4(ip) && ip[IPv4off] == 127
		|| ipcmp(ip, IPnoaddr) == 0
		|| ipcmp(ip, v6loop) == 0;
}

static int
islinklocal6(uchar *ip)
{
	return ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80;
}

/*
 *  the addresses that speak multicast dns: ipv4 and ipv6
 *  link-local addresses of each interface but the loopback.
 */
static int
mdnsaddr(Iplifc *lifc)
{
	if(isloopback(lifc->ip))
		return 0;
	return isv4(lifc->ip) || islinklocal6(lifc->ip);
}

static uchar*
mdnsgroup(uchar *ip)
{
	return isv4(ip)? v4group: v6group;
}

static void
freeifcs(Ipifc *ifc)
{
	Ipifc *nifc;
	Iplifc *lifc, *nlifc;

	for(; ifc != nil; ifc = nifc){
		nifc = ifc->next;
		for(lifc = ifc->lifc; lifc != nil; lifc = nlifc){
			nlifc = lifc->next;
			free(lifc);
		}
		free(ifc);
	}
}

/*
 *  is ip on the link of one of our addresses?
 */
static int
onlink(Ipifc *ifcs, uchar *ip)
{
	Ipifc *ifc;
	Iplifc *lifc;
	uchar net[IPaddrlen];

	if(!isv4(ip) && islinklocal6(ip))
		return 1;
	for(ifc = ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
			maskip(ip, lifc->mask, net);
			if(ipcmp(net, lifc->net) == 0)
				return 1;
		}
	return 0;
}

/*
 *  a udp port in headers mode that has joined the group
 *  on every multicast dns address.
 */
static int
mdnsport(char *port, Ipifc *ifcs)
{
	char adir[NETPATHLEN], buf[NETPATHLEN];
	Ipifc *ifc;
	Iplifc *lifc;
	int fd, ctl, n;

	snprint(buf, sizeof buf, "%s/udp!*!%s", mntpt, port);
	ctl = announce(buf, adir);
	if(ctl < 0)
		return -1;
	if(fprint(ctl, "headers") < 0){
		close(ctl);
		return -1;
	}
	n = 0;
	for(ifc = ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
			if(!mdnsaddr(lifc))
				continue;
			if(fprint(ctl, "addmulti %I %I", lifc->ip,
			    mdnsgroup(lifc->ip)) < 0){
				dnslog("mdns: addmulti %I: %r", lifc->ip);
				continue;
			}
			n++;
		}
	snprint(buf, sizeof buf, "%s/data", adir);
	fd = -1;
	if(n > 0)
		fd = open(buf, ORDWR|OCEXEC);
	close(ctl);
	return fd;
}

/*
 *  one-shot query (rfc6762 5.1): ask the group from an
 *  ephemeral port on every interface and collect the answers,
 *  which responders send by unicast.  the answers go into
 *  the cache; the caller looks there.
 */
void
mdnsquery(DN *dp, int type, Request *req)
{
	uchar *pkt;
	Udphdr *uh;
	Ipifc *ifcs, *ifc;
	Iplifc *lifc;
	int fd, len, n, got, send;
	ushort id;
	long ms;
	uvlong endms;
	char *err;
	DNSmsg m;
	RR *rp;

	slave(req);
	if(!req->isslave && strcmp(req->from, "9p") == 0)
		return;

	ifcs = readipifc(mntpt, nil, -1);
	fd = mdnsport("0", ifcs);
	if(fd < 0){
		dnslog("%d: mdns: no port for %s: %r", req->id, dp->name);
		freeifcs(ifcs);
		return;
	}
	pkt = emalloc(Udphdrsize+Maxudp);
	uh = (Udphdr*)pkt;
	id = rand();
	len = mkreq(dp, type, pkt, Oquery, id);

	got = 0;
	for(send = 0; send < Mdnssends && !got; send++){
		for(ifc = ifcs; ifc != nil; ifc = ifc->next)
			for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
				if(!mdnsaddr(lifc))
					continue;
				memset(uh, 0, Udphdrsize);
				ipmove(uh->raddr, mdnsgroup(lifc->ip));
				ipmove(uh->laddr, lifc->ip);
				ipmove(uh->ifcaddr, lifc->ip);
				hnputs(uh->rport, Mdnsport);
				logrequest(req->id, 0, "send", uh->raddr,
					"mdns", dp->name, type);
				if(write(fd, pkt, Udphdrsize+len) < 0)
					dnslog("%d: mdns: send %I: %r",
						req->id, lifc->ip);
			}

		endms = timems() + Mdnswait;
		for(;;){
			ms = (long)(endms - timems());
			if(ms < 1)
				break;
			alarm(ms);
			n = read(fd, pkt, Udphdrsize+Maxudp);
			alarm(0);
			if(n <= Udphdrsize)
				break;
			if(!onlink(ifcs, uh->raddr))
				continue;
			memset(&m, 0, sizeof m);
			err = convM2DNS(pkt+Udphdrsize, n-Udphdrsize, &m, nil);
			if(err != nil){
				dnslog("%d: mdns: input err from %I: %s",
					req->id, uh->raddr, err);
				free(err);
				freeanswers(&m);
				continue;
			}
			logreply(req->id, "rcvd", uh->raddr, &m);
			if((m.flags & Fresp) == 0 || m.id != id){
				freeanswers(&m);
				continue;
			}
			for(rp = m.an; rp != nil; rp = rp->next)
				if(rp->owner == dp
				&& (type == Tall || rp->type == type))
					got = 1;
			rrattach(m.an, Authoritative);
			m.an = nil;
			rrattach(m.ar, Notauthoritative);
			m.ar = nil;
			freeanswers(&m);
			/* shared records come from many responders */
			if(got && type != Tptr && type != Tall)
				break;
		}
	}
	free(pkt);
	close(fd);
	freeifcs(ifcs);
}
