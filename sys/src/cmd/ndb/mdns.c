/*
 * multicast dns (rfc6762) on the local link: names under .local
 * and link-local reverse names.
 */
#include <u.h>
#include <libc.h>
#include <ip.h>
#include <bio.h>
#include <ndb.h>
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
			if(ms < 1 || ms > Mdnswait)	/* or the clock was set */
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
			mdnsattach(m.an);
			m.an = nil;
			mdnsattach(m.ar);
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
	Svcttl=	4500,	/* records without host names */
	Legacyttl=	10,
	Svccheck=	10*1000,	/* ms between looks at listeners */
	Maxsvc=	16,
	Probewait=	250,
	Announcewait=	1000,
	Maxwait=	1000,	/* refresh check */

	Sprobe=	0,
	Sannounce,
	Sdone,
};

int	mdnsrefresh;

/*
 *  a dns-sd service (rfc6763): an ndb tcp service named by
 *  mdns= in our entry, published while its port listens,
 *  and _workstation._tcp, always published, as avahi does.
 */
typedef struct Svc Svc;
struct Svc
{
	char	name[32];	/* ssh */
	char	tag[24];	/* after the host in the instance name */
	int	port;
	int	fixed;		/* published without a listener */
	int	up;
};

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
	Svc	svc[Maxsvc];
	int	nsvc;
	uvlong	svcnext;	/* ms of next look at listeners */
} me;

static char metaname[] = "_services._dns-sd._udp.local";

static int	readstr(char*, char*, int);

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
static ulong
svcttl(ulong ttl)
{
	return ttl == Hostttl? Svcttl: ttl;
}

static void
svcnames(Svc *s, char *stype, char *inst)
{
	char host[Domlen], *p;

	strecpy(host, host+sizeof host, me.name);
	if((p = strrchr(host, '.')) != nil)
		*p = 0;
	snprint(stype, Domlen, "_%s._tcp.local", s->name);
	snprint(inst, Domlen, "%s%s.%s", host, s->tag, stype);
}

/*
 *  the records of our listening services for name and type
 */
static RR*
svcrr(char *name, int type, ulong ttl)
{
	char stype[Domlen], inst[Domlen];
	RR *first, **l, *rp;
	Txt *t;
	Svc *s;
	int i;

	first = nil;
	l = &first;
	for(i = 0; i < me.nsvc; i++){
		s = &me.svc[i];
		if(!s->up)
			continue;
		svcnames(s, stype, inst);
		if(cistrcmp(name, metaname) == 0 && (type == Tptr || type == Tall)){
			*l = rp = mkrr(metaname, Tptr, svcttl(ttl));
			rp->ptr = dnlookup(stype, Cin, 1);
			l = &rp->next;
		}
		if(cistrcmp(name, stype) == 0 && (type == Tptr || type == Tall)){
			*l = rp = mkrr(stype, Tptr, svcttl(ttl));
			rp->ptr = dnlookup(inst, Cin, 1);
			l = &rp->next;
		}
		if(cistrcmp(name, inst) != 0)
			continue;
		if(type == Tsrv || type == Tall){
			*l = rp = mkrr(inst, Tsrv, ttl);
			rp->host = dnlookup(me.name, Cin, 1);
			rp->port = s->port;
			l = &rp->next;
		}
		if(type == Ttxt || type == Tall){
			*l = rp = mkrr(inst, Ttxt, svcttl(ttl));
			t = emalloc(sizeof *t);
			t->data = emalloc(1);
			t->dlen = 0;
			rp->txt = t;
			l = &rp->next;
		}
	}
	return first;
}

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
	*l = svcrr(name, type, ttl);
	return first;
}

/*
 *  all records of the listening services
 */
static RR*
svcall(ulong ttl)
{
	char stype[Domlen], inst[Domlen];
	RR *first, **l;
	int i;

	first = nil;
	l = &first;
	for(i = 0; i < me.nsvc; i++){
		if(!me.svc[i].up)
			continue;
		svcnames(&me.svc[i], stype, inst);
		*l = svcrr(stype, Tptr, ttl);
		while(*l != nil)
			l = &(*l)->next;
		*l = svcrr(inst, Tall, ttl);
		while(*l != nil)
			l = &(*l)->next;
	}
	if(first != nil){
		*l = svcrr(metaname, Tptr, ttl);
	}
	return first;
}

/*
 *  all our records on ifc: the name's addresses, their
 *  reverse names and the services.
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
	*l = svcall(ttl);
	return first;
}

/*
 *  shared records (rfc6762 2) have many owners: the
 *  service pointers.  the rest are ours alone.
 */
static int
isshared(RR *rp)
{
	return rp->type == Tptr && rp->owner->name[0] == '_';
}

static void
setflush(RR *rp)
{
	for(; rp != nil; rp = rp->next)
		rp->cflush = !isshared(rp);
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

static int
inlist(RR *l, RR *rp)
{
	for(; l != nil; l = l->next)
		if(l->owner == rp->owner && l->type == rp->type
		&& l->arg0 == rp->arg0 && l->arg1 == rp->arg1)
			return 1;
	return 0;
}

/*
 *  add records in more to *l that are not in have or *l
 */
static void
addnew(RR **l, RR *have, RR *more)
{
	RR *rp;

	for(; more != nil; more = rp){
		rp = more->next;
		more->next = nil;
		if(inlist(have, more) || inlist(*l, more)){
			rrfreelist(more);
			continue;
		}
		while(*l != nil)
			l = &(*l)->next;
		*l = more;
	}
}

/*
 *  make the answer to query m in r; return the address and port
 *  to send it to, or 0 for none.  me must be locked.
 */
static int
mdnsanswer(DNSmsg *m, Udphdr *uh, DNSmsg *r, uchar *dst, int *port)
{
	RR *q, *rp, **l, *ka;
	Ipifc *ifc;
	int legacy, unicast;
	ulong ttl;

	legacy = nhgets(uh->rport) != Mdnsport;
	unicast = legacy;
	ifc = ifcof(me.ifcs, uh->ifcaddr);
	ttl = legacy? Legacyttl: Hostttl;

	memset(r, 0, sizeof *r);
	l = &r->an;
	for(q = m->qd; q != nil; q = q->next){
		if(q->cflush)
			unicast = 1;
		*l = ownrr(q->owner->name, q->type, ifc, ttl);
		while(*l != nil){
			/* known-answer suppression (rfc6762 7.1) */
			for(ka = m->an; ka != nil; ka = ka->next)
				if(inlist(ka, *l) && ka->ttl >= (*l)->ttl/2)
					break;
			if(ka != nil){
				rp = *l;
				*l = rp->next;
				rp->next = nil;
				rrfreelist(rp);
				continue;
			}
			l = &(*l)->next;
		}
	}
	if(r->an == nil)
		return 0;

	/* additional records (rfc6763 12) */
	for(rp = r->an; rp != nil; rp = rp->next){
		if(isshared(rp) && rp->ptr->name[0] != '_')
			addnew(&r->ar, r->an, ownrr(rp->ptr->name, Tall, ifc, ttl));
		if(rp->type == Tsrv)
			addnew(&r->ar, r->an, ownrr(me.name, Tall, ifc, ttl));
	}
	for(rp = r->ar; rp != nil; rp = rp->next)
		if(rp->type == Tsrv)
			addnew(&r->ar, r->an, ownrr(me.name, Tall, ifc, ttl));

	r->flags = Fresp|Fauth|Oquery;
	if(legacy){
		r->id = m->id;
		r->qd = m->qd;
		m->qd = nil;
		for(q = r->qd; q != nil; q = q->next)
			q->cflush = 0;
	} else {
		setflush(r->an);
		setflush(r->ar);
	}
	if(unicast){
		ipmove(dst, uh->raddr);
		*port = nhgets(uh->rport);
	} else {
		ipmove(dst, mdnsgroup(uh->ifcaddr));
		*port = Mdnsport;
	}
	return 1;
}

static void
mdnsin(uchar *pkt, int n)
{
	Udphdr *uh;
	DNSmsg m, r;
	DN *dp;
	RR *rp;
	char *err;
	uchar dst[IPaddrlen];
	int send, port;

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
		/* what others announce and answer (rfc6762 10) */
		mdnsattach(m.an);
		m.an = nil;
		mdnsattach(m.ar);
		m.ar = nil;
	} else if((m.flags & Omask) == Oquery){
		send = 0;
		lock(&me);
		if(me.state == Sprobe){
			for(rp = m.ns; rp != nil; rp = rp->next)
				if(rp->owner == dp && !isours(rp) && probelost(rp)){
					startprobe(1000);
					break;
				}
		} else
			send = mdnsanswer(&m, uh, &r, dst, &port);
		unlock(&me);
		if(send){
			/* shared answers wait for others' (rfc6762 6) */
			for(rp = r.an; rp != nil; rp = rp->next)
				if(isshared(rp)){
					sleep(20 + nrand(100));
					break;
				}
			mdnssend(&r, dst, port, uh->ifcaddr);
			freeanswers(&r);
		}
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

/*
 *  " [mac]" of our first ethernet, the tag of avahi's
 *  workstation instance names.  me must be locked.
 */
static int
etheraddr(char *tag, int n)
{
	char buf[Domlen];
	uchar ea[6];
	Ipifc *ifc;

	for(ifc = me.ifcs; ifc != nil; ifc = ifc->next){
		if(ifc->lifc == nil)
			continue;
		snprint(buf, sizeof buf, "%s/addr", ifc->dev);
		if(readstr(buf, buf, sizeof buf) < 12 || parseether(ea, buf) < 0)
			continue;
		snprint(tag, n, " [%.2x:%.2x:%.2x:%.2x:%.2x:%.2x]",
			ea[0], ea[1], ea[2], ea[3], ea[4], ea[5]);
		return 0;
	}
	return -1;
}

/*
 *  the services named by mdns= in our ndb entry.
 *  me must be locked.
 */
static void
loadsvcs(void)
{
	Ndbtuple *t, *nt;
	Svc *s;
	int i, port;

	me.nsvc = 0;
	s = &me.svc[0];
	memset(s, 0, sizeof *s);
	if(etheraddr(s->tag, sizeof s->tag) >= 0){
		strcpy(s->name, "workstation");
		s->port = 9;	/* discard */
		s->fixed = 1;
		me.nsvc++;
	}
	t = lookupinfo("mdns");
	for(nt = t; nt != nil && me.nsvc < Maxsvc; nt = nt->entry){
		if(strcmp(nt->attr, "mdns") != 0)
			continue;
		if((port = lookupport(nt->val)) <= 0){
			dnslog("mdns: no tcp port for %s", nt->val);
			continue;
		}
		for(i = 0; i < me.nsvc; i++)
			if(me.svc[i].port == port)
				break;
		if(i < me.nsvc)
			continue;
		s = &me.svc[me.nsvc++];
		memset(s, 0, sizeof *s);
		strecpy(s->name, s->name+sizeof s->name, nt->val);
		s->port = port;
	}
	ndbfree(t);
	me.svcnext = 0;
}

static int
readstr(char *file, char *buf, int n)
{
	int fd;

	if((fd = open(file, OREAD)) < 0)
		return -1;
	n = read(fd, buf, n-1);
	close(fd);
	if(n < 0)
		return -1;
	buf[n] = 0;
	return n;
}

/*
 *  announce a service that started listening, or say goodbye
 *  for one that stopped.  me must be locked.
 */
static void
svcsend(Svc *s, ulong ttl)
{
	char stype[Domlen], inst[Domlen];
	Ipifc *ifc;
	Iplifc *lifc;
	DNSmsg m;
	RR **l;
	int i, up[Maxsvc];

	/* svcrr looks at the up services: just this one */
	for(i = 0; i < me.nsvc; i++){
		up[i] = me.svc[i].up;
		me.svc[i].up = &me.svc[i] == s;
	}
	svcnames(s, stype, inst);
	for(ifc = me.ifcs; ifc != nil; ifc = ifc->next)
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next){
			if(!mdnsaddr(lifc) || !firstaddr(ifc, lifc))
				continue;
			memset(&m, 0, sizeof m);
			m.flags = Fresp|Fauth|Oquery;
			l = &m.an;
			*l = svcrr(metaname, Tptr, ttl);
			while(*l != nil)
				l = &(*l)->next;
			*l = svcrr(stype, Tptr, ttl);
			while(*l != nil)
				l = &(*l)->next;
			*l = svcrr(inst, Tall, ttl);
			setflush(m.an);
			mdnssend(&m, mdnsgroup(lifc->ip), Mdnsport, lifc->ip);
			freeanswers(&m);
		}
	for(i = 0; i < me.nsvc; i++)
		me.svc[i].up = up[i];
}

/*
 *  which services listen: a tcp conversation in Listen
 *  on the port.  me must be locked.
 */
static void
checksvcs(void)
{
	char buf[128], *p;
	int fd, n, i, j, port, up[Maxsvc];
	Dir *d;

	if(me.nsvc == 0)
		return;
	for(j = 0; j < me.nsvc; j++)
		up[j] = me.svc[j].fixed;
	snprint(buf, sizeof buf, "%s/tcp", mntpt);
	d = nil;
	n = 0;
	if((fd = open(buf, OREAD)) >= 0){
		n = dirreadall(fd, &d);
		close(fd);
	}
	for(i = 0; i < n; i++){
		if(d[i].name[0] < '0' || d[i].name[0] > '9')
			continue;
		snprint(buf, sizeof buf, "%s/tcp/%s/status", mntpt, d[i].name);
		if(readstr(buf, buf, sizeof buf) < 0
		|| strncmp(buf, "Listen", 6) != 0)
			continue;
		snprint(buf, sizeof buf, "%s/tcp/%s/local", mntpt, d[i].name);
		if(readstr(buf, buf, sizeof buf) < 0
		|| (p = strrchr(buf, '!')) == nil)
			continue;
		port = atoi(p+1);
		for(j = 0; j < me.nsvc; j++)
			if(me.svc[j].port == port)
				up[j] = 1;
	}
	free(d);
	for(j = 0; j < me.nsvc; j++){
		if(up[j] == me.svc[j].up)
			continue;
		if(me.state == Sdone)
			svcsend(&me.svc[j], up[j]? Hostttl: 0);
		me.svc[j].up = up[j];
	}
}

/*
 *  is a deadline due?  the clock may be set back: a deadline
 *  further away than it could be is due.
 */
static int
due(uvlong t, long max)
{
	long ms;

	ms = (long)(t - timems());
	return ms <= 0 || ms > max;
}

static void
mdnstimer(void)
{
	lock(&me);
	if(me.refresh != mdnsrefresh){
		me.refresh = mdnsrefresh;
		rescan();
		loadsvcs();
	}
	if(due(me.svcnext, Svccheck)){
		checksvcs();
		me.svcnext = nowms + Svccheck;
	}
	if(me.state != Sdone && due(me.next, Announcewait)){
		switch(me.state){
		case Sprobe:
			if(me.count < 3){
				mdnsall(1, Hostttl);
				me.count++;
				me.next = timems() + Probewait;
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
	loadsvcs();
	checksvcs();
	if(mdnsopen() < 0){
		dnslog("mdns: can't announce: %r");
		_exits(0);
	}
	startprobe(nrand(Probewait));

	pkt = emalloc(Udphdrsize+Maxudp);
	memset(&req, 0, sizeof req);
	for(;;){
		ms = Maxwait;
		if(me.state != Sdone && !due(me.next, Announcewait)
		&& (long)(me.next - nowms) < ms)
			ms = (long)(me.next - nowms);
		else if(me.state != Sdone)
			ms = 0;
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
