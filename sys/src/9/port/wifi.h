typedef struct Wkey Wkey;
typedef struct Wnode Wnode;
typedef struct Wifi Wifi;
typedef struct Wifipkt Wifipkt;
typedef struct Wht Wht;
typedef struct Rxba Rxba;
typedef struct Txba Txba;

enum {
	Essidlen = 32,
	Ntid	= 8,	/* traffic ids of QoS frames we care about */
	Nrxba	= 64,	/* most frames an ap may have in flight */
};

/* 802.11n capability bits, as in the HT capabilities element */
enum {
	Ht40		= 1<<1,		/* 40MHz channels */
	Htnosmps	= 3<<2,		/* all receive chains always on */
	Htsgi20		= 1<<5,		/* short guard interval at 20MHz */
	Htsgi40		= 1<<6,		/* ... and at 40MHz */

	/* of 802.11ac */
	Vhtsgi80	= 1<<5,
	Vhtampdushift	= 23,		/* longest a-mpdu: 8k<<n */
};

/* cipher */
enum {
	TKIP	= 1,
	CCMP	= 2,
};

struct Wkey
{
	int		cipher;
	int		len;
	uvlong		tsc;
	uvlong		qtsc[16];	/* received QoS frames count per tid */
	uchar		key[];
};

/*
 * what a card can do of 802.11n and 802.11ac.  a driver that sets wifi->ht
 * must send the data for a node with wn->ht set with wn->mcs,
 * and report each such frame with wifitxdone.
 */
struct Wht
{
	int	cap;		/* capability bits above */
	int	density;	/* least time between frames of an a-mpdu, 0-7 */
	int	nrx;		/* streams received */
	int	ntx;		/* streams sent */
	uchar	*pairs;		/* lower channels of the 40MHz ones allowed, 0 terminated */

	/* 802.11ac, at 5GHz */
	ulong	vhtcap;		/* capability bits above, 0 without it */
	uchar	*quads;		/* lowest channels of the 80MHz ones allowed, 0 terminated */

	/*
	 * open a block-ack session for the frames the ap sends with
	 * a tid, starting at sequence number ssn; or close it when
	 * ssn is negative.  returns -1 when the card refused.
	 */
	int	(*rxba)(Wifi*, Wnode*, int tid, int ssn, int win);

	/*
	 * most frames the card sends without waiting for the ap to
	 * acknowledge them, or 0.  when set, the driver may send the
	 * QoS data for a node in batches while wn->txba.win isn't 0,
	 * reports each batch with wifitxagg and frames sent alone with
	 * wifitxdone, and calls wifitxbar when it gave up on one or
	 * more before the given sequence number.
	 */
	int	txba;
};

/* a block-ack session: puts the ap's frames back in order */
struct Rxba
{
	int	win;		/* frames the ap may have in flight */
	int	ssn;		/* next sequence number to pass up */
	int	n;		/* frames held */
	ulong	time;		/* since when we wait for ssn */
	Block	*b[Nrxba];	/* held frames, by sequence number */
};

/* a block-ack session for what we send; it all has tid 0 */
struct Txba
{
	int	win;		/* frames that may be in flight, 0 when closed */
	int	asked;		/* waiting for the ap's answer */
	int	token;		/* of the last request */
	ulong	time;		/* when we asked, or it was closed */
	int	wait;		/* seconds until we ask again */
	int	bar;		/* 1<<12 | sequence number the ap is to move on to */
};

struct Wnode
{
	uchar	bssid[Eaddrlen];
	char	ssid[Essidlen+2];

	char	*status;

	int	rsnelen;
	uchar	rsne[258];
	Wkey	*txkey[1];
	Wkey	*rxkey[5];

	int	aid;		/* association id */
	ulong	lastsend;
	ulong	lastseen;
	int	rssi;		/* signal in dBm, averaged; 0 unknown */

	uchar	*minrate;	/* pointers into wifi->rates */
	uchar	*maxrate;
	uchar	*actrate;

	ulong	validrates;	/* bitmap on wifi->rates */
	ulong	basicrates;

	ulong	txcount;	/* statistics for rate adaption */
	ulong	txerror;

	ulong	txcount0;	/* txcount and txerror when the */
	ulong	txerror0;	/* current failure window started */
	ulong	badtime;	/* when we gave up on it, transmits failing */

	/* stuff from beacon */
	uvlong	rs;
	uvlong	ts;
	uchar	dtimcount;
	uchar	dtimperiod;
	int	ival;
	int	cap;
	int	channel;
	int	brsnelen;
	uchar	brsne[258];

	uchar	protect;	/* 802.11b stations around: use RTS or CTS */

	/* 802.11n */
	uchar	qos;		/* ap does QoS */
	uchar	hashtcap;
	uchar	hashtop;
	uchar	htcap[26];	/* HT capabilities element */
	uchar	htop[22];	/* HT operation element */
	int	ht;		/* agreed on in the association */
	int	ht40;		/* second channel is above (1), below (-1) or not used */

	/* 802.11ac */
	uchar	hasvhtcap;
	uchar	hasvhtop;
	uchar	vhtcap[12];	/* VHT capabilities element */
	uchar	vhtop[5];	/* VHT operation element */
	int	vht;		/* agreed on in the association; ht is set too */
	int	center80;	/* channel number in the middle of the 80MHz, or 0 */

	uint	txseq[Ntid];
	Rxba	*rxba[Ntid];
	Txba	txba;

	int	mcs;		/* to send with when ht is set; with vht: streams-1<<4 | mcs */
	int	mcsidx;		/* mcs as index into the ladder of rates */
	uint	txtries;	/* since txperiod, updated by wifitxdone */
	uint	txretries;
	ulong	txperiod;
	uint	txgood;		/* good periods in a row */
	uint	txneed;		/* good periods needed to go faster */
	int	txprobe;	/* just went faster */
	int	txyield[12];	/* what each step of the ladder of rates got through */
};

struct Wifi
{
	Ether	*ether;

	int	debug;

	RWLock	crypt;
	Queue	*iq;
	ulong	watchdog;
	ulong	lastauth;
	Ref	txseq;
	void	(*transmit)(Wifi*, Wnode*, Block*);

	/* for searching */
	uchar	bssid[Eaddrlen];
	char	essid[Essidlen+2];

	/* supported data rates by hardware */
	uchar	*rates;

	/*
	 * channels to scan, 0 terminated; nil for 1 to 13.
	 * when set, go through all before choosing an ap.
	 */
	uchar	*channels;
	int	swept;		/* went through all */

	/* 802.11n by hardware, or nil */
	Wht	*ht;

	Timer	batimer;	/* a frame is missing in a block-ack session */
	ulong	balost;		/* frames given up on */
	ulong	baold;		/* frames that came too late or twice */

	ulong	tabatch;	/* batches sent */
	ulong	tasent;		/* frames in them */
	ulong	talost;		/* those not acknowledged at once */
	ulong	tabar;		/* frames given up on */

	/* effective base station */
	Wnode	*bss;

	Wnode	node[32];
};

struct Wifipkt
{
	uchar	fc[2];
	uchar	dur[2];
	uchar	a1[Eaddrlen];
	uchar	a2[Eaddrlen];
	uchar	a3[Eaddrlen];
	uchar	seq[2];
	uchar	a4[Eaddrlen];
};

enum {
	Btimestamp = 1<<15,
	Brssi = 1<<14,
};

Wifi *wifiattach(Ether *ether, void (*transmit)(Wifi*, Wnode*, Block*));
void wifiiq(Wifi*, Block*);
void wifirssi(Wifi*, Block*, int);
int wifihdrlen(Wifipkt*);
void wifitxfail(Wifi*, Block*);
void wifitxslower(Wifi*, Block*);
void wifitxdone(Wifi*, Block*, int, int);
void wifitxagg(Wifi*, Block*, int, int);
void wifitxbar(Wifi*, Block*, int);
int wifihtsgi(Wifi*, Wnode*);
int wifivhtrx(Wnode*, int);

char *wifistat(Wifi*, char*, char*);
long wifictl(Wifi*, void*, long);
void wificfg(Wifi*, char*);
