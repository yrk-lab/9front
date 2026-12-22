/*
 * IPv4 link-local addresses (rfc3927) for -L when DHCP gets
 * no answer: probe with "try" and announce with "add", as
 * ip6cfg does for IPv6; the kernel puts conflicts in arp.
 */
#include <u.h>
#include <libc.h>
#include <ip.h>
#include <bio.h>
#include <ndb.h>
#include "ipconfig.h"

enum {
	/* ms, rfc3927 2.2 and 9 */
	Probewait=	1000,
	Probenum=	3,
	Probemin=	1000,
	Probemax=	2000,
	Announcewait=	2000,
	Announcenum=	2,
	Announceintvl=	2000,
	Maxconflicts=	10,
	Ratelimit=	60*1000,

	Busywait=	5*1000,
};

#define isll(ip)	(isv4(ip) && (ip)[12] == 169 && (ip)[13] == 254)

uchar	llip[IPaddrlen];
static uchar llmask[IPaddrlen];
static uchar lastll[IPaddrlen];	/* rfc3927 2.1: try the last one first */
static int droppid;
static int readstr(char*, char*, int);
static void llnodrop(void);
static ulong seed;

/* the next candidate: the same ones on each boot, from the mac */
static void
llpick(uchar *ip)
{
	uchar a[IPv4addrlen];
	ulong x;
	int i;

	if(seed == 0){
		seed = 2166136261UL;
		for(i = 0; i < conf.hwalen; i++)
			seed = (seed ^ conf.hwa[i]) * 16777619UL;
		if(seed == 0)
			seed = 1;
	}
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	x = 0x100 + seed % (0xfeff - 0x100 + 1);	/* 169.254.1.0 to .254.255 */
	a[0] = 169;
	a[1] = 254;
	a[2] = x >> 8;
	a[3] = x;
	v4tov6(ip, a);
}

/* does another interface have a link-local address? (rfc3927 3) */
static int
llelsewhere(void)
{
	static Ipifc *ifcs;
	Ipifc *ifc;
	Iplifc *lifc;

	ifcs = readipifc(conf.mpoint, ifcs, -1);
	for(ifc = ifcs; ifc != nil; ifc = ifc->next){
		if(strcmp(ifc->dev, conf.dev) == 0)
			continue;
		for(lifc = ifc->lifc; lifc != nil; lifc = lifc->next)
			if(isll(lifc->ip))
				return 1;
	}
	return 0;
}

/* 1 if ip is ours now, 0 if another station has it */
static int
llprobe(uchar *ip)
{
	int i;

	sleep(nrand(Probewait));
	for(i = 0; i < Probenum; i++){
		if(fprint(conf.cfd, "try %I %M", ip, llmask) < 0){
			warning("try %I: %r", ip);
			return -1;
		}
		sleep(i < Probenum-1? Probemin + nrand(Probemax-Probemin): Announcewait);
		if(arpcheck(ip) > 0){
			fprint(conf.cfd, "remove %I %M", ip, llmask);
			return 0;
		}
	}
	for(i = 0; i < Announcenum; i++){
		if(i > 0)
			sleep(Announceintvl);
		if(fprint(conf.cfd, "add %I %M", ip, llmask) < 0){
			warning("add %I: %r", ip);
			return -1;
		}
	}
	return 1;
}

static void
llndb(void)
{
	uchar ip[IPaddrlen], mask[IPaddrlen], gw[IPaddrlen];

	ipmove(ip, conf.laddr);
	ipmove(mask, conf.mask);
	ipmove(gw, conf.gaddr);
	ipmove(conf.laddr, llip);
	ipmove(conf.mask, llmask);
	ipmove(conf.gaddr, IPnoaddr);
	putndb(1);
	ipmove(conf.laddr, ip);
	ipmove(conf.mask, mask);
	ipmove(conf.gaddr, gw);
	refresh();
}

/* configure a link-local address */
int
zeroconf(void)
{
	uchar ip[IPaddrlen];
	int n, r;

	llnodrop();
	if(llelsewhere()){
		warning("another interface has a link-local address");
		return -1;
	}
	v4tov6(llmask, (uchar*)"\xff\xff\x00\x00");	/* as dhcp: ::ffff:255.255.0.0 */
	for(n = 0;; n++){
		if(n >= Maxconflicts)
			sleep(Ratelimit);
		if(n == 0 && isll(lastll))
			ipmove(ip, lastll);
		else
			llpick(ip);
		if((r = llprobe(ip)) < 0)
			return -1;
		if(r > 0)
			break;
		DEBUG("link-local %I is taken", ip);
	}
	ipmove(llip, ip);
	ipmove(lastll, ip);
	DEBUG("link-local %I on %s", llip, conf.dev);
	llndb();
	return 0;
}

static int
readstr(char *file, char *buf, int len)
{
	int fd, n;

	if((fd = open(file, OREAD)) < 0)
		return -1;
	n = readn(fd, buf, len-1);
	close(fd);
	if(n < 0)
		return -1;
	buf[n] = 0;
	return n;
}

/* stop an earlier lldrop, which would remove the address we take now */
static void
llnodrop(void)
{
	char buf[64];

	if(droppid <= 0)
		return;
	snprint(buf, sizeof buf, "/proc/%d/args", droppid);
	if(readstr(buf, buf, sizeof buf) > 0 && strstr(buf, "link-local drop") != nil)
		postnote(PNPROC, droppid, "kill");
	droppid = 0;
}

/* does a tcp conversation use the link-local address? */
static int
llbusy(void)
{
	char buf[128], *p;
	uchar ip[IPaddrlen];
	int fd, n, i, busy;
	Dir *d;

	snprint(buf, sizeof buf, "%s/tcp", conf.mpoint);
	if((fd = open(buf, OREAD)) < 0)
		return 0;
	n = dirreadall(fd, &d);
	close(fd);
	busy = 0;
	for(i = 0; i < n && !busy; i++){
		if(d[i].name[0] < '0' || d[i].name[0] > '9')
			continue;
		/* a closed conversation keeps its addresses */
		snprint(buf, sizeof buf, "%s/tcp/%s/status", conf.mpoint, d[i].name);
		if(readstr(buf, buf, sizeof buf) <= 0 || strncmp(buf, "Closed", 6) == 0
		|| strncmp(buf, "Time_wait", 9) == 0 || strncmp(buf, "Listen", 6) == 0)
			continue;
		snprint(buf, sizeof buf, "%s/tcp/%s/local", conf.mpoint, d[i].name);
		if(readstr(buf, buf, sizeof buf) <= 0)
			continue;
		if((p = strchr(buf, '!')) == nil)
			continue;
		*p = 0;
		busy = parseip(ip, buf) != -1 && ipcmp(ip, llip) == 0;
	}
	free(d);
	return busy;
}

/*
 * a routable address is configured: drop the link-local
 * one once no connection uses it (rfc3927 1.9)
 */
void
lldrop(void)
{
	if(!validip(llip))
		return;
	switch(droppid = rfork(RFPROC|RFFDG|RFNOWAIT|RFNOTEG)){
	case -1:
		droppid = 0;
		return;
	case 0:
		break;
	default:
		ipmove(llip, IPnoaddr);
		return;
	}
	procsetname("link-local drop on %s", conf.dev);
	while(llbusy())
		sleep(Busywait);
	fprint(conf.cfd, "remove %I %M", llip, llmask);
	putndb(1);
	refresh();
	exits(nil);
}
