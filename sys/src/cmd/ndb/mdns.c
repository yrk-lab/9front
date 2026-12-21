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

/*
 *  the responder (ndb/dns -m): answers for sysname.local and
 *  the reverse names of our addresses, after probing that the
 *  name is ours (rfc6762 8, 9).  names are kept as strings,
 *  as domain names may be collected between events.
 */
enum
{
	Hostttl=	120,
	Legacyttl=	10,
	Probewait=	250,
	Announcewait=	1000,
	Maxwait=	1000,	/* refresh check */

	Sprobe=	0,
	Sannounce,
	Sdone,
};

int	mdnsrefresh;

static struct {
	Lock;
	char	base[Domlen];	/* sysname */
	char	name[Domlen];	/* name.local we answer for */
	int	n;		/* renames */
	int	state;
	int	count;		/* sends in state */
	uvlong	next;		/* ms of next send */
	Ipifc	*ifcs;
	int	fd;
	int	ctl;
	int	refresh;
} me;

static void
revname(char *buf, int n, uchar *ip)
{
	char *p, *e;
	int i;

	if(isv4(ip)){
		snprint(buf, n, "%d.%d.%d.%d.in-addr.arpa",
			ip[15], ip[14], ip[13], ip[12]);
		return;
	}
	p = buf;
	e = buf + n;
	for(i = IPaddrlen-1; i >= 0; i--)
		p = seprint(p, e, "%x.%x.", ip[i]&0xf, ip[i]>>4);
	seprint(p, e, "ip6.arpa");
}

static Ipifc*
ifcof(Ipifc *ifcs, uchar *ip)
{
	Ipifc *ifc;
	Iplifc *lifc;

	for(ifc = ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(ipcmp(lifc->ip, ip) == 0)
				return ifc;
	return nil;
}

static RR*
mkrr(char *owner, int type, ulong ttl)
{
	RR *rp;

	rp = rralloc(type);
	rp->owner = dnlookup(owner, Cin, 1);
	rp->ttl = ttl;
	rp->expire = now + ttl;
	rp->db = 1;
	rp->auth = 1;
	return rp;
}

/*
 *  our records for name and type on interface ifc (all if nil),
 *  host address records first.  me must be locked.
 */
static RR*
ownrr(char *name, int type, Ipifc *ifc, ulong ttl)
{
	char buf[Domlen];
	Ipifc *i;
	Iplifc *lifc;
	RR *first, **l, *rp;
	int t;

	first = nil;
	l = &first;
	for(i = me.ifcs; i != nil; i = i->next){
		if(ifc != nil && i != ifc)
			continue;
		for(lifc = i->lifc; lifc != nil; lifc = lifc->next){
			if(!mdnsaddr(lifc))
				continue;
			t = isv4(lifc->ip)? Ta: Taaaa;
			rp = nil;
			if(cistrcmp(name, me.name) == 0){
				if(type == t || type == Tall){
					rp = mkrr(me.name, t, ttl);
					snprint(buf, sizeof buf, "%I", lifc->ip);
					rp->ip = dnlookup(buf, Cin, 1);
				}
			} else if(type == Tptr || type == Tall){
				revname(buf, sizeof buf, lifc->ip);
				if(cistrcmp(name, buf) == 0){
					rp = mkrr(buf, Tptr, ttl);
					rp->ptr = dnlookup(me.name, Cin, 1);
				}
			}
			if(rp != nil){
				*l = rp;
				l = &rp->next;
			}
		}
	}
	return first;
}

/*
 *  all our records on ifc: the name's addresses and their
 *  reverse names.
 */
static RR*
allrr(Ipifc *ifc, ulong ttl)
{
	char buf[Domlen];
	Iplifc *lifc;
	RR *first, **l;

	first = ownrr(me.name, Tall, ifc, ttl);
	for(l = &first; *l != nil; l = &(*l)->next)
		;
	for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
		if(!mdnsaddr(lifc))
			continue;
		revname(buf, sizeof buf, lifc->ip);
		*l = ownrr(buf, Tptr, ifc, ttl);
		while(*l != nil)
			l = &(*l)->next;
	}
	return first;
}

static void
setflush(RR *rp)
{
	for(; rp != nil; rp = rp->next)
		rp->cflush = 1;
}

/*
 *  our records for the resolver: the cache never holds them.
 */
RR*
mdnslocal(DN *dp, int type)
{
	RR *rp;

	if(me.ifcs == nil)
		return nil;
	lock(&me);
	rp = nil;
	if(me.state == Sdone)
		rp = ownrr(dp->name, type, nil, Hostttl);
	unlock(&me);
	return rp;
}

static void
mdnssend(DNSmsg *m, uchar *dst, int port, uchar *src)
{
	uchar *pkt;
	Udphdr *uh;
	int len;

	pkt = emalloc(Udphdrsize+Maxudp);
	uh = (Udphdr*)pkt;
	ipmove(uh->raddr, dst);
	if(src != nil && isv4(src) == isv4(dst)){
		ipmove(uh->laddr, src);
		ipmove(uh->ifcaddr, src);
	}
	hnputs(uh->rport, port);
	len = convDNS2M(m, pkt+Udphdrsize, Maxudp);
	if(write(me.fd, pkt, Udphdrsize+len) < 0)
		dnslog("mdns: send to %I: %r", dst);
	free(pkt);
}

/*
 *  send to the group on every interface: a probe (question
 *  with our records as authority) or an announcement.
 */
/*
 *  the first address of each family on ifc that speaks
 *  multicast dns: one send per interface and family.
 */
static int
firstaddr(Ipifc *ifc, Iplifc *lifc)
{
	Iplifc *l;

	for(l = ifc->lifc; l != lifc; l = l->next)
		if(mdnsaddr(l) && isv4(l->ip) == isv4(lifc->ip))
			return 0;
	return 1;
}

static void
mdnsall(int probe, ulong ttl)
{
	Ipifc *ifc;
	Iplifc *lifc;
	DNSmsg m;
	RR *rp;

	for(ifc = me.ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
			if(!mdnsaddr(lifc) || !firstaddr(ifc, lifc))
				continue;
			memset(&m, 0, sizeof m);
			rp = ownrr(me.name, Tall, ifc, ttl);
			if(rp == nil)
				continue;
			setflush(rp);
			if(probe){
				m.flags = Oquery;
				m.qd = rralloc(Tall);
				m.qd->owner = dnlookup(me.name, Cin, 1);
				m.qd->cflush = 1;	/* unicast reply */
				m.ns = rp;
				for(; rp != nil; rp = rp->next)
					rp->cflush = 0;
			} else {
				rrfreelist(rp);
				m.flags = Fresp|Fauth|Oquery;
				m.an = allrr(ifc, ttl);
				setflush(m.an);
			}
			mdnssend(&m, mdnsgroup(lifc->ip), Mdnsport, lifc->ip);
			freeanswers(&m);
		}
}

static void
setname(void)
{
	if(me.n == 0)
		snprint(me.name, sizeof me.name, "%s.local", me.base);
	else
		snprint(me.name, sizeof me.name, "%s-%d.local", me.base, me.n+1);
}

static void
startprobe(int wait)
{
	me.state = Sprobe;
	me.count = 0;
	me.next = timems() + wait;
}

/*
 *  another host has our name: take the next one (rfc6762 9)
 */
static void
conflict(RR *rp)
{
	lock(&me);
	dnslog("mdns: %s is taken by %R", me.name, rp);
	me.n++;
	setname();
	startprobe(0);
	unlock(&me);
}

static int
isours(RR *rp)
{
	Ipifc *ifc;
	Iplifc *lifc;
	uchar ip[IPaddrlen];

	if(rp->type != Ta && rp->type != Taaaa)
		return 1;
	if(parseip(ip, rp->ip->name) == -1)
		return 0;
	for(ifc = me.ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(ipcmp(ip, lifc->ip) == 0)
				return 1;
	return 0;
}

/*
 *  simultaneous probes (rfc6762 8.2): the host whose
 *  records sort later keeps the name; compare first records.
 */
static int
probelost(RR *theirs)
{
	RR *ours;
	uchar a[IPaddrlen], b[IPaddrlen];
	int lost;

	ours = ownrr(me.name, theirs->type, nil, Hostttl);
	lost = 0;
	if(ours != nil
	&& parseip(a, ours->ip->name) != -1
	&& parseip(b, theirs->ip->name) != -1)
		lost = memcmp(b, a, IPaddrlen) > 0;
	rrfreelist(ours);
	return lost;
}

static void
mdnsanswer(DNSmsg *m, Udphdr *uh)
{
	DNSmsg r;
	RR *q, *rp, **l, *ka;
	Ipifc *ifc;
	int legacy, unicast;
	ulong ttl;

	legacy = nhgets(uh->rport) != Mdnsport;
	unicast = legacy;
	ifc = ifcof(me.ifcs, uh->ifcaddr);
	ttl = legacy? Legacyttl: Hostttl;

	memset(&r, 0, sizeof r);
	l = &r.an;
	for(q = m->qd; q != nil; q = q->next){
		if(q->cflush)
			unicast = 1;
		*l = ownrr(q->owner->name, q->type, ifc, ttl);
		while(*l != nil){
			/* known-answer suppression (rfc6762 7.1) */
			for(ka = m->an; ka != nil; ka = ka->next)
				if(ka->owner == (*l)->owner && ka->type == (*l)->type
				&& ka->arg0 == (*l)->arg0 && ka->arg1 == (*l)->arg1
				&& ka->ttl >= ttl/2)
					break;
			if(ka != nil){
				rp = *l;
				*l = rp->next;
				rp->next = nil;
				rrfreelist(rp);
				continue;
			}
			if(!legacy)
				(*l)->cflush = 1;
			l = &(*l)->next;
		}
	}
	if(r.an == nil)
		return;
	r.flags = Fresp|Fauth|Oquery;
	if(legacy){
		r.id = m->id;
		r.qd = m->qd;
		m->qd = nil;
		for(q = r.qd; q != nil; q = q->next)
			q->cflush = 0;
	}
	if(unicast)
		mdnssend(&r, uh->raddr, nhgets(uh->rport), uh->ifcaddr);
	else
		mdnssend(&r, mdnsgroup(uh->ifcaddr), Mdnsport, uh->ifcaddr);
	freeanswers(&r);
}

static void
mdnsin(uchar *pkt, int n)
{
	Udphdr *uh;
	DNSmsg m;
	DN *dp;
	RR *rp;
	char *err;

	uh = (Udphdr*)pkt;
	if(!onlink(me.ifcs, uh->raddr) || ifcof(me.ifcs, uh->raddr) != nil)
		return;		/* not from the link, or our own */
	memset(&m, 0, sizeof m);
	err = convM2DNS(pkt+Udphdrsize, n-Udphdrsize, &m, nil);
	if(err != nil){
		free(err);
		freeanswers(&m);
		return;
	}
	dp = dnlookup(me.name, Cin, 1);
	if(m.flags & Fresp){
		for(rp = m.an; rp != nil; rp = rp->next)
			if(rp->owner == dp && rp->ttl > 0 && !isours(rp)){
				conflict(rp);
				break;
			}
	} else if((m.flags & Omask) == Oquery){
		lock(&me);
		if(me.state == Sprobe){
			for(rp = m.ns; rp != nil; rp = rp->next)
				if(rp->owner == dp && !isours(rp) && probelost(rp)){
					startprobe(1000);
					break;
				}
		} else
			mdnsanswer(&m, uh);
		unlock(&me);
	}
	freeanswers(&m);
}

static int
sameaddrs(Ipifc *a, Ipifc *b)
{
	Ipifc *ifc;
	Iplifc *lifc;
	int na, nb;

	na = nb = 0;
	for(ifc = a; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(mdnsaddr(lifc)){
				na++;
				if(ifcof(b, lifc->ip) == nil)
					return 0;
			}
	for(ifc = b; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(mdnsaddr(lifc))
				nb++;
	return na == nb;
}

/*
 *  goodbye (rfc6762 10.1) for the records of addresses
 *  that are gone.  me must be locked.
 */
static void
goodbye(Ipifc *ifcs)
{
	char buf[Domlen];
	Ipifc *ifc;
	Iplifc *lifc;
	DNSmsg m;
	RR *rp;

	for(ifc = me.ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
			if(!mdnsaddr(lifc) || ifcof(ifcs, lifc->ip) != nil)
				continue;
			memset(&m, 0, sizeof m);
			m.flags = Fresp|Fauth|Oquery;
			m.an = rp = mkrr(me.name, isv4(lifc->ip)? Ta: Taaaa, 0);
			snprint(buf, sizeof buf, "%I", lifc->ip);
			rp->ip = dnlookup(buf, Cin, 1);
			revname(buf, sizeof buf, lifc->ip);
			rp->next = mkrr(buf, Tptr, 0);
			rp->next->ptr = dnlookup(me.name, Cin, 1);
			mdnssend(&m, mdnsgroup(lifc->ip), Mdnsport, nil);
			freeanswers(&m);
		}
}

/*
 *  join the group on new addresses, say goodbye for the
 *  addresses that are gone and probe again.  me must be locked.
 */
static void
rescan(void)
{
	Ipifc *ifcs, *ifc;
	Iplifc *lifc;

	ifcs = readipifc(mntpt, nil, -1);
	if(sameaddrs(ifcs, me.ifcs)){
		freeifcs(ifcs);
		return;
	}
	if(me.state == Sdone)
		goodbye(ifcs);
	freeifcs(me.ifcs);
	me.ifcs = ifcs;
	for(ifc = ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(mdnsaddr(lifc))
				fprint(me.ctl, "addmulti %I %I", lifc->ip,
					mdnsgroup(lifc->ip));
	startprobe(nrand(Probewait));
}

static void
mdnstimer(void)
{
	lock(&me);
	if(me.refresh != mdnsrefresh){
		me.refresh = mdnsrefresh;
		rescan();
	}
	if(me.state != Sdone && (long)(me.next - timems()) <= 0){
		switch(me.state){
		case Sprobe:
			if(me.count < 3){
				mdnsall(1, Hostttl);
				me.count++;
				me.next += Probewait;
				break;
			}
			me.state = Sannounce;
			me.count = 0;
			/* fall through */
		case Sannounce:
			mdnsall(0, Hostttl);
			if(++me.count < 2)
				me.next = timems() + Announcewait;
			else {
				me.state = Sdone;
				dnslog("mdns: answering for %s", me.name);
			}
			break;
		}
	}
	unlock(&me);
}

static int
mdnsopen(void)
{
	char adir[NETPATHLEN], buf[NETPATHLEN];
	Ipifc *ifc;
	Iplifc *lifc;

	snprint(buf, sizeof buf, "%s/udp!*!%d", mntpt, Mdnsport);
	me.ctl = announce(buf, adir);
	if(me.ctl < 0)
		return -1;
	if(fprint(me.ctl, "headers") < 0 || fprint(me.ctl, "ttl 255") < 0)
		return -1;
	for(ifc = me.ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(mdnsaddr(lifc))
				fprint(me.ctl, "addmulti %I %I", lifc->ip,
					mdnsgroup(lifc->ip));
	snprint(buf, sizeof buf, "%s/data", adir);
	me.fd = open(buf, ORDWR|OCEXEC);
	return me.fd;
}

/*
 *  a process to answer on the local link
 */
void
mdnsserver(void)
{
	uchar *pkt;
	char *s;
	long ms;
	int n;
	Request req;

	switch(rfork(RFPROC|RFMEM|RFNOWAIT)){
	case -1:
		dnslog("mdns: can't fork: %r");
	default:
		return;
	case 0:
		break;
	}
	procsetname("mdns server");

	s = getenv("sysname");
	if(s == nil || *s == 0)
		s = estrdup(sysname());
	strecpy(me.base, me.base+sizeof me.base, s);
	free(s);
	setname();
	me.ifcs = readipifc(mntpt, nil, -1);
	me.refresh = mdnsrefresh;
	if(mdnsopen() < 0){
		dnslog("mdns: can't announce: %r");
		_exits(0);
	}
	startprobe(nrand(Probewait));

	pkt = emalloc(Udphdrsize+Maxudp);
	memset(&req, 0, sizeof req);
	for(;;){
		ms = Maxwait;
		if(me.state != Sdone && (long)(me.next - timems()) < ms)
			ms = (long)(me.next - nowms);
		n = 0;
		if(ms > 0){
			alarm(ms);
			n = read(me.fd, pkt, Udphdrsize+Maxudp);
			alarm(0);
		}
		getactivity(&req);
		req.aborttime = timems() + Maxreqtm;
		req.from = "mdns";
		if(n > Udphdrsize)
			mdnsin(pkt, n);
		mdnstimer();
		putactivity(&req);
	}
}
