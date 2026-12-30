#include <u.h>
#include <libc.h>
#include <bio.h>

#include "pci.h"
#include "vga.h"

typedef struct Reg Reg;
typedef struct Dpll Dpll;
typedef struct Hdmi Hdmi;
typedef struct Dp Dp;
typedef struct Fdi Fdi;
typedef struct Pfit Pfit;
typedef struct Curs Curs;
typedef struct Plane Plane;
typedef struct Trans Trans;
typedef struct Pipe Pipe;
typedef struct Igfx Igfx;
typedef struct Sdvo Sdvo;

enum {
	MHz = 1000000,
};

enum {
	TypeG45,
	TypeILK,		/* Iron Lake */
	TypeSNB,		/* Sandy Bridge (unfinished) */
	TypeIVB,		/* Ivy Bridge */
	TypeHSW,		/* Haswell */
	TypeSKL,		/* Skylake: keeps the firmware's mode; HDMI beside it */
};

enum {
	PortVGA	= 0,		/* adpa */
	PortLCD	= 1,		/* lvds */
	PortDPA	= 2,
	PortDPB	= 3,
	PortDPC	= 4,
	PortDPD	= 5,
	PortDPE	= 6,
};

struct Reg {
	u32int	a;		/* address or 0 when invalid */
	u32int	v;		/* value */
};

struct Dpll {
	Reg	ctrl;		/* DPLLx_CTRL */
	Reg	fp0;		/* FPx0 */
	Reg	fp1;		/* FPx1 */
};

struct Trans {
	Reg	dm[2];		/* pipe/trans DATAM */
	Reg	dn[2];		/* pipe/trans DATAN */
	Reg	lm[2];		/* pipe/trans LINKM */
	Reg	ln[2];		/* pipe/trans LINKN */

	Reg	ht;		/* pipe/trans HTOTAL_x */
	Reg	hb;		/* pipe/trans HBLANK_x */
	Reg	hs;		/* pipe/trans HSYNC_x */
	Reg	vt;		/* pipe/trans VTOTAL_x */
	Reg	vb;		/* pipe/trans VBLANK_x */
	Reg	vs;		/* pipe/trans VSYNC_x */
	Reg	vss;		/* pipe/trans VSYNCSHIFT_x */

	Reg	conf;		/* pipe/trans CONF_x */
	Reg	chicken;	/* workaround register */

	Reg	dpctl;		/* TRANS_DP_CTL_x */

	Dpll	*dpll;		/* this transcoders dpll */
	Reg	clksel;		/* HSW: PIPE_CLK_SEL_x: transcoder clock select */
};

struct Hdmi {
	Reg	ctl;
	Reg	bufctl[4];
};

struct Dp {
	/* HSW */
	int	hdmi;
	Reg	stat;
	Reg	bufctl;		/* DDI_BUF_CTL_x */
	Reg	buftrans[20];	/* DDI_BUF_TRANS */

	Reg	ctl;		/* HSW: DP_TP_CTL_x */
	Reg	auxctl;
	Reg	auxdat[5];

	uchar	dpcd[256];

	/* SKL: the link init chose */
	int	lanes;
	int	rate;		/* bytes a second on each lane */
};

struct Fdi {
	Trans;

	Reg	txctl;		/* FDI_TX_CTL */

	Reg	rxctl;		/* FDI_RX_CTL */
	Reg	rxmisc;		/* FDI_RX_MISC */
	Reg	rxiir;		/* FDI_RX_IIR */
	Reg	rximr;		/* FDI_RX_IMR */
	Reg	rxtu[2];	/* FDI_RX_TUSIZE */
};

struct Pfit {
	Reg	ctrl;
	Reg	winpos;
	Reg	winsize;
	Reg	pwrgate;
};

struct Plane {
	Reg	cntr;		/* DSPxCNTR */
	Reg	linoff;		/* DSPxLINOFF */
	Reg	stride;		/* DSPxSTRIDE */
	Reg	surf;		/* DSPxSURF */
	Reg	tileoff;	/* DSPxTILEOFF */
	Reg	leftsurf;	/* HSW: PRI_LEFT_SURF_x */

	Reg	pos;
	Reg	size;

	/* SKL */
	Reg	buf;		/* PLANE_BUF_CFG: its share of the display buffer */
	Reg	wm[8];		/* PLANE_WM: watermarks, by the memory's sleep depth */
};

struct Curs {
	Reg	cntr;
	Reg	base;
	Reg	pos;

	/* SKL */
	Reg	buf;
	Reg	wm[8];
};

struct Pipe {
	Trans;			/* cpu transcoder */

	Reg	src;		/* PIPExSRC */

	Fdi	fdi[1];		/* fdi/dp transcoder */

	Plane	dsp[1];		/* display plane */
	Curs	cur[1];		/* hardware cursor */

	Pfit	*pfit;		/* selected panel fitter */
};

/*
 * An SDVO transmitter (G45 type, 915 to 965): a chip on the SDVO B or C
 * port that turns the pixels into DVI, HDMI, TV or LVDS. It is driven
 * over the SDVO control bus, an I2C bus on GMBUS pin pair 5, and the
 * monitor's DDC lies behind it.
 */
struct Sdvo {
	int	addr;		/* I2C address on the control bus, 0 = no chip */
	uchar	caps[8];	/* GET_DEVICE_CAPS */
	int	outputs;	/* the outputs it has (SDVO_OUTPUT_ flags) */
	int	attached;	/* those with a display attached */
	int	ddc;		/* control bus switch that reaches the monitor's DDC */
	int	pin;		/* GMBUS pin pair of its control bus */

	/* set by init for load */
	int	on;		/* drive it */
	int	output;		/* the output it drives (one flag) */
	int	mult;		/* pixel multiplier: 1, 2 or 4 */
	uchar	dtd[16];	/* the mode as two DTD halves */
};

struct Igfx {
	Ctlr	*ctlr;
	Pcidev	*pci;

	u32int	pio;
	u32int	*mmio;

	int	type;
	int	cdclk;		/* core display clock in mhz */

	int	npipe;
	Pipe	pipe[4];

	Dpll	dpll[4];
	Pfit	pfit[3];

	/* HSW */
	int	isult;

	Reg	dpllsel[5];	/* DPLL_SEL (IVB), PORT_CLK_SEL_DDIx (HSW) */

	/* IVB */
	Reg	drefctl;	/* DREF_CTL */
	Reg	rawclkfreq;	/* RAWCLK_FREQ */
	Reg	ssc4params;	/* SSC4_PARAMS */

	Dp	dp[5];
	Hdmi	hdmi[4];

	Reg	ppcontrol;
	Reg	ppstatus;

	/* G45 */
	Reg	gmbus[6];	/* GMBUSx */

	Reg	sdvoc;
	Reg	sdvob;
	Sdvo	sdvo[2];	/* B, C */

	/* common */
	Reg	adpa;
	Reg	lvds;

	Reg	vgacntrl;
};

static u32int
rr(Igfx *igfx, u32int a)
{
	if(a == 0)
		return 0;
	assert((a & 3) == 0);
	if(igfx->mmio != nil)
		return igfx->mmio[a/4];
	outportl(igfx->pio, a);
	return inportl(igfx->pio + 4);
}
static void
wr(Igfx *igfx, u32int a, u32int v)
{
	if(a == 0)	/* invalid */
		return;
	assert((a & 3) == 0);
	if(igfx->mmio != nil){
		igfx->mmio[a/4] = v;
		return;
	}
	outportl(igfx->pio, a);
	outportl(igfx->pio + 4, v);
}
static void
csr(Igfx *igfx, u32int reg, u32int clr, u32int set)
{
	wr(igfx, reg, (rr(igfx, reg) & ~clr) | set);
}

static void
loadreg(Igfx *igfx, Reg r)
{
	wr(igfx, r.a, r.v);
}

static Reg
snarfreg(Igfx *igfx, u32int a)
{
	Reg r;

	r.a = a;
	r.v = rr(igfx, a);
	return r;
}

static void
snarftrans(Igfx *igfx, Trans *t, u32int o)
{
	/* pipe timing */
	t->ht	= snarfreg(igfx, o + 0x00000);
	t->hb	= snarfreg(igfx, o + 0x00004);
	t->hs	= snarfreg(igfx, o + 0x00008);
	t->vt	= snarfreg(igfx, o + 0x0000C);
	t->vb	= snarfreg(igfx, o + 0x00010);
	t->vs	= snarfreg(igfx, o + 0x00014);
	t->vss	= snarfreg(igfx, o + 0x00028);

	t->conf	= snarfreg(igfx, o + 0x10008);

	switch(igfx->type){
	case TypeG45:
		if(t == &igfx->pipe[0]){			/* PIPEA */
			t->dm[0] = snarfreg(igfx, 0x70050);	/* GMCHDataM */
			t->dn[0] = snarfreg(igfx, 0x70054);	/* GMCHDataN */
			t->lm[0] = snarfreg(igfx, 0x70060);	/* DPLinkM */
			t->ln[0] = snarfreg(igfx, 0x70064);	/* DPLinkN */
		}
		break;
	case TypeILK:
	case TypeSNB:
	case TypeIVB:
		t->dm[0] = snarfreg(igfx, o + 0x30);
		t->dn[0] = snarfreg(igfx, o + 0x34);
		t->dm[1] = snarfreg(igfx, o + 0x38);
		t->dn[1] = snarfreg(igfx, o + 0x3c);
		t->lm[0] = snarfreg(igfx, o + 0x40);
		t->ln[0] = snarfreg(igfx, o + 0x44);
		t->lm[1] = snarfreg(igfx, o + 0x48);
		t->ln[1] = snarfreg(igfx, o + 0x4c);
		break;
	case TypeHSW:
	case TypeSKL:
		t->dm[0] = snarfreg(igfx, o + 0x30);
		t->dn[0] = snarfreg(igfx, o + 0x34);
		t->lm[0] = snarfreg(igfx, o + 0x40);
		t->ln[0] = snarfreg(igfx, o + 0x44);
		if(t == &igfx->pipe[3]){			/* eDP pipe */
			t->dm[1] = snarfreg(igfx, o + 0x38);
			t->dn[1] = snarfreg(igfx, o + 0x3C);
			t->lm[1] = snarfreg(igfx, o + 0x48);
			t->ln[1] = snarfreg(igfx, o + 0x4C);
		}
		break;
	}
}

static void
snarfpipe(Igfx *igfx, int x)
{
	u32int o;
	int i;
	Pipe *p;

	p = &igfx->pipe[x];

	o = x == 3 ? 0x6F000 : 0x60000 + x*0x1000;
	snarftrans(igfx, p, o);

	if(x != 3)
		p->src = snarfreg(igfx, o + 0x0001C);

	switch(igfx->type){
	case TypeHSW:
		p->dpctl = snarfreg(igfx, o + 0x400);	/* PIPE_DDI_FUNC_CTL_x */
		p->dpll = &igfx->dpll[0];
		if(x == 3){
			x = 0;	/* use plane/cursor a */
			p->src = snarfreg(igfx, 0x6001C);
		}else
			p->clksel = snarfreg(igfx, 0x46140 + x*4);
		break;
	case TypeSKL:
		p->dpctl = snarfreg(igfx, o + 0x400);	/* TRANS_DDI_FUNC_CTL_x */
		if(x != 3)
			p->clksel = snarfreg(igfx, 0x46140 + x*4);
		else{
			switch(p->dpctl.v>>12 & 7){	/* the pipe that feeds it */
			case 5:
				x = 1;
				break;
			case 6:
				x = 2;
				break;
			default:
				x = 0;
			}
			p->src = snarfreg(igfx, 0x6001C + x*0x1000);
		}
		break;
	case TypeILK:
	case TypeSNB:
	case TypeIVB:
		p->fdi->txctl = snarfreg(igfx, o + 0x100);

		o = 0xE0000 | x*0x1000;
		snarftrans(igfx, p->fdi, o);

		p->fdi->dpctl = snarfreg(igfx, o + 0x300);

		p->fdi->rxctl = snarfreg(igfx, o + 0x1000c);
		p->fdi->rxmisc = snarfreg(igfx, o + 0x10010);

		p->fdi->rxiir = snarfreg(igfx, o + 0x10014);
		p->fdi->rximr = snarfreg(igfx, o + 0x10018);

		p->fdi->rxtu[0] = snarfreg(igfx, o + 0x10030);
		p->fdi->rxtu[1] = snarfreg(igfx, o + 0x10038);

		p->fdi->chicken = snarfreg(igfx, o + 0x10064);

		p->fdi->dpll = &igfx->dpll[(igfx->dpllsel[0].v>>(x*4)) & 1];
		p->dpll = nil;
		break;
	case TypeG45:
		p->dpll = &igfx->dpll[x & 1];
		break;
	}

	if(igfx->type == TypeSKL){
		o = x*0x1000;
		p->dsp->cntr	= snarfreg(igfx, 0x70180 + o);
		p->dsp->stride	= snarfreg(igfx, 0x70188 + o);
		p->dsp->pos	= snarfreg(igfx, 0x7018C + o);
		p->dsp->size	= snarfreg(igfx, 0x70190 + o);
		p->dsp->surf	= snarfreg(igfx, 0x7019C + o);
		p->dsp->tileoff	= snarfreg(igfx, 0x701A4 + o);
		p->dsp->buf	= snarfreg(igfx, 0x7027C + o);
		p->cur->cntr	= snarfreg(igfx, 0x70080 + o);
		p->cur->base	= snarfreg(igfx, 0x70084 + o);
		p->cur->pos	= snarfreg(igfx, 0x70088 + o);
		p->cur->buf	= snarfreg(igfx, 0x7017C + o);
		for(i=0; i<nelem(p->dsp->wm); i++){
			p->dsp->wm[i] = snarfreg(igfx, 0x70240 + o + 4*i);
			p->cur->wm[i] = snarfreg(igfx, 0x70140 + o + 4*i);
		}
		return;
	}

	/* display plane */
	p->dsp->cntr		= snarfreg(igfx, 0x70180 + x*0x1000);
	p->dsp->linoff		= snarfreg(igfx, 0x70184 + x*0x1000);
	p->dsp->stride		= snarfreg(igfx, 0x70188 + x*0x1000);
	p->dsp->tileoff		= snarfreg(igfx, 0x701A4 + x*0x1000);
	p->dsp->surf		= snarfreg(igfx, 0x7019C + x*0x1000);
	if(igfx->type == TypeHSW)
		p->dsp->leftsurf = snarfreg(igfx, 0x701B0 + x*0x1000);

	/* cursor plane */
	switch(igfx->type){
	case TypeIVB:
	case TypeHSW:
		p->cur->cntr	= snarfreg(igfx, 0x70080 + x*0x1000);
		p->cur->base	= snarfreg(igfx, 0x70084 + x*0x1000);
		p->cur->pos	= snarfreg(igfx, 0x70088 + x*0x1000);
		break;
	case TypeG45:
		p->dsp->pos	= snarfreg(igfx, 0x7018C + x*0x1000);
		p->dsp->size	= snarfreg(igfx, 0x70190 + x*0x1000);
		/* wet floor */
	case TypeILK:
	case TypeSNB:
		p->cur->cntr	= snarfreg(igfx, 0x70080 + x*0x40);
		p->cur->base	= snarfreg(igfx, 0x70084 + x*0x40);
		p->cur->pos	= snarfreg(igfx, 0x70088 + x*0x40);
		break;
	}
}

static int
devtype(Igfx*igfx)
{
	if(igfx->pci->vid != 0x8086)
		return -1;
	switch(igfx->pci->did){
	case 0x1616:	/* HD 5500 - 5th Gen Core (ULT) */
	case 0x0a16:	/* HD 4400 - 4th Gen Core (ULT) */
		igfx->isult = 1;
		/* wet floor */
	case 0x0a06:
	case 0x3185:    /* UHD 600 - 9.5 Gen Core */
	case 0x0412:	/* HD 4600 - 4th Gen Core */
	case 0x041a:	/* HD 4600 - Xeon E3-1200v3 Core */
		return TypeHSW;
	case 0x1916:	/* HD 520 - 6th Gen Core (ULT) */
		igfx->isult = 1;
		return TypeSKL;
	case 0x0166:	/* 3rd Gen Core - ThinkPad X230 */
	case 0x0152:	/* 2nd/3rd Gen Core - Core-i3 */
		return TypeIVB;
	case 0x0046:	/* Thinkpad T510 */
		return TypeILK;
	case 0x0102:	/* Dell Optiplex 790 */
	case 0x0126:	/* Thinkpad X220 */
		return TypeSNB;
	case 0xa011:    /* PineView Graphics */
	case 0x27ae:	/* Intel 945GME */
	case 0x27a2:	/* GM945/82940GML - ThinkPad X60 Tablet */
	case 0x29a2:	/* 82P965/G965 HECI desktop */
	case 0x2a02:	/* GM965/GL960/X3100 - ThinkPad X61 Tablet */
	case 0x2a42:	/* 4 Series Mobile - ThinkPad X200 */
	case 0x2592:	/* 915GM */
		return TypeG45;
	}
	return -1;
}

static Edid* snarfgmedid(Igfx*, int port, int addr);
static void snarfvbt(Igfx*);
static int issdvo(Igfx*, int port);
static int ispchhdmi(Igfx*, int port);
static int sdvomultreg(Igfx*);
static int initsdvo(Igfx*, int port, Mode*);
static void pfitscale(Igfx*, int x, Mode*, Mode*);
static void sdvooff(Igfx*);
static void sdvosetup(Igfx*);
static void sdvoon(Igfx*);
static void snarfsdvo(Igfx*, int x);
static Edid* snarfsdvoedid(Igfx*, Sdvo*);
static Edid* snarfdpedid(Igfx*, Dp *dp, int addr);

static int enabledp(Igfx*, Dp*);
static int sklwell2(Igfx*);
static int loadskldp(Igfx*, Dp*);

/*
 * Name each connector the chip has, and note the ones lit now,
 * for aux/vga -D and the #name display selector.
 */
/*
 * a monitor on the VGA port that gives no EDID (no DDC wired): the
 * DAC's load detection, forced, on the G45 type (945 on)
 */
static int
crtdetect(Igfx *igfx)
{
	u32int en, st;
	int i;

	en = rr(igfx, 0x61110);		/* PORT_HOTPLUG_EN */
	wr(igfx, 0x61110, en | 1<<3);	/* CRT force detect */
	for(i=0; i<100 && (rr(igfx, 0x61110) & 1<<3) != 0; i++)
		sleep(10);
	st = rr(igfx, 0x61114);		/* PORT_HOTPLUG_STAT */
	wr(igfx, 0x61114, 1<<11);	/* CRT interrupt status, cleared */
	wr(igfx, 0x61110, en & ~(1<<3));
	return (st & 3<<8) != 0;	/* monitor: colour or mono */
}

static void
dspinfo(Vga *vga, Igfx *igfx)
{
	static char *dpname[] = { "edp", "dp-b", "dp-c", "dp-d" };
	static char *hdminame[] = { "edp", "hdmi-b", "hdmi-c", "hdmi-d" };
	int x, d;
	Dp *dp;

	if(igfx->adpa.a != 0 && igfx->type != TypeHSW && igfx->type != TypeSKL){
		vga->dspname[PortVGA] = "vga";
		if(igfx->adpa.v & 1<<31)
			vga->dspon |= 1<<PortVGA;
		if(vga->edid[PortVGA] == nil && igfx->type == TypeG45 && crtdetect(igfx))
			vga->dspfound |= 1<<PortVGA;
	}
	if(igfx->lvds.a != 0){
		vga->dspname[PortLCD] = "lvds";
		if(igfx->lvds.v & 1<<31)
			vga->dspon |= 1<<PortLCD;
	}
	if(igfx->type == TypeG45){
		for(d=0; d<nelem(igfx->sdvo); d++){
			if(igfx->sdvo[d].addr == 0)
				continue;
			x = PortDPB + d;
			vga->dspname[x] = d == 0 ? "sdvo-b" : "sdvo-c";
			if(((d == 0 ? igfx->sdvob.v : igfx->sdvoc.v) & 1<<31) != 0)
				vga->dspon |= 1<<x;
		}
		return;
	}
	for(x=PortDPA; x<=PortDPD; x++){
		d = x - PortDPA;
		dp = &igfx->dp[d];
		if((dp->auxctl.a == 0 || igfx->type == TypeSKL && d > 0) && vga->edid[x] == nil && (dp->bufctl.v & 1<<31) == 0)
			continue;
		vga->dspname[x] = dp->hdmi ? hdminame[d] : dpname[d];
		if(igfx->type == TypeHSW || igfx->type == TypeSKL){
			if(dp->bufctl.v & 1<<31)
				vga->dspon |= 1<<x;
		}else if((dp->ctl.v & 1<<31) != 0 || d > 0 && (igfx->hdmi[d].ctl.v & 1<<31) != 0)
			vga->dspon |= 1<<x;
	}
}

static void
snarfregs(Vga* vga, Ctlr* ctlr)
{
	char buf[128];
	Igfx *igfx;
	int x, y;

	igfx = vga->private;
	if(igfx == nil) {
		igfx = alloc(sizeof(Igfx));
		igfx->ctlr = ctlr;
		igfx->pci = vga->pci;
		if(igfx->pci == nil){
			error("%s: no pci device\n", ctlr->name);
			return;
		}
		igfx->type = devtype(igfx);
		if(igfx->type < 0){
			error("%s: unrecognized device\n", ctlr->name);
			return;
		}
		vgactlpci(igfx->pci);
		if(1){
			/*
			 * the kernel maps the registers when told the type;
			 * telling it again also turns hwaccel and hwblank
			 * off until drawinit, so a look (-p, -D) doesn't
			 */
			if(vgactlr("type", buf) == nil || strcmp(buf, ctlr->name) != 0)
				vgactlw("type", ctlr->name);
			igfx->mmio = segattach(0, "igfxmmio", 0, igfx->pci->mem[0].size);
			if(igfx->mmio == (u32int*)-1)
				error("%s: attaching mmio: %r\n", ctlr->name);
		} else {
			if((igfx->pci->mem[4].bar & 1) == 0)
				error("%s: no pio bar\n", ctlr->name);
			igfx->pio = igfx->pci->mem[4].bar & ~1;
		}
		vga->private = igfx;
	}

	switch(igfx->type){
	case TypeG45:
		igfx->npipe = 2;	/* A,B */
		igfx->cdclk = 200;	/* MHz */

		igfx->dpll[0].ctrl	= snarfreg(igfx, 0x06014);
		igfx->dpll[0].fp0	= snarfreg(igfx, 0x06040);
		igfx->dpll[0].fp1	= snarfreg(igfx, 0x06044);
		igfx->dpll[1].ctrl	= snarfreg(igfx, 0x06018);
		igfx->dpll[1].fp0	= snarfreg(igfx, 0x06048);
		igfx->dpll[1].fp1	= snarfreg(igfx, 0x0604c);

		igfx->adpa		= snarfreg(igfx, 0x061100);
		igfx->lvds		= snarfreg(igfx, 0x061180);
		igfx->sdvob		= snarfreg(igfx, 0x061140);
		igfx->sdvoc		= snarfreg(igfx, 0x061160);

		for(x=0; x<5; x++)
			igfx->gmbus[x]	= snarfreg(igfx, 0x5100 + x*4);
		igfx->gmbus[x]	= snarfreg(igfx, 0x5120);

		igfx->pfit[0].ctrl	= snarfreg(igfx, 0x061230);
		y = (igfx->pfit[0].ctrl.v >> 29) & 3;
		if(igfx->pipe[y].pfit == nil)
			igfx->pipe[y].pfit = &igfx->pfit[0];

		igfx->ppstatus		= snarfreg(igfx, 0x61200);
		igfx->ppcontrol		= snarfreg(igfx, 0x61204);

		igfx->vgacntrl		= snarfreg(igfx, 0x071400);
		break;

	case TypeILK:
	case TypeSNB:
		igfx->npipe = 2;	/* A,B */
		igfx->cdclk = 400;	/* MHz */
		goto IVBcommon;

	case TypeIVB:
		igfx->npipe = 3;	/* A,B,C */
		igfx->cdclk = 400;	/* MHz */
		goto IVBcommon;

	IVBcommon:
		igfx->dpll[0].ctrl	= snarfreg(igfx, 0xC6014);
		igfx->dpll[0].fp0	= snarfreg(igfx, 0xC6040);
		igfx->dpll[0].fp1	= snarfreg(igfx, 0xC6044);
		igfx->dpll[1].ctrl	= snarfreg(igfx, 0xC6018);
		igfx->dpll[1].fp0	= snarfreg(igfx, 0xC6048);
		igfx->dpll[1].fp1	= snarfreg(igfx, 0xC604c);

		igfx->dpllsel[0]	= snarfreg(igfx, 0xC7000);

		igfx->drefctl		= snarfreg(igfx, 0xC6200);
		igfx->ssc4params	= snarfreg(igfx, 0xC6210);

		igfx->dp[0].ctl		= snarfreg(igfx, 0x64000);
		for(x=1; x<4; x++)
			igfx->dp[x].ctl	= snarfreg(igfx, 0xE4000 + 0x100*x);

		igfx->hdmi[1].ctl	= snarfreg(igfx, 0x0E1140);	/* HDMI_CTL_B */
		igfx->hdmi[1].bufctl[0]	= snarfreg(igfx, 0x0FC810);	/* HDMI_BUF_CTL_0 */
		igfx->hdmi[1].bufctl[1]	= snarfreg(igfx, 0x0FC81C);	/* HDMI_BUF_CTL_1 */
		igfx->hdmi[1].bufctl[2]	= snarfreg(igfx, 0x0FC828);	/* HDMI_BUF_CTL_2 */
		igfx->hdmi[1].bufctl[3]	= snarfreg(igfx, 0x0FC834);	/* HDMI_BUF_CTL_3 */

		igfx->hdmi[2].ctl	= snarfreg(igfx, 0x0E1150);	/* HDMI_CTL_C */
		igfx->hdmi[2].bufctl[0]	= snarfreg(igfx, 0x0FCC00);	/* HDMI_BUF_CTL_4 */
		igfx->hdmi[2].bufctl[1]	= snarfreg(igfx, 0x0FCC0C);	/* HDMI_BUF_CTL_5 */
		igfx->hdmi[2].bufctl[2]	= snarfreg(igfx, 0x0FCC18);	/* HDMI_BUF_CTL_6 */
		igfx->hdmi[2].bufctl[3]	= snarfreg(igfx, 0x0FCC24);	/* HDMI_BUF_CTL_7 */

		igfx->hdmi[3].ctl	= snarfreg(igfx, 0x0E1160);	/* HDMI_CTL_D */
		igfx->hdmi[3].bufctl[0]	= snarfreg(igfx, 0x0FD000);	/* HDMI_BUF_CTL_8 */
		igfx->hdmi[3].bufctl[1]	= snarfreg(igfx, 0x0FD00C);	/* HDMI_BUF_CTL_9 */
		igfx->hdmi[3].bufctl[2]	= snarfreg(igfx, 0x0FD018);	/* HDMI_BUF_CTL_10 */
		igfx->hdmi[3].bufctl[3]	= snarfreg(igfx, 0x0FD024);	/* HDMI_BUF_CTL_11 */

		igfx->lvds		= snarfreg(igfx, 0x0E1180);	/* LVDS_CTL */
		goto PCHcommon;

	case TypeHSW:
		igfx->npipe = 4;	/* A,B,C,eDP */
		igfx->cdclk = igfx->isult ? 450 : 540;	/* MHz */
		if(igfx->pci->did == 0x1616)
			igfx->cdclk = 540;

		igfx->dpll[0].ctrl	= snarfreg(igfx, 0x130040);	/* LCPLL_CTL */
		igfx->dpll[1].ctrl	= snarfreg(igfx, 0x46040);	/* WRPLL_CTL1 */
		igfx->dpll[2].ctrl	= snarfreg(igfx, 0x46060);	/* WRPLL_CTL2 */
		igfx->dpll[3].ctrl	= snarfreg(igfx, 0x46020);	/* SPLL_CTL */

		for(x=0; x<nelem(igfx->dp); x++){
			if(x == 3 && igfx->isult)	/* no DDI D */
				continue;
			igfx->dp[x].bufctl 	= snarfreg(igfx, 0x64000 + 0x100*x);
			igfx->dp[x].ctl 	= snarfreg(igfx, 0x64040 + 0x100*x);
			if(x > 0)
				igfx->dp[x].stat	= snarfreg(igfx, 0x64044 + 0x100*x);
			for(y=0; y<nelem(igfx->dp[x].buftrans); y++)
				igfx->dp[x].buftrans[y]	= snarfreg(igfx, 0x64E00 + 0x60*x + 4*y);
			igfx->dpllsel[x]	= snarfreg(igfx, 0x46100 + 4*x);
		}

		goto PCHcommon;

	case TypeSKL:
		igfx->npipe = 4;	/* A,B,C,eDP */

		igfx->dpll[0].ctrl	= snarfreg(igfx, 0x46010);	/* LCPLL1_CTL */
		igfx->dpll[1].ctrl	= snarfreg(igfx, 0x46014);	/* LCPLL2_CTL */
		for(x=2; x<4; x++){
			igfx->dpll[x].ctrl = snarfreg(igfx, 0x46040 + 0x20*(x-2));	/* WRPLL_CTL */
			igfx->dpll[x].fp0 = snarfreg(igfx, 0x6C040 + 8*(x-1));	/* DPLL_CFGCR1 */
			igfx->dpll[x].fp1 = snarfreg(igfx, 0x6C044 + 8*(x-1));	/* DPLL_CFGCR2 */
		}

		for(x=0; x<nelem(igfx->dp); x++){
			igfx->dp[x].bufctl	= snarfreg(igfx, 0x64000 + 0x100*x);
			igfx->dp[x].ctl		= snarfreg(igfx, 0x64040 + 0x100*x);
			if(x > 0)
				igfx->dp[x].stat	= snarfreg(igfx, 0x64044 + 0x100*x);
			igfx->dp[x].auxctl	= snarfreg(igfx, 0x64010 + 0x100*x);
			for(y=0; y<nelem(igfx->dp[x].auxdat); y++)
				igfx->dp[x].auxdat[y] = snarfreg(igfx, 0x64014 + 0x100*x + 4*y);
		}

		igfx->ppstatus		= snarfreg(igfx, 0xC7200);
		igfx->ppcontrol		= snarfreg(igfx, 0xC7204);
		igfx->vgacntrl		= snarfreg(igfx, 0x41000);
		for(x=0; x<5; x++)
			igfx->gmbus[x]	= snarfreg(igfx, 0xC5100 + x*4);
		igfx->gmbus[x]	= snarfreg(igfx, 0xC5120);
		break;

	PCHcommon:
		igfx->rawclkfreq	= snarfreg(igfx, 0xC6204);

		/* cpu displayport A */
		igfx->dp[0].auxctl	= snarfreg(igfx, 0x64010);
		igfx->dp[0].auxdat[0]	= snarfreg(igfx, 0x64014);
		igfx->dp[0].auxdat[1]	= snarfreg(igfx, 0x64018);
		igfx->dp[0].auxdat[2]	= snarfreg(igfx, 0x6401C);
		igfx->dp[0].auxdat[3]	= snarfreg(igfx, 0x64020);
		igfx->dp[0].auxdat[4]	= snarfreg(igfx, 0x64024);

		/* pch displayport B,C,D */
		for(x=1; x<4; x++){
			igfx->dp[x].auxctl	= snarfreg(igfx, 0xE4010 + 0x100*x);
			igfx->dp[x].auxdat[0]	= snarfreg(igfx, 0xE4014 + 0x100*x);
			igfx->dp[x].auxdat[1]	= snarfreg(igfx, 0xE4018 + 0x100*x);
			igfx->dp[x].auxdat[2]	= snarfreg(igfx, 0xE401C + 0x100*x);
			igfx->dp[x].auxdat[3]	= snarfreg(igfx, 0xE4020 + 0x100*x);
			igfx->dp[x].auxdat[4]	= snarfreg(igfx, 0xE4024 + 0x100*x);
		}

		for(x=0; x<igfx->npipe; x++){
			if(igfx->type == TypeHSW && x == 3){
				igfx->pipe[x].pfit = &igfx->pfit[0];
				continue;
			}
			igfx->pfit[x].pwrgate	= snarfreg(igfx, 0x68060 + 0x800*x);
			igfx->pfit[x].winpos	= snarfreg(igfx, 0x68070 + 0x800*x);
			igfx->pfit[x].winsize	= snarfreg(igfx, 0x68074 + 0x800*x);
			igfx->pfit[x].ctrl	= snarfreg(igfx, 0x68080 + 0x800*x);

			y = (igfx->pfit[x].ctrl.v >> 29) & 3;
			if(igfx->pipe[y].pfit == nil)
				igfx->pipe[y].pfit = &igfx->pfit[x];
		}

		igfx->ppstatus		= snarfreg(igfx, 0xC7200);
		igfx->ppcontrol		= snarfreg(igfx, 0xC7204);

		for(x=0; x<5; x++)
			igfx->gmbus[x]	= snarfreg(igfx, 0xC5100 + x*4);
		igfx->gmbus[x]	= snarfreg(igfx, 0xC5120);

		igfx->adpa		= snarfreg(igfx, 0x0E1100);	/* DAC_CTL */
		igfx->vgacntrl		= snarfreg(igfx, 0x041000);
		break;
	}

	/* reading its status took the bus (see gmbuslock): give it back */
	if((igfx->gmbus[2].v & 1<<15) == 0)
		wr(igfx, igfx->gmbus[2].a, 1<<15);

	for(x=0; x<igfx->npipe; x++)
		snarfpipe(igfx, x);

	if(igfx->type == TypeG45)
		snarfvbt(igfx);
}

/*
 * Nothing plugged into port B, C or D, so its wires needn't be tried:
 * they may take 1.5 seconds to give up.  The live state (SDE_ISR) tells
 * only where detection is on (PCH_PORT_HOTPLUG): the kernel's igfx turns
 * it on, the firmware may not have.
 */
static int
isempty(Igfx *igfx, int port)
{
	int d;

	if(igfx->type != TypeSNB && igfx->type != TypeIVB || port < PortDPB || port > PortDPD)
		return 0;
	d = port - PortDPB;
	return (rr(igfx, 0xC4030) & 1<<4+8*d) != 0 && (rr(igfx, 0xC4000) & 1<<21+d) == 0;
}

static void
snarf(Vga* vga, Ctlr* ctlr)
{
	Igfx *igfx;
	int x;

	snarfregs(vga, ctlr);
	igfx = vga->private;
	for(x=0; x<nelem(vga->edid); x++){
		Modelist *l;

		if(igfx->type == TypeSKL){
			if(x < PortDPA || x > PortDPD)
				continue;
			/* nothing plugged in (SDE_ISR), nor lit: its wires would take seconds to give up */
			if(x != PortDPA && (rr(igfx, 0xC4000) & 1<<21+x-PortDPB) == 0
			&& (igfx->dp[x-PortDPA].bufctl.v & 1<<31) == 0)
				continue;
			/* AUX B to D are in power well 2 */
			if(x != PortDPA)
				sklwell2(igfx);
		}

		if(isempty(igfx, x))
			continue;

		/* on the G45 type, the slots of ports B and C are SDVO's */
		if(igfx->type == TypeG45 && (x == PortDPB || x == PortDPC)){
			snarfsdvo(igfx, x-PortDPB);
			if(igfx->sdvo[x-PortDPB].addr == 0)
				continue;
			vga->edid[x] = snarfsdvoedid(igfx, &igfx->sdvo[x-PortDPB]);
			if(vga->edid[x] == nil)
				continue;
			for(l = vga->edid[x]->modelist; l != nil; l = l->next)
				l->attr = mkattr(l->attr, "display", "%d", x+1);
			continue;
		}

		switch(x){
		case PortVGA:
			vga->edid[x] = snarfgmedid(igfx, 2, 0x50);
			break;
		case PortLCD:
			vga->edid[x] = snarfgmedid(igfx, 3, 0x50);
			if(vga->edid[x] == nil)
				continue;
			for(l = vga->edid[x]->modelist; l != nil; l = l->next)
				l->attr = mkattr(l->attr, "lcd", "1");
			break;
		case PortDPD:
			if(igfx->type == TypeHSW && igfx->isult)
				continue;
			if(igfx->type == TypeG45)
				continue;
		case PortDPA:
			if(igfx->type == TypeG45)
				continue;
		case PortDPB:
		case PortDPC:
			vga->edid[x] = snarfdpedid(igfx, &igfx->dp[x-PortDPA], 0x50);
			break;
		default:
			continue;
		}

		if(vga->edid[x] == nil){
			if(x < PortDPB)
				continue;
			vga->edid[x] = snarfgmedid(igfx, x + 1 & ~1 | x >> 1 & 1, 0x50);
			if(vga->edid[x] == nil)
				continue;
			igfx->dp[x-PortDPA].hdmi = 1;
		}
		for(l = vga->edid[x]->modelist; l != nil; l = l->next)
			l->attr = mkattr(l->attr, "display", "%d", x+1);
	}
	dspinfo(vga, igfx);

	ctlr->flag |= Fsnarf;
}

static void
options(Vga* vga, Ctlr* ctlr)
{
	USED(vga);
	ctlr->flag |= Hlinear|Ulinear|Foptions;
}

enum {
	Lcpll = 2700,
	Lcpll2k = Lcpll * 2000,
};

static int
wrbudget(int freq)
{
	static int b[] = {
		25175000,0, 25200000,0, 27000000,0, 27027000,0,
		37762500,0, 37800000,0, 40500000,0, 40541000,0,
		54000000,0, 54054000,0, 59341000,0, 59400000,0,
		72000000,0, 74176000,0, 74250000,0, 81000000,0,
		81081000,0, 89012000,0, 89100000,0, 108000000,0,
		108108000,0, 111264000,0, 111375000,0, 148352000,0,
		148500000,0, 162000000,0, 162162000,0, 222525000,0,
		222750000,0, 296703000,0, 297000000,0, 233500000,1500,
		245250000,1500, 247750000,1500, 253250000,1500, 298000000,1500,
		169128000,2000, 169500000,2000, 179500000,2000, 202000000,2000,
		256250000,4000, 262500000,4000, 270000000,4000, 272500000,4000,
		273750000,4000, 280750000,4000, 281250000,4000, 286000000,4000,
		291750000,4000, 267250000,5000, 268500000,5000
	};
	int *i;

	for(i=b; i<b+nelem(b); i+=2)
		if(i[0] == freq)
			return i[1];
	return 1000;
}

static void
genwrpll(int freq, int *n2, int *p, int *r2)
{
	int budget, N2, P, R2;
	vlong f2k, a, b, c, d, Δ, bestΔ;

	f2k = freq / 100;
	if(f2k == Lcpll2k){	/* bypass wrpll entirely and use lcpll */
		*n2 = 2;
		*p = 1;
		*r2 = 2;
		return;
	}
	budget = wrbudget(freq);
	*p = 0;
	for(R2=Lcpll*2/400+1; R2<=Lcpll*2/48; R2++)
	for(N2=2400*R2/Lcpll+1; N2<=4800*R2/Lcpll; N2++)
		for(P=2; P<=64; P+=2){
			if(*p == 0){
				*n2 = N2;
				*p = P;
				*r2 = R2;
				continue;
			}
			Δ = f2k * P * R2;
			Δ -= N2 * Lcpll2k;
			if(Δ < 0)
				Δ = -Δ;
			bestΔ = f2k * *p * *r2;
			bestΔ -= *n2 * Lcpll2k;
			if(bestΔ < 0)
				bestΔ = -bestΔ;
			a = f2k * budget;
			b = a;
			a *= P * R2;
			b *= *p * *r2;
			c = Δ * MHz;
			d = bestΔ * MHz;
			if(a < c && b < d && *p * *r2 * Δ < P * R2 * bestΔ
			|| a >= c && b < d
			|| a >= c && b >= d && N2 * *r2 * *r2 > *n2 * R2 * R2){
				*n2 = N2;
				*p = P;
				*r2 = R2;
			}
		}
}

static int
genpll(int freq, int cref, int P2, int *m1, int *m2, int *n, int *p1)
{
	int M1, M2, M, N, P, P1;
	int best, error;
	vlong a;

	best = -1;
	for(N=3; N<=8; N++)
	for(M2=5; M2<=9; M2++)
//	for(M1=10; M1<=20; M1++){
	for(M1=12; M1<=22; M1++){
		M = 5*(M1+2) + (M2+2);
		if(M < 79 || M > 127)
//		if(M < 70 || M > 120)
			continue;
		for(P1=1; P1<=8; P1++){
			P = P1 * P2;
			if(P < 5 || P > 98)
//			if(P < 4 || P > 98)
				continue;
			a = cref;
			a *= M;
			a /= N+2;
			a /= P;
			if(a < 20*MHz || a > 400*MHz)
				continue;
			error = a;
			error -= freq;
			if(error < 0)
				error = -error;
			if(best < 0 || error < best){
				best = error;
				*m1 = M1;
				*m2 = M2;
				*n = N;
				*p1 = P1;
			}
		}
	}
	return best;
}

static int
getcref(Igfx *igfx, int x)
{
	Dpll *dpll;

	dpll = &igfx->dpll[x];
	if(igfx->type == TypeG45){
		if(((dpll->ctrl.v >> 13) & 3) == 3)
			return 100*MHz;
		return 96*MHz;
	}
	return 120*MHz;
}

static int
initdpll(Igfx *igfx, int x, int freq, int port)
{
	int cref, m1, m2, n, n2, p1, p2, r2;
	Dpll *dpll;

	switch(igfx->type){
	case TypeG45:
		/* PLL Reference Input Select */
		dpll = igfx->pipe[x].dpll;
		dpll->ctrl.v &= ~(3<<13);
		dpll->ctrl.v |= (port == PortLCD ? 3 : 0) << 13;
		break;
	case TypeILK:
	case TypeSNB:
	case TypeIVB:
		/* transcoder dpll enable */
		igfx->dpllsel[0].v |= 8<<(x*4);
		/* program rawclock to 125MHz */
		igfx->rawclkfreq.v = 125;

		/* reference clocks: init cleared them, each port adds its own */
		if(port == PortLCD){
			igfx->drefctl.v |= 2<<11;
			igfx->drefctl.v |= 1;
		} else {
			igfx->drefctl.v |= 2<<9;
		}

		/*
		 * PLL Reference Input Select:
		 * 000	DREFCLK		(default is 120 MHz) for DAC/HDMI/DVI/DP
		 * 001	Super SSC	120MHz super-spread clock
		 * 011	SSC		Spread spectrum input clock (120MHz default) for LVDS/DP
		 */
		dpll = igfx->pipe[x].fdi->dpll;
		dpll->ctrl.v &= ~(7<<13);
		dpll->ctrl.v |= (port == PortLCD ? 3 : 0) << 13;
		break;
	case TypeHSW:
		/* select port clock to pipe */
		igfx->pipe[x].clksel.v = port+1-PortDPA<<29;

		if(igfx->dp[port-PortDPA].hdmi){
			/* select port clock */
			igfx->dpllsel[port-PortDPA].v = 1<<31;	/* WRPLL1 */
			igfx->pipe[x].dpll = &igfx->dpll[1];

			dpll = igfx->pipe[x].dpll;
			/* enable pll */
			dpll->ctrl.v = 1<<31;
			/* LCPLL 2700 (non ssc) reference */
			dpll->ctrl.v |= 3<<28;

			genwrpll(freq, &n2, &p1, &r2);
			dpll->ctrl.v |= n2 << 16;
			dpll->ctrl.v |= p1 << 8;
			dpll->ctrl.v |= r2;
		}else{
			/* select port clock */
			igfx->dpllsel[port-PortDPA].v = 1<<29;	/* LCPLL 1350 */
			/* keep preconfigured frequency settings, keep cdclk */
			dpll = igfx->pipe[x].dpll;
			dpll->ctrl.v &= ~(1<<31) & ~(1<<28) & ~(1<<26);
		}
		return 0;
	default:
		return -1;
	}
	cref = getcref(igfx, x);

	/* Dpll Mode select */
	dpll->ctrl.v &= ~(3<<26);
	dpll->ctrl.v |= (port == PortLCD ? 2 : 1)<<26;

	/* P2 Clock Divide */
	dpll->ctrl.v &= ~(3<<24);
	if(port == PortLCD){
		p2 = 14;
		/*
		 * Use dual-channel LVDS if the display clock is
		 * outside the range of single-channel, or it was
		 * preconfigured by the BIOS.
		 */
		if(freq > 112*MHz || (igfx->lvds.v>>4 & 3) == 3){
			p2 >>= 1;
			dpll->ctrl.v |= (1<<24);
		}
		if(genpll(freq, cref, p2, &m1, &m2, &n, &p1) < 0)
			return -1;
	} else if(issdvo(igfx, port)){
		/* the link runs at a multiple of slow dot clocks */
		freq *= igfx->sdvo[port-PortDPB].mult;
		p2 = 10;
		if(freq > 200*MHz){
			p2 >>= 1;
			dpll->ctrl.v |= (1<<24);
		}
		if(genpll(freq, cref, p2, &m1, &m2, &n, &p1) < 0)
			return -1;
	} else {
		/* generate 270MHz clock for displayport; hdmi runs at the dot clock */
		if(port >= PortDPA && !ispchhdmi(igfx, port))
			freq = 270*MHz;

		p2 = 10;
		if(freq > 270*MHz){
			p2 >>= 1;
			dpll->ctrl.v |= (1<<24);
		}
		if(genpll(freq, cref, p2, &m1, &m2, &n, &p1) < 0)
			return -1;
	}

	/* Dpll VCO Enable */
	dpll->ctrl.v |= (1<<31);

	/* Dpll Serial DVO High Speed IO clock Enable */
	if(port >= PortDPA)
		dpll->ctrl.v |= (1<<30);
	else
		dpll->ctrl.v &= ~(1<<30);

	/* VGA Mode Disable */
	if(igfx->type == TypeG45)
		dpll->ctrl.v |= (1<<28);

	dpll->fp0.v &= ~(0x3f<<16);
	dpll->fp0.v |= n << 16;
	dpll->fp0.v &= ~(0x3f<<8);
	dpll->fp0.v |= m1 << 8;
	dpll->fp0.v &= ~(0x3f<<0);
	dpll->fp0.v |= m2 << 0;

	/* FP0 P1 Post Divisor */
	dpll->ctrl.v &= ~0xFF0000;
	dpll->ctrl.v |=  0x010000<<(p1-1);

	/* FP1 P1 Post divisor */
	if(igfx->pci->did != 0x27a2 && igfx->pci->did != 0x2592){
		dpll->ctrl.v &= ~0xFF;
		dpll->ctrl.v |=  0x01<<(p1-1);
		dpll->fp1.v = dpll->fp0.v;
	}

	/* SDVO pixel multiplier, where the DPLL holds it */
	if(issdvo(igfx, port) && sdvomultreg(igfx) == 'd'){
		dpll->ctrl.v &= ~0xFF;
		dpll->ctrl.v |= (igfx->sdvo[port-PortDPB].mult-1) << 4;
	}

	return 0;
}

static int
needlanes(int freq, int lsclk, int bpp)
{
	vlong v;
	int n;

	trace("needlanes %d %d %d\n", freq, lsclk, bpp);
	v = ((vlong)freq * bpp) / 8;
	for(n=1; n<4 && v>lsclk; n<<=1, v>>=1)
		;
	trace("needlanes %d v %llud lsclk %d\n", n, v, lsclk);
	return n;
}

static void
initdatalinkmn(Trans *t, int freq, int lsclk, int lanes, int tu, int bpp)
{
	u32int m, n;

	n = 0x800000;
	m = (n * (((uvlong)freq * bpp)/8)) / ((uvlong)lsclk * lanes);

	t->dm[0].v = (tu-1)<<25 | m;
	t->dn[0].v = n;

	n = 0x80000;
	m = ((uvlong)n * freq) / lsclk;

	t->lm[0].v = m;
	t->ln[0].v = n;

	t->dm[1].v = t->dm[0].v;
	t->dn[1].v = t->dn[0].v;
	t->lm[1].v = t->lm[0].v;
	t->ln[1].v = t->ln[0].v;
}

static void
inittrans(Trans *t, Mode *m)
{
	/* clear all but 27:28 frame start delay (initialized by bios) */
	t->conf.v &= 3<<27;

	/* trans/pipe enable */
	t->conf.v |= 1<<31;

	/* trans/pipe timing */
	t->ht.v = (m->ht - 1)<<16 | (m->x - 1);
	t->hs.v = (m->ehs - 1)<<16 | (m->shs - 1);
	t->vt.v = (m->vt - 1)<<16 | (m->y - 1);
	t->vs.v = (m->vre - 1)<<16 | (m->vrs - 1);

	t->hb.v = t->ht.v;
	t->vb.v = t->vt.v;

	t->vss.v = 0;
}

static void
initpipe(Igfx *igfx, Pipe *p, Mode *m, int bpc, int port)
{
	static uchar bpctab[4] = { 8, 10, 6, 12 };
	int i, tu, lanes;
	Fdi *fdi;

	/* source image size */
	p->src.v = (m->x - 1)<<16 | (m->y - 1);

	if(p->pfit != nil){
		/* panel fitter off */
		p->pfit->ctrl.v &= ~(1<<31);
		p->pfit->winpos.v = 0;
		p->pfit->winsize.v = 0;
	}

	/* enable and set monitor timings for cpu pipe */
	inittrans(p, m);

	/* default for displayport */
	lanes = needlanes(m->frequency, 270*MHz, 3*bpc);
	tu = 64;

	fdi = p->fdi;
	if(fdi->rxctl.a != 0){
		/* enable and set monitor timings for transcoder */
		inittrans(fdi, m);

		/* tx port width selection */
		fdi->txctl.v &= ~(7<<19);
		fdi->txctl.v |= (lanes-1)<<19;

		/* rx port width selection */
		fdi->rxctl.v &= ~(7<<19);
		fdi->rxctl.v |= (lanes-1)<<19;
		/* bits per color for transcoder */
		for(i=0; i<nelem(bpctab); i++){
			if(bpctab[i] == bpc){
				fdi->rxctl.v &= ~(7<<16);
				fdi->rxctl.v |= i<<16;
				fdi->dpctl.v &= ~(7<<9);
				fdi->dpctl.v |= i<<9;
				break;
			}
		}

		/* enhanced framing on */
		fdi->rxctl.v |= (1<<6);
		fdi->txctl.v |= (1<<18);

		/* tusize 1 and 2 */
		fdi->rxtu[0].v = (tu-1)<<25;
		fdi->rxtu[1].v = (tu-1)<<25;
		initdatalinkmn(fdi, m->frequency, 270*MHz, lanes, tu, 3*bpc);
	}else if(igfx->type == TypeHSW){
		p->dpctl.v &= 0xf773733e;	/* mbz */
		/* transcoder enable */
		p->dpctl.v |= 1<<31;
		/* DDI select (ignored by eDP) */
		p->dpctl.v &= ~(7<<28);
		p->dpctl.v |= (port-PortDPA)<<28;
		/* displayport SST or hdmi mode */
		p->dpctl.v &= ~(7<<24);
		if(!igfx->dp[port-PortDPA].hdmi)
			p->dpctl.v |= 2<<24;
		/* sync polarity */
		p->dpctl.v |= 3<<16;
		if(m->hsync == '-')
			p->dpctl.v ^= 1<<16;
		if(m->vsync == '-')
			p->dpctl.v ^= 1<<17;
		/* eDP input select: always on power well */
		p->dpctl.v &= ~(7<<12);
		/* dp port width */
		if(igfx->dp[port-PortDPA].hdmi)
			lanes = 4;
		else{
			p->dpctl.v &= ~(7<<1);
			p->dpctl.v |= lanes-1 << 1;
		}
	}

	/* bits per color for cpu pipe */
	for(i=0; i<nelem(bpctab); i++){
		if(bpctab[i] == bpc){
			if(igfx->type == TypeHSW){
				p->dpctl.v &= ~(7<<20);
				p->dpctl.v |= i<<20;
			}else{
				p->conf.v &= ~(7<<5);
				p->conf.v |= i<<5;
			}
			break;
		}
	}
	/* fewer bits than the plane's 8: dither, spatially (pch) */
	if(igfx->type != TypeHSW && igfx->type != TypeG45){
		p->conf.v &= ~(1<<4 | 3<<2);
		if(bpc < 8)
			p->conf.v |= 1<<4;
	}
	initdatalinkmn(p, m->frequency, 270*MHz, lanes, tu, 3*bpc);
}

/* route the port for the mode; returns its pipe */
static int
initport(Igfx *igfx, Mode *m, int port, int *bpcp)
{
	int x, nl, bpc;
	Reg *r;

	x = 0;
	bpc = 8;	/* bits per color channel */

	switch(port){
	default:
	Badport:
		error("%s: display #%d not supported\n", igfx->ctlr->name, port+1);
		break;

	case PortVGA:
		if(igfx->type == TypeHSW)	/* unimplemented */
			goto Badport;
		if(igfx->type == TypeG45)
			x = (igfx->adpa.v >> 30) & 1;
		else
			x = (igfx->adpa.v >> 29) & 3;
		igfx->adpa.v |= (1<<31);
		if(igfx->type == TypeG45){
			igfx->adpa.v &= ~(3<<10);	/* Monitor DPMS: on */

			igfx->adpa.v &= ~(1<<15);	/* ADPA Polarity Select */
		}
		/* sync polarity: active high unless the mode says - */
		igfx->adpa.v |= 3<<3;
		if(m->hsync == '-')
			igfx->adpa.v ^= 1<<3;
		if(m->vsync == '-')
			igfx->adpa.v ^= 1<<4;
		break;

	case PortLCD:
		if(igfx->type == TypeHSW)
			goto Badport;
		if(igfx->type == TypeG45 || igfx->type == TypeILK)
			x = (igfx->lvds.v >> 30) & 1;
		else
			x = (igfx->lvds.v >> 29) & 3;
		igfx->lvds.v |= (1<<31);
		igfx->ppcontrol.v |= 5;

		if(igfx->type == TypeG45){
			igfx->lvds.v &= ~(1<<24);	/* data format select 18/24bpc */

			igfx->lvds.v &= ~(3<<20);
			if(m->hsync == '-')
				igfx->lvds.v ^= 1<<20;
			if(m->vsync == '-')
				igfx->lvds.v ^= 1<<21;

			igfx->lvds.v |= (1<<15);	/* border enable */
		}else if((igfx->lvds.v & 3<<6) != 3<<6){
			/*
			 * the A3 pair off, as the firmware left it: an
			 * 18 bit panel, 6 bits a colour, dithered from 8
			 */
			bpc = 6;
		}
		break;

	case PortDPA:
	case PortDPB:
	case PortDPC:
	case PortDPD:
	case PortDPE:
		if(issdvo(igfx, port)){
			x = initsdvo(igfx, port, m);
			break;
		}
		if(ispchhdmi(igfx, port)){
			r = &igfx->hdmi[port - PortDPA].ctl;
			/* transcoder select (CPT: 2 bits), as for the DAC */
			if(igfx->type == TypeILK)
				x = (r->v >> 30) & 1;
			else
				x = (r->v >> 29) & 3;
			/* port enable, 8 bpc, DVI signalling (no infoframes), no audio */
			r->v |= 1<<31;
			r->v &= ~(7<<26 | 3<<10 | 1<<9 | 1<<6);
			r->v |= 2<<10;	/* TMDS encoding */
			/* sync polarity: active high unless the mode says - */
			r->v |= 3<<3;
			if(m->hsync == '-')
				r->v ^= 1<<3;
			if(m->vsync == '-')
				r->v ^= 1<<4;
			break;
		}
		r = &igfx->dp[port - PortDPA].ctl;
		if(r->a == 0)
			goto Badport;
		/* port enable */
		r->v |= 1<<31;
		/* use PIPE_A for displayport */
		x = 0;

		if(igfx->type == TypeHSW){
			if(port == PortDPA){
				int c;

				/* only enable panel for eDP */
				igfx->ppcontrol.v |= 5;
				/* use eDP pipe */
				x = 3;
				c = rr(igfx, igfx->pipe[x].dpctl.a);
				if((c & 7<<20) == 2<<20)	/* 0 is bpc=8 */
					bpc = 6;
			}

			/* reserved MBZ */
			r->v &= ~(7<<28) & ~(1<<26) & ~(63<<19) & ~(3<<16) & ~(15<<11) & ~(1<<7) & ~31;
			/* displayport SST mode */
			r->v &= ~(1<<27);
			/* enable with training pattern 1 armed */
			r->v &= ~(7<<8);
			if(igfx->dp[port-PortDPA].hdmi){
				/* hdmi: do not configure displayport */
				r->a = 0;
				r->v &= ~(1<<31);
			}

			r = &igfx->dp[port - PortDPA].bufctl;
			/* buffer enable */
			r->v |= 1<<31;
			/* reserved MBZ */
			r->v &= ~(7<<28) & ~(127<<17) & ~(255<<8) & ~(3<<5);
			/* dp port width */
			r->v &= ~(15<<1);
			if(!igfx->dp[port-PortDPA].hdmi){
				nl = needlanes(m->frequency, 270*MHz, 3*bpc);
				/* x4 unsupported on port e */
				if(nl > 2 && port == PortDPE)
					goto Badport;
				r->v |= nl-1 << 1;
			}
			/* grab lanes shared with port e when using port a */
			if(port == PortDPA)	// FIXME: shoudn't be touched?
				r->v |= 1<<4;
			else if(port == PortDPE)
				igfx->dp[0].bufctl.v &= ~(1<<4);
			/* port reversal: off */
			r->v &= ~(1<<16);

			/* buffer translation (vsl/pel) */
			r = igfx->dp[port - PortDPA].buftrans;
			r[1].v  = 0x0006000E;	r[0].v  = 0x00FFFFFF;
			r[3].v  = 0x0005000A;	r[2].v  = 0x00D75FFF;
			r[5].v  = 0x00040006;	r[4].v  = 0x00C30FFF;
			r[7].v  = 0x000B0000;	r[6].v  = 0x80AAAFFF;
			r[9].v  = 0x0005000A;	r[8].v  = 0x00FFFFFF;
			r[11].v = 0x000C0004;	r[10].v = 0x00D75FFF;
			r[13].v = 0x000B0000;	r[12].v = 0x80C30FFF;
			r[15].v = 0x00040006;	r[14].v = 0x00FFFFFF;
			r[17].v = 0x000B0000;	r[16].v = 0x80D75FFF;
			r[19].v = 0x00040006;	r[18].v = 0x00FFFFFF;
			break;
		}

		if(port == PortDPE)
			goto Badport;

		/* port width selection */
		r->v &= ~(7<<19);
		r->v |= needlanes(m->frequency, 270*MHz, 3*bpc)-1 << 19;

		/* port reversal: off */
		r->v &= ~(1<<15);
		/* reserved MBZ */
		r->v &= ~(15<<11);
		/* displayport transcoder */
		if(port == PortDPA){
			/* reserved MBZ */
			r->v &= ~(15<<10);
			/* pll frequency: 270mhz */
			r->v &= ~(3<<16);
			/* pll enable */
			r->v |= 1<<14;
			/* pipe select */
			r->v &= ~(3<<29);
			r->v |= x<<29;
		} else if(igfx->pipe[x].fdi->dpctl.a != 0){
			/* reserved MBZ */
			r->v &= ~(15<<11);
			/* audio output: disable */
			r->v &= ~(1<<6);
			/* transcoder displayport configuration */
			r = &igfx->pipe[x].fdi->dpctl;
			/* transcoder enable */
			r->v |= 1<<31;
			/* port select: B,C,D */
			r->v &= ~(3<<29);
			r->v |= (port-PortDPB)<<29;
		}
		/* sync polarity */
		r->v |= 3<<3;
		if(m->hsync == '-')
			r->v ^= 1<<3;
		if(m->vsync == '-')
			r->v ^= 1<<4;
		break;
	}
	*bpcp = bpc;
	return x;
}

/*
 * plane, cursor, clock and timings of pipe x for the mode on port;
 * the plane scans src from byte off of the framebuffer, the panel
 * fitter scales it to m if they differ
 */
/*
 * The 915 and 945 address a display plane by DSPxADDR (0x70184)
 * alone; gen4 on split it into DSPxSURF and DSPxLINOFF.
 */
static int
planeaddr(Igfx *igfx)
{
	switch(igfx->pci->did){
	case 0x2582:	/* 915G */
	case 0x2592:	/* 915GM */
	case 0x2772:	/* 945G */
	case 0x27a2:	/* 945GM */
	case 0x27ae:	/* 945GME */
		return 1;
	}
	return 0;
}

static void
setpipe(Igfx *igfx, Vga *vga, int x, int port, Mode *m, Mode *src, int bpc, int ox, int oy)
{
	Pipe *p;
	ulong off;
	int w;

	p = &igfx->pipe[x];

	/* plane enable, 32bit BGRX 8:8:8 */
	p->dsp->cntr.v = (1<<31) | (6<<26);
	if(igfx->type == TypeG45)
		p->dsp->cntr.v |= x<<24;	/* pipe assign */
	else
		p->dsp->cntr.v &= ~511;	/* mbz */

	/* stride must be 64 byte aligned; an extended screen's spans both */
	w = vga->extmode != nil ? vga->virtx : src->x;
	p->dsp->stride.v = w * (src->z / 8);
	p->dsp->stride.v += 63;
	p->dsp->stride.v &= ~63;

	/* virtual width in pixels */
	vga->virtx = p->dsp->stride.v / (src->z / 8);

	/* where in the screen the plane starts: an extended screen's part */
	off = oy * p->dsp->stride.v + ox * (src->z / 8);

	/* plane position and size */
	p->dsp->pos.v = 0;
	p->dsp->size.v = (src->y - 1)<<16 | (src->x - 1);	/* sic */

	/* surface 4K aligned, the rest of off linear; before gen4 one address */
	if(planeaddr(igfx)){
		p->dsp->surf.v = 0;
		p->dsp->linoff.v = off;
	}else{
		p->dsp->surf.v = off & ~4095;
		p->dsp->linoff.v = off & 4095;
	}
	p->dsp->tileoff.v = 0;
	p->dsp->leftsurf.v = 0;

	/* cursor plane off */
	p->cur->cntr.v = 0;
	if(igfx->type == TypeG45)
		p->cur->cntr.v |= x<<28;	/* pipe assign */
	p->cur->pos.v = 0;
	p->cur->base.v = 0;

	if(initdpll(igfx, x, m->frequency, port) < 0)
		error("%s: frequency %d out of range\n", igfx->ctlr->name, m->frequency);

	initpipe(igfx, p, m, bpc, port);

	if(src->x != m->x || src->y != m->y)
		pfitscale(igfx, x, src, m);
}

/*
 * Scale pipe x's source src up to the monitor's mode m with
 * the pipe's panel fitter (PCH chips), keeping the aspect.
 */
static void
pfitscale(Igfx *igfx, int x, Mode *src, Mode *m)
{
	Pipe *p;
	Pfit *f;
	int w, h;

	p = &igfx->pipe[x];
	f = &igfx->pfit[x];
	if(f->ctrl.a == 0)
		error("%s: pipe %c has no panel fitter\n", igfx->ctlr->name, 'a'+x);
	p->pfit = f;
	p->src.v = (src->x - 1)<<16 | (src->y - 1);

	w = m->x;
	h = m->y;
	if(src->x * m->y > m->x * src->y)
		h = (src->y * m->x / src->x) & ~1;
	else
		w = (src->x * m->y / src->y) & ~1;
	f->winpos.v = (m->x - w)/2 << 16 | (m->y - h)/2;
	f->winsize.v = w<<16 | h;
	f->ctrl.v = 1<<31 | 1<<23;	/* enable, medium 3x3 filter */
	if(igfx->type == TypeIVB)
		f->ctrl.v |= x<<29;	/* pipe select */
	trace("%s: pipe %c: %dx%d scaled to %dx%d at %d,%d\n", igfx->ctlr->name, 'a'+x,
		src->x, src->y, w, h, (m->x - w)/2, (m->y - h)/2);
}

/* the second port of a mirror goes to pipe want */
static int
movepipe(Igfx *igfx, int port, int x, int want)
{
	Reg *r;

	if(x == want)
		return x;
	/* before the switch: a PCH's HDMI ports share numbers with G45's SDVO */
	if(ispchhdmi(igfx, port))
		r = &igfx->hdmi[port-PortDPA].ctl;
	else switch(port){
	case PortVGA:
		r = &igfx->adpa;
		break;
	case PortLCD:
		r = &igfx->lvds;
		break;
	case PortDPB:
		r = &igfx->sdvob;
		break;
	case PortDPC:
		r = &igfx->sdvoc;
		break;
	default:
		error("%s: display #%d can't move to pipe %c\n", igfx->ctlr->name, port+1, 'a'+want);
		return x;
	}
	if(port >= PortDPA && igfx->type != TypeG45 && !ispchhdmi(igfx, port))
		error("%s: display #%d can't move to pipe %c\n", igfx->ctlr->name, port+1, 'a'+want);
	/* pipe select; transcoder select on the PCH (CPT: 2 bits) */
	if(igfx->type == TypeSNB || igfx->type == TypeIVB){
		r->v &= ~(3<<29);
		r->v |= want<<29;
	}else{
		r->v &= ~(1<<30);
		r->v |= want<<30;
	}
	return want;
}

/*
 * VESA CVT timings (not reduced blanking) for a size at 60 Hz:
 * what a monitor that doesn't list the size most likely takes,
 * an analog one in particular, which places the picture by them.
 */
static Mode*
cvtmode(Mode *m)
{
	enum { Cellgran = 8, Minvporch = 3, Minvsyncbp = 550, Hsyncpct = 8 };
	double hperiod, duty;
	int x, vsync, vsyncbp, vt, hblank, ht, hsync, hfront;
	Mode *n;

	x = (m->x + Cellgran-1) / Cellgran * Cellgran;
	if(m->y % 3 == 0 && m->y*4/3 == x)
		vsync = 4;
	else if(m->y % 9 == 0 && m->y*16/9 == x)
		vsync = 5;
	else if(m->y*16/10 == x)
		vsync = 6;
	else if(m->y % 4 == 0 && m->y*5/4 == x)
		vsync = 7;
	else
		vsync = 10;

	hperiod = (1e6/60 - Minvsyncbp) / (m->y + Minvporch);	/* µs */
	vsyncbp = Minvsyncbp / hperiod + 1;
	if(vsyncbp < vsync + Minvporch)
		vsyncbp = vsync + Minvporch;
	vt = m->y + vsyncbp + Minvporch;

	duty = 30 - 300*hperiod/1000;
	if(duty < 20)
		duty = 20;
	hblank = (int)(x*duty/(100-duty) / (2*Cellgran)) * 2*Cellgran;
	ht = x + hblank;
	hsync = (int)(Hsyncpct*ht/100 / Cellgran) * Cellgran;
	hfront = hblank - hsync - hblank/2;

	n = alloc(sizeof *n);
	*n = *m;
	n->frequency = (int)(ht/hperiod / 0.25) * 250000;
	n->ht = ht;
	n->shs = n->shb = x + hfront;
	n->ehs = n->ehb = x + hfront + hsync;
	n->vt = vt;
	n->vrs = m->y + Minvporch;
	n->vre = n->vrs + vsync;
	n->hsync = '-';
	n->vsync = '+';
	return n;
}

/*
 * Whether a port can show a mirror from the other pipe:
 * two-pipe chips, on the ports movepipe can move.
 */
static int
canmirror(Igfx *igfx, int port)
{
	switch(igfx->type){
	case TypeG45:
	case TypeILK:
	case TypeSNB:
	case TypeIVB:
		break;
	case TypeSKL:	/* beside the panel on pipe A */
		return port > PortDPA && port <= PortDPD
			&& (igfx->pipe[3].conf.v & 1<<31) != 0
			&& (igfx->pipe[3].dpctl.v>>12 & 7) != 5
			&& (igfx->pipe[3].dpctl.v>>12 & 7) != 6;
	default:
		return 0;
	}
	if(port == PortVGA || port == PortLCD)
		return 1;
	return issdvo(igfx, port) || ispchhdmi(igfx, port);
}

/*
 * The mirror's mode. Where the pipe can scale (scale), the
 * monitor's preferred EDID mode, larger or smaller than the picture:
 * monitors show their own mode best. Else the same size in the
 * monitor's own timings if its EDID lists them, else the
 * standard ones.
 */
static Mode*
mirrormode(Vga *vga, int port, Mode *m, int scale)
{
	Modelist *l, *b;
	Mode *n;

	if(vga->edid[port] == nil)
		return cvtmode(m);
	/* the first detailed timing, the preferred, heads the list */
	b = scale ? vga->edid[port]->modelist : nil;
	if(b != nil && (b->x != m->x || b->y != m->y))
		l = b;
	else
		for(l = vga->edid[port]->modelist; l != nil; l = l->next)
			if(l->x == m->x && l->y == m->y)
				break;
	if(l != nil){
		n = alloc(sizeof *n);
		*n = l->Mode;
		n->z = m->z;
		strcpy(n->chan, m->chan);
		if(n->shs == 0)
			n->shs = n->shb;
		if(n->ehs == 0)
			n->ehs = n->ehb;
		return n;
	}
	return cvtmode(m);
}

static int	samemode(Igfx*);
void	checkgtt(Igfx*, Mode*);
static void	loadblitring(Igfx*, Mode*);

/*
 * Skylake: the firmware set the panel's mode (or a kernel before this
 * one kept it), and only that one can be had: the pipe that shows it
 * stays as it is.  But the firmware leaves the cursor no part of the
 * display buffer, and without one it does not show: it gets the last
 * 32 blocks of the plane's, as many as Linux gives it.  Both take
 * pixels at the same rate, so the plane's watermarks do for it.
 *
 * A monitor on HDMI or DisplayPort goes on pipe B, from a PLL the
 * panel does not use.  Each pipe gets half of the display buffer then.  The order
 * things are switched on in is the PRM's, and Linux's.
 */
enum {
	Monpll		= 2,		/* the monitor's PLL */
	Curblocks	= 32,
	Halfblocks	= 446,		/* the display buffer has 892 */
	Wmon		= 1<<31,

	Pwrwell		= 0x45404,	/* PWR_WELL_CTL2: requests, and beside them the states */
	Pllctl1		= 0x6C058,	/* DPLL_CTRL1 */
	Pllctl2		= 0x6C05C,	/* DPLL_CTRL2 */
	Pllstat		= 0x6C060,	/* DPLL_STATUS */
	Balance		= 0x6C00C,	/* DISPIO_CR_TX_BMU_CR0 */
	Pcode		= 0x138124,	/* GEN6_PCODE_MAILBOX, its data after it */
	Maxdot		= 337500000,	/* the display clock's */
	Hdmitrans	= 9,		/* the DDI's buffer translation for HDMI */
};

/* the plane and the cursor share n blocks of the display buffer from start */
static void
initsklbuf(Pipe *p, int start, int n)
{
	int i, end;

	end = start+n-1;
	p->cur->buf.v = end<<16 | end-Curblocks+1;
	end -= Curblocks;
	p->dsp->buf.v = end<<16 | start;
	for(i=0; i<nelem(p->dsp->wm); i++){
		if((p->dsp->wm[i].v & 0x3FF) >= Curblocks || (p->dsp->wm[i].v & 0x3FF) > end-start)
			p->dsp->wm[i].v &= ~Wmon;
		p->cur->wm[i].v = p->dsp->wm[i].v;
	}
}

/*
 * The PLL: 24 MHz times an integer and a fraction is near a central
 * frequency, at most 1% above it or 6% below, and that divided by
 * p0 p1 p2 is five times the dot clock.  Even dividers are preferred.
 */
static int
initsklpll(Dpll *d, int freq)
{
	static uchar div[] = {
		4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44,
		48, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90,
		92, 96, 98, 0, 3, 5, 7, 9, 15, 21, 35, 0,
	};
	static struct { vlong hz; int code; } mid[] = {
		8400000000LL, 3,
		9000000000LL, 1,
		9600000000LL, 0,
	};
	static uchar kcode[] = { 0, 3, 1, 2, 0, 0 }, pcode[] = { 0, 0, 1, 2, 0, 0, 0, 4 };
	int i, j, p, best, bmid, p0, p1, p2;
	vlong dco, dev, bdev;

	best = bmid = 0;
	bdev = 0;
	for(i=0; i<nelem(div) && (div[i] != 0 || best == 0); i++){
		p = div[i];
		dco = 5LL*freq*p;
		for(j=0; j<nelem(mid); j++){
			dev = (dco - mid[j].hz)*10000/mid[j].hz;
			if(dev > 100 || dev < -600)
				continue;
			if(dev < 0)
				dev = -dev;
			if(best == 0 || dev < bdev){
				bdev = dev;
				best = p;
				bmid = j;
			}
		}
	}
	if(best == 0)
		return -1;

	/* p0 is 1, 2, 3 or 7; p2 1, 2, 3 or 5; p1 not 1 only with p0 2 or p2 2 */
	p1 = 1;
	if(best%2 != 0){
		p0 = best%7 == 0 ? 7 : best%3 == 0 ? 3 : 1;
		p2 = best/p0;
	}else if(best <= 6 || best == 10){
		p0 = 2;
		p2 = best/2;
	}else{
		p2 = 2;
		p0 = best%4 == 0 ? 2 : best%3 == 0 ? 3 : 7;
		p1 = best/2/p0;
	}
	dco = 5LL*freq*best;
	i = dco/(24*MHz);
	j = (dco - i*(24LL*MHz))*0x8000/(24*MHz);
	d->fp0.v = 1<<31 | j<<9 | i;
	d->fp1.v = p1<<8 | (p1 != 1)<<7 | kcode[p2]<<5 | pcode[p0]<<2 | mid[bmid].code;
	d->ctrl.v |= 1<<31;
	return 0;
}

/* the PLL port d (A is 0) takes its clock from */
static int
sklpll(Igfx *igfx, int d)
{
	return rr(igfx, Pllctl2)>>3*d+1 & 3;
}

/* DisplayPort's rates: a lane's bytes a second, and DPLL_CTRL1's code */
static struct {
	int	rate;
	int	code;
} dprates[] = {
	162*MHz, 2,
	270*MHz, 1,
	540*MHz, 0,
};

/* all the lanes the monitor has, at the lowest rate that will do */
static int
initskllink(Pipe *p, Dp *dp, int freq)
{
	int i;

	dp->lanes = dp->dpcd[2] & 0x1F;
	if(dp->lanes != 1 && dp->lanes != 2)
		dp->lanes = 4;
	for(i=0; i<nelem(dprates) && dprates[i].rate <= dp->dpcd[1]*(27*MHz); i++)
		if(3LL*freq <= (vlong)dprates[i].rate*dp->lanes){
			dp->rate = dprates[i].rate;
			initdatalinkmn(p, freq, dp->rate, dp->lanes, 64, 24);
			return 0;
		}
	return -1;
}

/* the monitor on port in mode m, on pipe B, showing the screen from ox, oy */
static void
initsklmon(Igfx *igfx, Mode *m, int port, int ox, int oy)
{
	Pipe *p, *a;
	Dp *dp;
	int d, n;

	d = port - PortDPA;
	dp = &igfx->dp[d];
	p = &igfx->pipe[1];
	a = &igfx->pipe[3];

	if(sklpll(igfx, 0) == Monpll)
		error("%s: the panel has PLL %d\n", igfx->ctlr->name, Monpll);
	if(dp->hdmi)
		n = m->frequency > 300*MHz ? -1 : initsklpll(&igfx->dpll[Monpll], m->frequency);
	else
		n = m->frequency > Maxdot ? -1 : initskllink(p, dp, m->frequency);
	if(n < 0)
		error("%s: frequency %d out of range\n", igfx->ctlr->name, m->frequency);
	inittrans(p, m);
	p->src.v = (m->x - 1)<<16 | (m->y - 1);
	p->clksel.v = d+1<<29;
	/* the port, DisplayPort or DVI signalling (no infoframes), 8 bits a colour, sync polarity */
	p->dpctl.v = 1<<31 | d<<28;
	if(dp->hdmi)
		p->dpctl.v |= 1<<24;
	else
		p->dpctl.v |= 2<<24 | dp->lanes-1<<1;
	if(m->vsync != '-')
		p->dpctl.v |= 1<<17;
	if(m->hsync != '-')
		p->dpctl.v |= 1<<16;

	p->dsp->cntr.v = a->dsp->cntr.v;
	p->dsp->stride.v = a->dsp->stride.v;
	p->dsp->pos.v = 0;
	p->dsp->size.v = (m->y - 1)<<16 | (m->x - 1);
	p->dsp->tileoff.v = oy<<16 | ox;
	p->dsp->surf.v = 0;
	p->cur->cntr.v = 0;

	/* the first watermark: 8 µs of pixels, in blocks and in lines */
	n = 8LL*m->frequency*4/MHz/512 + 2;
	for(d=0; d<nelem(p->dsp->wm); d++)
		p->dsp->wm[d].v = 0;
	p->dsp->wm[0].v = Wmon | (8LL*m->frequency/MHz/m->ht + 1)<<14 | n;
	initsklbuf(p, Halfblocks, Halfblocks);

	dp->bufctl.v |= 1<<31;
}

static void
initskl(Vga *vga, Ctlr *ctlr)
{
	Igfx *igfx;
	Mode *m, *m2;
	Pipe *p;
	char *val, *mirror, *extend;
	int x, w, h, port, start, end;

	igfx = vga->private;
	m = vga->mode;

	/* the panel's pipe, or else the first that is on; the others go off */
	p = &igfx->pipe[3];
	for(x=0; x<igfx->npipe && (p->conf.v & 1<<31) == 0; x++)
		p = &igfx->pipe[x];
	if((p->conf.v & 1<<31) == 0)
		error("%s: no display is on\n", ctlr->name);
	for(x=0; x<igfx->npipe; x++)
		if(p != &igfx->pipe[x])
			igfx->pipe[x].conf.v &= ~(1<<31);
	if(p == &igfx->pipe[3]){
		for(x=1; x<nelem(igfx->dp); x++)
			igfx->dp[x].bufctl.v &= ~(1<<31);
		if((val = dbattr(m->attr, "display")) != nil && atoi(val)-1 != PortDPA)
			error("%s: display #%s can only be beside the panel\n", ctlr->name, val);
	}

	mirror = dbattr(m->attr, "mirror");
	if(mirror != nil && !canmirror(igfx, atoi(mirror)-1)){
		if(!vga->automirror)
			error("%s: display #%s can't mirror the panel\n", ctlr->name, mirror);
		trace("%s: no mirror on display #%s\n", ctlr->name, mirror);
		mirror = nil;
	}
	extend = dbattr(m->attr, "extend");
	if(extend != nil && (vga->extmode == nil || !canmirror(igfx, atoi(extend)-1)))
		error("%s: display #%s can't extend the screen\n", ctlr->name, extend);

	w = (p->src.v>>16 & 0x1FFF) + 1;
	h = (p->src.v & 0xFFF) + 1;
	if(m->x != w || m->y != h || extend == nil && (vga->virtx != w || vga->virty != h))
		error("%s: only the firmware's mode, %dx%d, can be set\n", ctlr->name, w, h);
	if((p->dsp->cntr.v & (1<<31 | 15<<24 | 7<<10)) != (1<<31 | 4<<24)
	|| (p->dsp->surf.v & ~0xFFF) != 0)
		error("%s: the firmware's framebuffer is not a plain one\n", ctlr->name);

	/* the stride counts 64 bytes; an extended screen's spans both */
	p->dsp->stride.v = (vga->virtx*4 + 63)/64;
	vga->virtx = p->dsp->stride.v*64/4;
	p->dsp->tileoff.v = vga->orgy[0]<<16 | vga->orgx[0];

	/* first and last block */
	start = p->dsp->buf.v & 0x3FF;
	end = p->dsp->buf.v>>16 & 0x3FF;
	if((p->cur->buf.v>>16 & 0x3FF) > end)
		end = p->cur->buf.v>>16 & 0x3FF;
	if((mirror != nil || extend != nil) && end >= Halfblocks)
		initsklbuf(p, 0, Halfblocks);
	else if((p->cur->buf.v>>16 & 0x3FF) == 0)
		initsklbuf(p, start, end-start+1);
	if((p->dsp->wm[0].v & Wmon) == 0)
		error("%s: no room for the cursor in the display buffer\n", ctlr->name);
	p->cur->cntr.v = 0;

	if(mirror != nil){
		port = atoi(mirror)-1;
		m2 = mirrormode(vga, port, m, 0);
		trace("%s: mirror on display #%d, %d Hz dot clock\n", ctlr->name, port+1, m2->frequency);
		initsklmon(igfx, m2, port, 0, 0);
	}
	if(extend != nil){
		port = atoi(extend)-1;
		m2 = vga->extmode;
		trace("%s: extend on display #%d, %dx%d at %d,%d, %d Hz dot clock\n", ctlr->name,
			port+1, m2->x, m2->y, vga->orgx[1], vga->orgy[1], m2->frequency);
		initsklmon(igfx, m2, port, vga->orgx[1], vga->orgy[1]);
	}
	ctlr->flag |= Finit;
}

static int
sklwait(Igfx *igfx, u32int a, u32int mask, u32int v)
{
	int i;

	for(i=0; i<100; i++){
		if((rr(igfx, a) & mask) == v)
			return 0;
		sleep(1);
	}
	trace("%s: %#ux is %#ux\n", igfx->ctlr->name, a, rr(igfx, a));
	return -1;
}

/* power well 2: pipes B and C, and the ports but the panel's */
static int
sklwell2(Igfx *igfx)
{
	csr(igfx, Pwrwell, 0, 1<<31);
	return sklwait(igfx, Pwrwell, 1<<30, 1<<30);
}

/*
 * While the power unit changes the memory's clock (SAGV), the display
 * can't read memory for 30 us.  It may do so only if every plane has a
 * watermark for a wait that long, and the firmware's and ours are for
 * the shortest: a pipe can run dry, and that can hang the machine, with
 * no message.  Ask the power unit to keep the clock, until it agrees.
 */
static int
sklkeepmem(Igfx *igfx)
{
	int i;

	for(i=0; i<100; i++){
		if(sklwait(igfx, Pcode, 1<<31, 0) < 0)
			return -1;
		wr(igfx, Pcode+4, 0);
		wr(igfx, Pcode+8, 0);
		wr(igfx, Pcode, 1<<31 | 0x21);
		if(sklwait(igfx, Pcode, 1<<31, 0) < 0 || rr(igfx, Pcode) & 0xFF)
			return -1;
		if(rr(igfx, Pcode+4) & 1)
			return 0;
		sleep(1);
	}
	return -1;
}

/* a port off, its power and its PLL */
static void
sklportoff(Igfx *igfx, int d)
{
	int k;

	csr(igfx, igfx->dp[d].bufctl.a, 1<<31, 0);
	csr(igfx, igfx->dp[d].ctl.a, 1<<31 | 7<<8, 0);
	sklwait(igfx, igfx->dp[d].bufctl.a, 1<<7, 1<<7);
	k = sklpll(igfx, d);
	csr(igfx, Pllctl2, 0, 1<<15+d);
	csr(igfx, Pwrwell, 2<<2+2*d, 0);
	if(k != 0 && k != sklpll(igfx, 0))
		csr(igfx, igfx->dpll[k].ctrl.a, 1<<31, 0);
}

/* a pipe off, B or C, and the port it feeds */
static void
sklpipeoff(Igfx *igfx, int x)
{
	Pipe *p;
	int d;

	p = &igfx->pipe[x];
	if((rr(igfx, p->conf.a) & 1<<31) == 0)
		return;
	d = rr(igfx, p->dpctl.a)>>28 & 7;
	wr(igfx, p->cur->cntr.a, 0);
	wr(igfx, p->cur->base.a, 0);	/* arm */
	wr(igfx, p->dsp->cntr.a, 0);
	wr(igfx, p->dsp->surf.a, 0);	/* arm */
	sleep(50);			/* a frame */
	csr(igfx, p->conf.a, 1<<31, 0);
	sklwait(igfx, p->conf.a, 1<<30, 0);
	wr(igfx, p->dpctl.a, 0);
	wr(igfx, p->clksel.a, 0);
	if(d >= 1 && d <= 3)
		sklportoff(igfx, d);
}

/* a pipe's part of the display buffer, and its watermarks; its plane as init has it */
static void
loadsklplane(Igfx *igfx, Pipe *p)
{
	int i;

	/* the cursor off, the plane out of its blocks, then the cursor's */
	loadreg(igfx, p->cur->cntr);
	wr(igfx, p->cur->base.a, 0);	/* arm */
	for(i=0; i<nelem(p->dsp->wm); i++)
		loadreg(igfx, p->dsp->wm[i]);
	wr(igfx, p->dsp->wm[0].a+0x28, 0);	/* PLANE_WM_TRANS: off */
	loadreg(igfx, p->dsp->buf);
	loadreg(igfx, p->dsp->cntr);
	loadreg(igfx, p->dsp->stride);
	loadreg(igfx, p->dsp->tileoff);
	loadreg(igfx, p->dsp->pos);
	loadreg(igfx, p->dsp->size);
	loadreg(igfx, p->dsp->surf);	/* arm */
	sleep(50);			/* a frame */
	for(i=0; i<nelem(p->cur->wm); i++)
		loadreg(igfx, p->cur->wm[i]);
	loadreg(igfx, p->cur->buf);
	wr(igfx, p->cur->base.a, 0);	/* arm */
}

static int
loadsklmon(Igfx *igfx)
{
	Pipe *p;
	Dp *dp;
	u32int cntr, a;
	int d, i, k;

	p = &igfx->pipe[1];
	d = p->dpctl.v>>28 & 7;
	dp = &igfx->dp[d];

	/* power: well 2, then the port's lanes */
	if(sklwell2(igfx) < 0)
		return -1;
	csr(igfx, Pwrwell, 0, 2<<2+2*d);
	if(sklwait(igfx, Pwrwell, 1<<2+2*d, 1<<2+2*d) < 0)
		return -1;

	/* the PLL, in HDMI mode or at the link's rate; the port's clock from it, and the pipe's from the port */
	k = Monpll;
	if(dp->hdmi){
		csr(igfx, Pllctl1, 0x3F<<6*k, 1<<6*k+5 | 1<<6*k);
		loadreg(igfx, igfx->dpll[k].fp0);
		loadreg(igfx, igfx->dpll[k].fp1);
	}else{
		for(i=0; i<nelem(dprates)-1 && dprates[i].rate != dp->rate; i++)
			;
		csr(igfx, Pllctl1, 0x3F<<6*k, dprates[i].code<<6*k+1 | 1<<6*k);
	}
	csr(igfx, igfx->dpll[k].ctrl.a, 0, 1<<31);
	if(sklwait(igfx, Pllstat, 1<<8*k, 1<<8*k) < 0)
		return -1;
	csr(igfx, Pllctl2, 1<<15+d | 3<<3*d+1, k<<3*d+1 | 1<<3*d);
	if(!dp->hdmi && loadskldp(igfx, dp) < 0)
		return -1;
	loadreg(igfx, p->clksel);

	loadreg(igfx, p->ht);
	loadreg(igfx, p->hb);
	loadreg(igfx, p->hs);
	loadreg(igfx, p->vt);
	loadreg(igfx, p->vb);
	loadreg(igfx, p->vs);
	loadreg(igfx, p->vss);
	wr(igfx, 0x6102C, 0);		/* TRANS_MULT */
	wr(igfx, 0x71030, 0);		/* PIPE_MISC: 8 bits a colour */
	if(!dp->hdmi){
		loadreg(igfx, p->dm[0]);
		loadreg(igfx, p->dn[0]);
		loadreg(igfx, p->lm[0]);
		loadreg(igfx, p->ln[0]);
		wr(igfx, 0x61410, 1<<5 | 1);	/* TRANS_MSA_MISC: 8 bits a colour, one clock */
	}
	loadreg(igfx, p->src);
	loadreg(igfx, p->dpctl);
	loadreg(igfx, p->conf);

	/* black until show */
	cntr = p->dsp->cntr.v;
	p->dsp->cntr.v &= ~(1<<31);
	loadsklplane(igfx, p);
	p->dsp->cntr.v = cntr;
	if(!dp->hdmi)
		return 0;

	/* the port: 800 mV, no emphasis, boosted */
	a = 0x64E00 + 0x60*d + 8*Hdmitrans;	/* DDI_BUF_TRANS */
	wr(igfx, a, 0x80003015);
	wr(igfx, a+4, 0xCD);
	csr(igfx, Balance, 7<<8+3*d | 1<<23+d, 1<<8+3*d);
	/* an erratum: pulse the lanes' training override first */
	a = 0x420C0 + 4*(d-1);		/* CHICKEN_TRANS */
	csr(igfx, a, 0, 3<<18);
	rr(igfx, a);
	sleep(1);
	csr(igfx, a, 3<<18, 0);
	wr(igfx, dp->bufctl.a, 1<<31);
	return sklwait(igfx, dp->bufctl.a, 1<<7, 0);
}

static int
loadskl(Vga *vga, Igfx *igfx)
{
	Mode box;
	Pipe *p;
	int x, hdmi, kept;

	kept = sklkeepmem(igfx) == 0;
	if(!kept)
		trace("%s: the memory's clock can't be kept: %#ux\n", igfx->ctlr->name, rr(igfx, Pcode));

	/* beside the panel, pipe B is set up from scratch; else the first pipe on is all there is */
	hdmi = (igfx->pipe[3].conf.v & 1<<31) != 0;
	for(x=1; x<3; x++)
		if(hdmi || (igfx->pipe[x].conf.v & 1<<31) == 0)
			sklpipeoff(igfx, x);

	box = *vga->mode;
	box.x = vga->virtx;
	box.y = vga->virty;
	checkgtt(igfx, &box);
	loadblitring(igfx, &box);

	for(x=0; x<igfx->npipe; x++){
		p = &igfx->pipe[x];
		if((p->conf.v & 1<<31) != 0 && (x != 1 || !hdmi))
			loadsklplane(igfx, p);
	}
	if(hdmi && (igfx->pipe[1].conf.v & 1<<31) != 0 && (!kept || loadsklmon(igfx) < 0)){
		sklpipeoff(igfx, 1);
		sklportoff(igfx, igfx->pipe[1].dpctl.v>>28 & 7);
		igfx->pipe[1].conf.v &= ~(1<<31);
		/* the panel is right: go on with it, if the monitor was only found */
		if(!vga->automirror)
			return -1;
	}
	return 0;
}

static void
init(Vga* vga, Ctlr* ctlr)
{
	int x, port, port2, bpc;
	char *val, *mirror, *extend;
	Igfx *igfx;
	Mode *m, *m2;

	m = vga->mode;
	if(m->z != 32)
		error("%s: unsupported color depth %d\n", ctlr->name, m->z);

	igfx = vga->private;
	if(igfx->type == TypeSKL){
		initskl(vga, ctlr);
		return;
	}

	/* disable vga */
	igfx->vgacntrl.v |= (1<<31);

	/* disable all pipes and ports */
	igfx->ppcontrol.v &= 10;	/* 15:4 mbz; unset 5<<0 */
	igfx->lvds.v &= ~(1<<31);
	igfx->adpa.v &= ~(1<<31);
	if(igfx->type == TypeG45)
		igfx->adpa.v |= (3<<10);	/* Monitor DPMS: off */
	/* PCH: keep the DAC's CRT hotplug detection on (see vga(3) vgaevent) */
	if(igfx->type == TypeILK || igfx->type == TypeSNB || igfx->type == TypeIVB)
		igfx->adpa.v = (igfx->adpa.v & ~(0x7F<<17)) | 0xF4<<16;
	igfx->sdvob.v &= ~(1<<31);
	igfx->sdvoc.v &= ~(1<<31);
	if(igfx->type == TypeHSW){
		for(x=1; x<nelem(igfx->dpll); x++)
			igfx->dpll[x].ctrl.v &= ~(1<<31);
		for(x=0; x<nelem(igfx->dpllsel); x++)
			igfx->dpllsel[x].v = 7<<29;
	}
	for(x=0; x<nelem(igfx->dp); x++){
		igfx->dp[x].ctl.v &= ~(1<<31);
		igfx->dp[x].bufctl.v &= ~(1<<31);
	}
	for(x=0; x<nelem(igfx->hdmi); x++)
		igfx->hdmi[x].ctl.v &= ~(1<<31);
	for(x=0; x<igfx->npipe; x++){
		/* disable displayport transcoders */
		igfx->pipe[x].dpctl.v &= ~(1<<31);
		igfx->pipe[x].fdi->dpctl.v &= ~(1<<31);
		if(igfx->type == TypeHSW){
			igfx->pipe[x].dpctl.v &= ~(7<<28);
			igfx->pipe[x].fdi->dpctl.v &= ~(7<<28);
		}else{
			igfx->pipe[x].dpctl.v |= (3<<29);
			igfx->pipe[x].fdi->dpctl.v |= (3<<29);
		}
		/* disable transcoder/pipe */
		igfx->pipe[x].conf.v &= ~(1<<31);
		igfx->pipe[x].fdi->conf.v &= ~(1<<31);
	}

	if((val = dbattr(m->attr, "display")) != nil){
		port = atoi(val)-1;
	}else if(dbattr(m->attr, "lcd") != nil)
		port = PortLCD;
	else
		port = PortVGA;

	trace("%s: display #%d\n", ctlr->name, port+1);

	if(igfx->type == TypeILK || igfx->type == TypeSNB || igfx->type == TypeIVB){
		igfx->drefctl.v &= ~(3<<13 | 3<<11 | 3<<9 | 3<<7 | 3);
		/* a pipe's own fitter, so load turns off one a mirror left on */
		for(x=0; x<igfx->npipe && x<nelem(igfx->pfit); x++)
			if(igfx->pipe[x].pfit == nil && igfx->pfit[x].ctrl.a != 0)
				igfx->pipe[x].pfit = &igfx->pfit[x];
	}

	/*
	 * mirror on a PCH: each transcoder gets its own DPLL
	 * (A's or B's), as the two monitors' clocks differ
	 */
	/* a mirror vgasize=auto chose is dropped where it can't be done */
	mirror = dbattr(m->attr, "mirror");
	if(mirror != nil && vga->automirror && !canmirror(igfx, atoi(mirror)-1)){
		trace("%s: no mirror on display #%s\n", ctlr->name, mirror);
		mirror = nil;
	}

	extend = dbattr(m->attr, "extend");
	if(extend != nil && (vga->extmode == nil || !canmirror(igfx, atoi(extend)-1)))
		error("%s: display #%s can't extend the screen\n", ctlr->name, extend);

	if((mirror != nil || extend != nil)
	&& (igfx->type == TypeILK || igfx->type == TypeSNB || igfx->type == TypeIVB)){
		for(x=0; x<2; x++){
			igfx->dpllsel[0].v &= ~(0xF<<(x*4));
			igfx->dpllsel[0].v |= x<<(x*4);
			igfx->pipe[x].fdi->dpll = &igfx->dpll[x];
		}
	}

	x = initport(igfx, m, port, &bpc);
	setpipe(igfx, vga, x, port, m, m, bpc, vga->orgx[0], vga->orgy[0]);

	/* mirror: a second port shows the same picture from the other pipe */
	if(mirror != nil){
		port2 = atoi(mirror)-1;
		if(igfx->type == TypeHSW || x > 1)
			error("%s: mirror not supported\n", ctlr->name);
		if(port2 == port)
			error("%s: mirror of display #%d on itself\n", ctlr->name, port+1);
		m2 = mirrormode(vga, port2, m,
			igfx->type == TypeILK || igfx->type == TypeSNB || igfx->type == TypeIVB);
		trace("%s: mirror on display #%d, %d Hz dot clock\n", ctlr->name, port2+1, m2->frequency);
		x = movepipe(igfx, port2, initport(igfx, m2, port2, &bpc), 1-x);
		setpipe(igfx, vga, x, port2, m2, m, bpc, 0, 0);
	}

	/* extend: a second port shows another part of the screen, from the other pipe */
	if(extend != nil){
		port2 = atoi(extend)-1;
		if(igfx->type == TypeHSW || x > 1)
			error("%s: extend not supported\n", ctlr->name);
		m2 = vga->extmode;
		trace("%s: extend on display #%d, %dx%d at %d,%d, %d Hz dot clock\n", ctlr->name,
			port2+1, m2->x, m2->y, vga->orgx[1], vga->orgy[1], m2->frequency);
		x = movepipe(igfx, port2, initport(igfx, m2, port2, &bpc), 1-x);
		setpipe(igfx, vga, x, port2, m2, m2, bpc, vga->orgx[1], vga->orgy[1]);
	}

	/* -iv: whether load would keep the mode, and the register in the way */
	if(vflag)
		trace("%s: mode %s\n", ctlr->name, samemode(igfx)? "set already": "to be set");

	ctlr->flag |= Finit;
}

static void
loadtrans(Igfx *igfx, Trans *t)
{
	int i;

	if(t->conf.a == 0)
		return;

	/* program trans/pipe timings */
	loadreg(igfx, t->ht);
	loadreg(igfx, t->hb);
	loadreg(igfx, t->hs);
	loadreg(igfx, t->vt);
	loadreg(igfx, t->vb);
	loadreg(igfx, t->vs);
	loadreg(igfx, t->vss);

	loadreg(igfx, t->dm[0]);
	loadreg(igfx, t->dn[0]);
	loadreg(igfx, t->lm[0]);
	loadreg(igfx, t->ln[0]);
	loadreg(igfx, t->dm[1]);
	loadreg(igfx, t->dn[1]);
	loadreg(igfx, t->lm[1]);
	loadreg(igfx, t->ln[1]);

	if(t->dpll != nil && igfx->type != TypeHSW){
		/* program dpll */
		t->dpll->ctrl.v &= ~(1<<31);
		loadreg(igfx, t->dpll->ctrl);
		loadreg(igfx, t->dpll->fp0);
		loadreg(igfx, t->dpll->fp1);

		/* enable dpll */
		t->dpll->ctrl.v |= (1<<31);
		loadreg(igfx, t->dpll->ctrl);
		sleep(10);
		/*
		 * the G45 types' dpll may not lock from one write (Linux
		 * writes it three times): a CRT on it had no signal
		 */
		if(igfx->type == TypeG45){
			loadreg(igfx, t->dpll->ctrl);
			sleep(1);
			loadreg(igfx, t->dpll->ctrl);
			sleep(1);
		}
	}

	/* workaround: set timing override bit */
	csr(igfx, t->chicken.a, 0, 1<<31);

	/* enable displayport transcoder */
	loadreg(igfx, t->dpctl);

	/* enable trans/pipe */
	t->conf.v |= (1<<31);
	t->conf.v &= ~(1<<30);
	loadreg(igfx, t->conf);
	for(i=0; i<100; i++){
		sleep(10);
		if(rr(igfx, t->conf.a) & (1<<30))
			break;
	}
}

static void
loadplanes(Igfx *igfx, Pipe *p)
{
	/* program plane */
	loadreg(igfx, p->dsp->cntr);
	loadreg(igfx, p->dsp->linoff);
	loadreg(igfx, p->dsp->stride);
	loadreg(igfx, p->dsp->tileoff);
	loadreg(igfx, p->dsp->size);
	loadreg(igfx, p->dsp->pos);
	loadreg(igfx, p->dsp->surf);	/* arm */
	loadreg(igfx, p->dsp->leftsurf);

	/* program cursor */
	loadreg(igfx, p->cur->cntr);
	loadreg(igfx, p->cur->pos);
	loadreg(igfx, p->cur->base);	/* arm */
}

/*
 * after drawinit: the planes load left off, now that the kernel has
 * drawn the screen where they look
 */
static void
show(Vga* vga, Ctlr*)
{
	Igfx *igfx;
	Pipe *p;
	int x;

	igfx = vga->private;
	for(x = 0; x < igfx->npipe; x++){
		p = &igfx->pipe[x];
		if((p->conf.v & 1<<31) == 0)
			continue;
		loadreg(igfx, p->dsp->cntr);
		loadreg(igfx, p->dsp->linoff);	/* arm, on Gen3 */
		loadreg(igfx, p->dsp->surf);	/* arm */
	}
}

static void
enablepipe(Igfx *igfx, int x)
{
	int i;
	u32int cntr;
	Pipe *p;

	p = &igfx->pipe[x];
	if((p->conf.v & (1<<31)) == 0)
		return;	/* pipe is disabled, done */

	/* select pipe clock */
	loadreg(igfx, p->clksel);

	if(p->fdi->rxctl.a != 0){
		p->fdi->rxctl.v &= ~(1<<31);
		p->fdi->rxctl.v &= ~(1<<4);	/* rawclk */
		p->fdi->rxctl.v |= (1<<13);	/* enable pll */
		loadreg(igfx, p->fdi->rxctl);
		sleep(5);
		p->fdi->rxctl.v |= (1<<4);	/* pcdclk */
		loadreg(igfx, p->fdi->rxctl);
		sleep(5);
		/* clear auto training bits */
		if(igfx->type == TypeILK || igfx->type == TypeSNB)
			p->fdi->txctl.v &= ~(3<<28 | 1<<10 | 1);
		else
			p->fdi->txctl.v &= ~(7<<8 | 1);
		p->fdi->txctl.v &= ~(1<<31);	/* disable */
		p->fdi->txctl.v |= (1<<14);	/* enable pll */
		loadreg(igfx, p->fdi->txctl);
		sleep(5);
	}

	/* image size (vga needs to be off) */
	loadreg(igfx, p->src);

	/* set panel fitter as needed */
	if(p->pfit != nil){
		loadreg(igfx, p->pfit->ctrl);
		loadreg(igfx, p->pfit->winpos);
		loadreg(igfx, p->pfit->winsize);	/* arm */
	}

	/* keep planes disabled while pipe comes up */
	if(igfx->type == TypeG45)
		p->conf.v |= 3<<18;

	/* enable cpu pipe */
	loadtrans(igfx, p);

	/*
	 * the plane is set up but stays off, black, until show: the
	 * framebuffer holds the last mode's picture and whatever the
	 * memory had, noise in this mode, until the kernel draws there
	 */
	cntr = p->dsp->cntr.v;
	p->dsp->cntr.v &= ~(1<<31);
	loadplanes(igfx, p);
	p->dsp->cntr.v = cntr;

	/* let planes be enabled */
	if(igfx->type == TypeG45) {
		p->conf.v &= ~(3<<18);
		loadreg(igfx, p->conf);
	}

	if(p->fdi->rxctl.a != 0){
		/* enable fdi */
		loadreg(igfx, p->fdi->rxtu[1]);
		loadreg(igfx, p->fdi->rxtu[0]);
		loadreg(igfx, p->fdi->rxmisc);

		if(igfx->type == TypeILK || igfx->type == TypeSNB){
			/* unmask bit lock and symbol lock bits */
			csr(igfx, p->fdi->rximr.a, 3<<8, 0);

			/* enable fdi */
			p->fdi->txctl.v |= 1<<31;
			p->fdi->rxctl.v |= 1<<31;

			/* switch to link train pattern1 */
			p->fdi->txctl.v &= ~(3<<28);
			loadreg(igfx, p->fdi->txctl);
			if(igfx->type == TypeILK)
				p->fdi->rxctl.v &= ~(3<<28);
			else
				p->fdi->rxctl.v &= ~(3<<8);
			loadreg(igfx, p->fdi->rxctl);

			/* wait for bit lock */
			for(i=0; i<10; i++){
				sleep(1);
				if(rr(igfx, p->fdi->rxiir.a) & (1<<8))
					break;
			}
			csr(igfx, p->fdi->rxiir.a, 0, 1<<8);

			/* switch to link train pattern2 */
			csr(igfx, p->fdi->txctl.a, 3<<28, 1<<28);
			if(igfx->type == TypeILK)
				csr(igfx, p->fdi->rxctl.a, 3<<28, 1<<28);
			else
				csr(igfx, p->fdi->rxctl.a, 3<<8, 1<<8);

			/* wait for symbol lock */
			for(i=0; i<10; i++){
				sleep(1);
				if(rr(igfx, p->fdi->rxiir.a) & (1<<9))
					break;
			}
			csr(igfx, p->fdi->rxiir.a, 0, 1<<9);

			/* switch to link train normal */
			csr(igfx, p->fdi->txctl.a, 0, 3<<28);
			if(igfx->type == TypeILK)
				csr(igfx, p->fdi->rxctl.a, 0, 3<<28);
			else
				csr(igfx, p->fdi->rxctl.a, 0, 3<<8);

			/* wait idle pattern time */
			sleep(5);
		} else {
			p->fdi->rxctl.v &= ~(3<<8);	/* link train pattern 00 */
			p->fdi->rxctl.v |= 1<<10;	/* auto train enable */
			p->fdi->rxctl.v |= 1<<31;	/* enable */
			loadreg(igfx, p->fdi->rxctl);

			p->fdi->txctl.v &= ~(3<<8);	/* link train pattern 00 */
			p->fdi->txctl.v |= 1<<10;	/* auto train enable */
			p->fdi->txctl.v |= 1<<31;	/* enable */
			loadreg(igfx, p->fdi->txctl);

			/* wait for link training done */
			for(i=0; i<200; i++){
				sleep(5);
				if(rr(igfx, p->fdi->txctl.a) & 2)
					break;
			}
		}
	}

	/* enable the transcoder */
	loadtrans(igfx, p->fdi);
}

static void
disabletrans(Igfx *igfx, Trans *t)
{
	int i;

	/* disable displayport transcoder */
	if(igfx->type == TypeHSW){
		csr(igfx, t->dpctl.a, 15<<28, 0);
		csr(igfx, t->ht.a, ~0, 0);
		csr(igfx, t->hb.a, ~0, 0);
		csr(igfx, t->hs.a, ~0, 0);
		csr(igfx, t->vt.a, ~0, 0);
		csr(igfx, t->vb.a, ~0, 0);
		csr(igfx, t->vs.a, ~0, 0);
		csr(igfx, t->vss.a, ~0, 0);
	}else
		csr(igfx, t->dpctl.a, 1<<31, 3<<29);

	/* disable transcoder / pipe */
	csr(igfx, t->conf.a, 1<<31, 0);
	for(i=0; i<100; i++){
		sleep(10);
		if((rr(igfx, t->conf.a) & (1<<30)) == 0)
			break;
	}
	/* workaround: clear timing override bit */
	csr(igfx, t->chicken.a, 1<<31, 0);

	/* deselect pipe clock */
	csr(igfx, t->clksel.a, 7<<29, 0);

	/* disable dpll  */
	if(igfx->type != TypeHSW && t->dpll != nil)
		csr(igfx, t->dpll->ctrl.a, 1<<31, 0);
}

static void
disablepipe(Igfx *igfx, int x)
{
	Pipe *p;

	p = &igfx->pipe[x];

	/* planes off */
	csr(igfx, p->dsp->cntr.a, 1<<31, 0);
	wr(igfx, p->dsp->surf.a, 0);	/* arm */
	/* cursor off */
	if(igfx->type == TypeHSW)
		csr(igfx, p->cur->cntr.a, 0x3F, 0);
	else
		csr(igfx, p->cur->cntr.a, 1<<5 | 7, 0);
	wr(igfx, p->cur->base.a, 0);	/* arm */

	/* display/overlay/cursor planes off */
	if(igfx->type == TypeG45)
		csr(igfx, p->conf.a, 0, 3<<18);
	csr(igfx, p->src.a, ~0, 0);

	/* disable cpu pipe */
	disabletrans(igfx, p);

	/* disable panel fitter */
	if(p->pfit != nil)
		csr(igfx, p->pfit->ctrl.a, 1<<31, 0);

	/* disable fdi transmitter and receiver */
	csr(igfx, p->fdi->txctl.a, 1<<31 | 1<<10, 0);
	csr(igfx, p->fdi->rxctl.a, 1<<31 | 1<<10, 0);

	/* disable pch transcoder */
	disabletrans(igfx, p->fdi);

	/* disable pch dpll enable bit */
	if(igfx->type != TypeHSW)
		csr(igfx, igfx->dpllsel[0].a, 8<<(x*4), 0);
}

static u32int
blitring(Mode *m)
{
	u32int pitch;

	/* blitter's ring buffer: the page after the framebuffer. */
	pitch = (m->x * (m->z / 8) + 63) & ~63;
	return (pitch * m->y + 4095) & ~4095;
}

static void
loadblitring(Igfx *igfx, Mode *m)
{
	int i;
	u32int ack;

	/* keep the GT awake (out of RC6) */
	if(igfx->type == TypeSKL){
		wr(igfx, 0xA188, 1<<16 | 1);	/* FORCEWAKE_BLITTER, masked */
		ack = 0x130044;
	}else{
		wr(igfx, 0xA18C, 1);		/* FORCEWAKE */
		ack = 0x130090;
	}
	for(i = 0; i < 100 && (rr(igfx, ack) & 1) == 0; i++)
		sleep(1);
	if(igfx->type == TypeSKL){
		wr(igfx, 0x2229C, 0x80080000);	/* no context lists, 32-bit addresses */
		wr(igfx, 0x2209C, 0x01000000);	/* not stopped */
	}

	wr(igfx, 0x2203C, 0);		/* BCS_RINGBUF ctl: off */
	wr(igfx, 0x22034, 0);		/* head */
	wr(igfx, 0x22030, 0);		/* tail */
	wr(igfx, 0x22038, blitring(m));	/* start */
	wr(igfx, 0x2203C, 1);		/* one page, on */
}

/* Gen8 and later: entries in the GTT are 64 bits wide */
static int
widegtt(Igfx *igfx)
{
	switch(igfx->pci->did){
	case 0x1616:
	case 0x1916:
	case 0x3185:
		return 1;
	}
	return 0;
}

static uvlong
getgtt(Igfx *igfx, int i)
{
	uchar *gtt;

	gtt = (uchar*)igfx->mmio + igfx->pci->mem[0].size/2;
	return widegtt(igfx) ? ((uvlong*)gtt)[i] : ((u32int*)gtt)[i];
}

static void
putgtt(Igfx *igfx, int i, uvlong e)
{
	uchar *gtt;

	gtt = (uchar*)igfx->mmio + igfx->pci->mem[0].size/2;
	if(widegtt(igfx))
		((uvlong*)gtt)[i] = e;
	else
		((u32int*)gtt)[i] = e;
}

static void
flushgtt(Igfx *igfx)
{
	if(widegtt(igfx))
		wr(igfx, 0x101008, 1);
	else
		wr(igfx, 0x2170, 0);	/* flush write buffers */
}

void
checkgtt(Igfx *igfx, Mode *m)
{
	int fd, c;
	ulong n;
	char buf[64], *fl[5];
	u32int i, j;
	uvlong pa, nilpte;

	if(igfx->mmio == nil)
		return;
	pa = (getgtt(igfx, 0) & ~0xFFFULL) + (1<<12) | 1;
	for(i=1; i<64*1024/4-4; i++, pa+=1<<12)
		if((getgtt(igfx, i) & ~0xFFEULL) != pa)
			break;
	if(i == 1)
		return;
	n = blitring(m) + 4096;		/* framebuffer and blitter ring */
	trace("checkgtt x=%d y=%d z=%d mem=%ud\n",
		m->x, m->y, m->z, i<<12);
	if(i<<12 >= n)
		return;

	/* unmap pages past stolen memory */
	nilpte = getgtt(igfx, 64*1024/4-5);
	flushgtt(igfx);
	for(j=i; j<64*1024/4-5; j++){
		if((getgtt(igfx, j) & 1) == 0 || (getgtt(igfx, j) & ~0xFFEULL) == pa)
			break;
		pa = getgtt(igfx, j);
		putgtt(igfx, j, nilpte);
	}
	flushgtt(igfx);

	trace("%s: mapping %lud additional bytes for requested mode\n", igfx->ctlr->name, n - (i<<12));
	snprint(buf, sizeof buf, "#g/igfxtra");
	if((fd = open(buf, OREAD)) >= 0){
		close(fd);
		if(remove(buf) < 0)
			goto err;
	}
	if((fd = create(buf, OREAD, DMDIR|0777)) < 0)
		goto err;
	close(fd);
	snprint(buf, sizeof buf, "#g/igfxtra/ctl");
	if((fd = open(buf, ORDWR|OTRUNC)) < 0)
		goto err;
	snprint(buf, sizeof buf, "va 0x10000000 %#lux fixed", n - (i<<12));
	if(write(fd, buf, strlen(buf)) < 0){
		close(fd);
		goto err;
	}
	seek(fd, 0, 0);
	if((c = read(fd, buf, sizeof buf)) <= 0){
		close(fd);
		goto err;
	}
	close(fd);
	buf[c-1] = 0;
	if(getfields(buf, fl, nelem(fl), 0, " ") != nelem(fl)
	|| (pa = strtoull(fl[4], nil, 16)) == 0){
		werrstr("invalid physical base address");
		goto err;
	}
	n >>= 12;
	flushgtt(igfx);
	for(; i<n; i++, pa+=1<<12)
		putgtt(igfx, i, pa | 1);
	flushgtt(igfx);
	return;
err:
	trace("%s: checkgtt: %r\n", igfx->ctlr->name);
}

/* the hardware holds r's value already, but for the bits in m */
static int
samereg(Igfx *igfx, Reg r, u32int m)
{
	u32int v;

	if(r.a == 0)
		return 1;
	v = rr(igfx, r.a);
	if(((v ^ r.v) & ~m) == 0)
		return 1;
	trace("%s: %#ux is %#ux, not %#ux\n", igfx->ctlr->name, r.a, v, r.v);
	return 0;
}

static int
sametrans(Igfx *igfx, Trans *t)
{
	int i;

	/*
	 * the data and link M/N are DisplayPort's; G45 types drive no
	 * DisplayPort here, and before G4x the registers are not there
	 * (read 0 whatever was written)
	 */
	for(i=0; i<2 && igfx->type != TypeG45; i++)
		if(!samereg(igfx, t->dm[i], 0) || !samereg(igfx, t->dn[i], 0)
		|| !samereg(igfx, t->lm[i], 0) || !samereg(igfx, t->ln[i], 0))
			return 0;
	if(t->dpll != nil)
		if(!samereg(igfx, t->dpll->ctrl, 0) || !samereg(igfx, t->dpll->fp0, 0)
		|| !samereg(igfx, t->dpll->fp1, 0))
			return 0;
	return samereg(igfx, t->ht, 0) && samereg(igfx, t->hb, 0)
		&& samereg(igfx, t->hs, 0) && samereg(igfx, t->vt, 0)
		&& samereg(igfx, t->vb, 0) && samereg(igfx, t->vs, 0)
		&& samereg(igfx, t->vss, 0) && samereg(igfx, t->dpctl, 0)
		&& samereg(igfx, t->conf, 1<<30);	/* state */
}

static int
samepipe(Igfx *igfx, Pipe *p)
{
	Fdi *f;

	if(!samereg(igfx, p->conf, 1<<30))
		return 0;
	if((p->conf.v & 1<<31) == 0)
		return 1;	/* off and stays off */
	if(!sametrans(igfx, p) || !samereg(igfx, p->src, 0) || !samereg(igfx, p->clksel, 0))
		return 0;
	if(p->pfit != nil)
		if(!samereg(igfx, p->pfit->ctrl, 0) || !samereg(igfx, p->pfit->winpos, 0)
		|| !samereg(igfx, p->pfit->winsize, 0))
			return 0;
	f = p->fdi;
	if(f->rxctl.a == 0)
		return 1;
	/* the fdi link up as init wants it: lanes, bpc, framing */
	return (f->txctl.v & f->rxctl.v & 1<<31) != 0
		&& samereg(igfx, f->txctl, 0) && samereg(igfx, f->rxctl, 0)
		&& samereg(igfx, f->rxtu[0], 0) && samereg(igfx, f->rxtu[1], 0)
		&& samereg(igfx, f->rxmisc, 0) && sametrans(igfx, f);
}

/*
 * The hardware runs the mode init made already, as after a
 * kexec: the pipes and ports can stay on, no blank.
 * DisplayPort links and Haswell's DDIs are always set up again.
 */
static int
samemode(Igfx *igfx)
{
	int x;

	if(igfx->type == TypeHSW)
		return 0;
	for(x = 0; x < nelem(igfx->dp); x++)
		if(igfx->dp[x].ctl.v & 1<<31)
			return 0;
	for(x = 0; x < nelem(igfx->hdmi); x++)
		if(!samereg(igfx, igfx->hdmi[x].ctl, 0))
			return 0;
	for(x = 0; x < nelem(igfx->dpllsel); x++)
		if(!samereg(igfx, igfx->dpllsel[x], 0))
			return 0;
	for(x = 0; x < igfx->npipe; x++)
		if(!samepipe(igfx, &igfx->pipe[x]))
			return 0;
	/* the unlock key; on G45 types bit 2 (the backlight, PCH) reads 0 */
	return samereg(igfx, igfx->ppcontrol, 0xFFFF0000 | (igfx->type == TypeG45? 1<<2: 0))
		&& samereg(igfx, igfx->lvds, 0) && samereg(igfx, igfx->adpa, 0)
		&& samereg(igfx, igfx->sdvob, 0) && samereg(igfx, igfx->sdvoc, 0)
		&& samereg(igfx, igfx->drefctl, 0) && samereg(igfx, igfx->rawclkfreq, 0)
		&& samereg(igfx, igfx->vgacntrl, 0);
}

static void
load(Vga* vga, Ctlr* ctlr)
{
	Igfx *igfx;
	Mode box;
	int x, y, keep;

	igfx = vga->private;
	if(igfx->type == TypeSKL){
		if(loadskl(vga, igfx) < 0)
			ctlr->flag |= Ferror;
		ctlr->flag |= Fload;
		return;
	}

	/*
	 * the mode is set already: leave the pipes and ports on.  Not
	 * with a second display: a 945 mirror kept from the firmware or
	 * across a reboot showed nothing on the CRT until set anew.
	 */
	keep = vga->mirror == 0 && vga->extend == 0 && samemode(igfx);
	if(keep){
		trace("%s: mode already set\n", ctlr->name);
		/*
		 * a CRT on the DAC may not have taken the picture up across a
		 * reboot that kept it running: off a moment and on again, so
		 * it syncs anew.  The panel is left alone.
		 */
		if(igfx->adpa.a != 0 && (igfx->adpa.v & 1<<31) != 0){
			csr(igfx, igfx->adpa.a, 1<<31, 0);
			sleep(500);
			csr(igfx, igfx->adpa.a, 0, 1<<31);
		}
		goto Mem;
	}

	/* power lcd off */
	if(igfx->ppcontrol.a != 0){
		csr(igfx, igfx->ppcontrol.a, 0xFFFF0005, 0xABCD0000);
		for(x=0; x<5000; x++){
			sleep(10);
			if((rr(igfx, igfx->ppstatus.a) & (1<<31)) == 0)
				break;
		}
	}

	/* SDVO chips' outputs off, then the ports */
	sdvooff(igfx);
	csr(igfx, igfx->sdvob.a, (1<<29) | (1<<31), 0);
	csr(igfx, igfx->sdvoc.a, (1<<29) | (1<<31), 0);
	csr(igfx, igfx->adpa.a, 1<<31, 0);
	csr(igfx, igfx->lvds.a, 1<<31, 0);
	for(x = 0; x < nelem(igfx->dp); x++){
		csr(igfx, igfx->dp[x].ctl.a, 1<<31, 0);
		if(igfx->dp[x].bufctl.a != 0){
			csr(igfx, igfx->dp[x].bufctl.a, 1<<31, 0);
			/* wait for buffers to return to idle */
			for(y=0; y<5; y++){
				sleep(10);
				if(rr(igfx, igfx->dp[x].bufctl.a) & 1<<7)
					break;
			}
		}
	}
	for(x = 0; x < nelem(igfx->hdmi); x++)
		csr(igfx, igfx->hdmi[x].ctl.a, 1<<31, 0);

	/* disable vga plane */
	csr(igfx, igfx->vgacntrl.a, 0, 1<<31);

	/* turn off all pipes */
	for(x = 0; x < igfx->npipe; x++)
		disablepipe(igfx, x);

Mem:
	/* check if enough memory has been mapped for requested mode */
	box = *vga->mode;
	box.x = vga->virtx;
	box.y = vga->virty;
	checkgtt(igfx, &box);

	/* the kernel uses the blitter when its ring is on */
	if(igfx->type == TypeSNB)
		loadblitring(igfx, vga->mode);

	if(keep){
		/* only point the planes at the framebuffer */
		for(x = 0; x < igfx->npipe; x++)
			if(igfx->pipe[x].conf.v & 1<<31)
				loadplanes(igfx, &igfx->pipe[x]);
		ctlr->flag |= Fload;
		return;
	}

	if(igfx->type == TypeG45){
		/* toggle dsp a on and off (from enable sequence) */
		csr(igfx, igfx->pipe[0].conf.a, 3<<18, 0);
		csr(igfx, igfx->pipe[0].dsp->cntr.a, 0, 1<<31);
		wr(igfx, igfx->pipe[0].dsp->surf.a, 0);		/* arm */
		csr(igfx, igfx->pipe[0].dsp->cntr.a, 1<<31, 0);
		wr(igfx, igfx->pipe[0].dsp->surf.a, 0);		/* arm */
		csr(igfx, igfx->pipe[0].conf.a, 0, 3<<18);
	}

	if(igfx->type == TypeHSW){
		/* deselect port clock */
		for(x=0; x<nelem(igfx->dpllsel); x++)
			csr(igfx, igfx->dpllsel[x].a, 0, 7<<29);

		/* disable dpll's other than LCPLL */
		for(x=1; x<nelem(igfx->dpll); x++)
			csr(igfx, igfx->dpll[x].ctrl.a, 1<<31, 0);
	}

	/* program lcd power */
	loadreg(igfx, igfx->ppcontrol);

	/* program new clock sources */
	loadreg(igfx, igfx->rawclkfreq);
	loadreg(igfx, igfx->drefctl);
	/* program cpu pll */
	if(igfx->type == TypeHSW)
		for(x=0; x<nelem(igfx->dpll); x++)
			loadreg(igfx, igfx->dpll[x].ctrl);
	sleep(10);

	/* set lvds before enabling dpll */
	loadreg(igfx, igfx->lvds);

	/* new dpll setting */
	for(x=0; x<nelem(igfx->dpllsel); x++)
		loadreg(igfx, igfx->dpllsel[x]);
	sleep(10);

	/* SDVO chips take their timings before the pipe runs */
	sdvosetup(igfx);

	/* program all pipes */
	for(x = 0; x < igfx->npipe; x++)
		enablepipe(igfx, x);

	/* program vga plane */
	loadreg(igfx, igfx->vgacntrl);

	/* program ports */
	loadreg(igfx, igfx->adpa);
	loadreg(igfx, igfx->sdvob);
	loadreg(igfx, igfx->sdvoc);
	sdvoon(igfx);
	for(x = 0; x < nelem(igfx->hdmi); x++)
		if(ispchhdmi(igfx, PortDPA+x) && (igfx->hdmi[x].ctl.v & 1<<31) != 0){
			/* written twice, as the first may not latch (Linux does) */
			loadreg(igfx, igfx->hdmi[x].ctl);
			loadreg(igfx, igfx->hdmi[x].ctl);
		}
	for(x = 0; x < nelem(igfx->dp); x++){
		if(ispchhdmi(igfx, PortDPA+x))
			continue;
		if((igfx->dp[x].ctl.a == 0 || (igfx->dp[x].ctl.v & 1<<31) == 0) && !igfx->dp[x].hdmi)
			continue;
		if(!igfx->dp[x].hdmi){
			igfx->dp[x].ctl.v &= ~(7<<8);	/* arm pattern 1 */
			loadreg(igfx, igfx->dp[x].ctl);
		}
		for(y=0; y<nelem(igfx->dp[x].buftrans); y++)
			loadreg(igfx, igfx->dp[x].buftrans[y]);
		sleep(100);
		loadreg(igfx, igfx->dp[x].bufctl);
		sleep(500);	/* needs to take a breath before training */
		if(enabledp(igfx, &igfx->dp[x]) < 0)
			ctlr->flag |= Ferror;
		if(!igfx->dp[x].hdmi){
			igfx->dp[x].ctl.v |= 3<<8;	/* send normal pixels */
			loadreg(igfx, igfx->dp[x].ctl);
		}
	}

	/*
	 * a CRT on a G45 type (945) gave no signal after the boot's
	 * mode set, though every register was right, until the DAC was
	 * switched off a moment and on again: do so with the pipe running
	 */
	if(igfx->type == TypeG45 && igfx->adpa.a != 0 && (igfx->adpa.v & 1<<31) != 0){
		sleep(100);
		csr(igfx, igfx->adpa.a, 1<<31, 0);
		sleep(500);
		csr(igfx, igfx->adpa.a, 0, 1<<31);
	}

	ctlr->flag |= Fload;
}

static void
dumpreg(char *name, char *item, Reg r)
{
	if(r.a == 0)
		return;

	printitem(name, item);
	Bprint(&stdout, " [%.8ux] = %.8ux\n", r.a, r.v);
}

static void
dumphex(char *name, char *item, uchar *data, int len)
{
	int i;

	for(i=0; i<len; i++){
		if((i & 15) == 0){
			if(i > 0)
				Bprint(&stdout, "\n");
			printitem(name, item);
			Bprint(&stdout, " [%.2x] =", i);
		}
		Bprint(&stdout, " %.2X", data[i]);
	}
	Bprint(&stdout, "\n");
}

static void
dumptiming(char *name, Trans *t)
{
	int tu, m, n;

	if(t->dm[0].a != 0 && t->dm[0].v != 0){
		tu = 1+((t->dm[0].v >> 25) & 0x3f);
		printitem(name, "dm1 tu");
		Bprint(&stdout, " %d\n", tu);

		m = t->dm[0].v & 0xffffff;
		n = t->dn[0].v;
		if(n > 0){
			printitem(name, "dm1/dn1");
			Bprint(&stdout, " %f\n", (double)m / (double)n);
		}

		m = t->lm[0].v;
		n = t->ln[0].v;
		if(n > 0){
			printitem(name, "lm1/ln1");
			Bprint(&stdout, " %f\n", (double)m / (double)n);
		}
	}
}

static void
dumptrans(char *name, Trans *t)
{
	dumpreg(name, "conf", t->conf);

	dumpreg(name, "dm1", t->dm[0]);
	dumpreg(name, "dn1", t->dn[0]);
	dumpreg(name, "lm1", t->lm[0]);
	dumpreg(name, "ln1", t->ln[0]);
	dumpreg(name, "dm2", t->dm[1]);
	dumpreg(name, "dn2", t->dn[1]);
	dumpreg(name, "lm2", t->lm[1]);
	dumpreg(name, "ln2", t->ln[1]);

	dumptiming(name, t);

	dumpreg(name, "ht", t->ht);
	dumpreg(name, "hb", t->hb);
	dumpreg(name, "hs", t->hs);

	dumpreg(name, "vt", t->vt);
	dumpreg(name, "vb", t->vb);
	dumpreg(name, "vs", t->vs);
	dumpreg(name, "vss", t->vss);

	dumpreg(name, "dpctl", t->dpctl);
	dumpreg(name, "clksel", t->clksel);
}

static void
dumppipe(Igfx *igfx, int x)
{
	char name[32];
	Pipe *p;

	p = &igfx->pipe[x];

	snprint(name, sizeof(name), "%s pipe %c", igfx->ctlr->name, 'a'+x);
	dumpreg(name, "src", p->src);
	dumptrans(name, p);

	snprint(name, sizeof(name), "%s fdi %c", igfx->ctlr->name, 'a'+x);
	dumptrans(name, p->fdi);
	dumpreg(name, "txctl", p->fdi->txctl);
	dumpreg(name, "rxctl", p->fdi->rxctl);
	dumpreg(name, "rxmisc", p->fdi->rxmisc);
	dumpreg(name, "rxtu1", p->fdi->rxtu[0]);
	dumpreg(name, "rxtu2", p->fdi->rxtu[1]);

	snprint(name, sizeof(name), "%s dsp %c", igfx->ctlr->name, 'a'+x);
	dumpreg(name, "cntr", p->dsp->cntr);
	dumpreg(name, "linoff", p->dsp->linoff);
	dumpreg(name, "stride", p->dsp->stride);
	dumpreg(name, "surf", p->dsp->surf);
	dumpreg(name, "tileoff", p->dsp->tileoff);
	dumpreg(name, "leftsurf", p->dsp->leftsurf);
	dumpreg(name, "pos", p->dsp->pos);
	dumpreg(name, "size", p->dsp->size);
	dumpreg(name, "buf", p->dsp->buf);
	dumpreg(name, "wm0", p->dsp->wm[0]);

	snprint(name, sizeof(name), "%s cur %c", igfx->ctlr->name, 'a'+x);
	dumpreg(name, "cntr", p->cur->cntr);
	dumpreg(name, "base", p->cur->base);
	dumpreg(name, "pos", p->cur->pos);
	dumpreg(name, "buf", p->cur->buf);
	dumpreg(name, "wm0", p->cur->wm[0]);
}

static void
dumpdpll(Igfx *igfx, int x)
{
	int cref, m1, m2, n, p1, p2;
	uvlong freq;
	char name[32];
	Dpll *dpll;
	u32int m;

	dpll = &igfx->dpll[x];
	snprint(name, sizeof(name), "%s dpll %c", igfx->ctlr->name, 'a'+x);

	dumpreg(name, "ctrl", dpll->ctrl);
	dumpreg(name, "fp0", dpll->fp0);
	dumpreg(name, "fp1", dpll->fp1);

	if(igfx->type == TypeHSW)
		return;

	p2 = ((dpll->ctrl.v >> 13) & 3) == 3 ? 14 : 10;
	if(((dpll->ctrl.v >> 24) & 3) == 1)
		p2 >>= 1;
	m = (dpll->ctrl.v >> 16) & 0xFF;
	for(p1 = 1; p1 <= 8; p1++)
		if(m & (1<<(p1-1)))
			break;
	printitem(name, "ctrl p1");
	Bprint(&stdout, " %d\n", p1);
	printitem(name, "ctrl p2");
	Bprint(&stdout, " %d\n", p2);

	n = (dpll->fp0.v >> 16) & 0x3f;
	m1 = (dpll->fp0.v >> 8) & 0x3f;
	m2 = (dpll->fp0.v >> 0) & 0x3f;

	cref = getcref(igfx, x);
	freq = ((uvlong)cref * (5*(m1+2) + (m2+2)) / (n+2)) / (p1 * p2);

	printitem(name, "fp0 m1");
	Bprint(&stdout, " %d\n", m1);
	printitem(name, "fp0 m2");
	Bprint(&stdout, " %d\n", m2);
	printitem(name, "fp0 n");
	Bprint(&stdout, " %d\n", n);

	printitem(name, "cref");
	Bprint(&stdout, " %d\n", cref);
	printitem(name, "fp0 freq");
	Bprint(&stdout, " %lld\n", freq);
}

static void
dump(Vga* vga, Ctlr* ctlr)
{
	char name[32];
	Igfx *igfx;
	int x, y;

	if((igfx = vga->private) == nil)
		return;

	for(x=0; x<igfx->npipe; x++)
		dumppipe(igfx, x);

	for(x=0; x<nelem(igfx->dpll); x++)
		dumpdpll(igfx, x);

	for(x=0; x<nelem(igfx->dpllsel); x++){
		snprint(name, sizeof(name), "%s dpllsel %c", ctlr->name, 'a'+x);
		dumpreg(name, "dpllsel", igfx->dpllsel[x]);
	}

	dumpreg(ctlr->name, "drefctl", igfx->drefctl);
	dumpreg(ctlr->name, "rawclkfreq", igfx->rawclkfreq);
	dumpreg(ctlr->name, "ssc4params", igfx->ssc4params);

	for(x=0; x<nelem(igfx->dp); x++){
		if(igfx->dp[x].ctl.a == 0)
			continue;
		snprint(name, sizeof(name), "%s dp %c", ctlr->name, 'a'+x);
		dumpreg(name, "ctl", igfx->dp[x].ctl);
		dumpreg(name, "bufctl", igfx->dp[x].bufctl);
		dumpreg(name, "stat", igfx->dp[x].stat);
		dumphex(name, "dpcd", igfx->dp[x].dpcd, sizeof(igfx->dp[x].dpcd));
		for(y=0; y<nelem(igfx->dp[x].buftrans); y++){
			snprint(name, sizeof(name), "%s buftrans %c %d", ctlr->name, 'a'+x, y);
			dumpreg(name, "ctl", igfx->dp[x].buftrans[y]);
		}
	}
	for(x=0; x<nelem(igfx->hdmi); x++){
		snprint(name, sizeof(name), "%s hdmi %c", ctlr->name, 'a'+x);
		dumpreg(name, "ctl", igfx->hdmi[x].ctl);
	}

	for(x=0; x<nelem(igfx->pfit); x++){
		snprint(name, sizeof(name), "%s pfit %c", ctlr->name, 'a'+x);
		dumpreg(name, "ctrl", igfx->pfit[x].ctrl);
		dumpreg(name, "winpos", igfx->pfit[x].winpos);
		dumpreg(name, "winsize", igfx->pfit[x].winsize);
		dumpreg(name, "pwrgate", igfx->pfit[x].pwrgate);
	}

	dumpreg(ctlr->name, "ppcontrol", igfx->ppcontrol);
	dumpreg(ctlr->name, "ppstatus", igfx->ppstatus);

	dumpreg(ctlr->name, "adpa", igfx->adpa);
	dumpreg(ctlr->name, "lvds", igfx->lvds);
	dumpreg(ctlr->name, "sdvob", igfx->sdvob);
	dumpreg(ctlr->name, "sdvoc", igfx->sdvoc);
	for(x=0; x<nelem(igfx->sdvo); x++){
		Sdvo *s;

		s = &igfx->sdvo[x];
		if(s->addr == 0)
			continue;
		snprint(name, sizeof(name), "%s sdvo %c", ctlr->name, 'b'+x);
		printitem(name, "chip");
		Bprint(&stdout, "addr %#ux vendor %#.2ux device %#.2ux rev %d version %d.%d inputs %d\n",
			s->addr, s->caps[0], s->caps[1], s->caps[2], s->caps[3], s->caps[4], s->caps[5] & 3);
		printitem(name, "outputs");
		Bprint(&stdout, "%#.4ux attached %#.4ux ddc %#ux\n", s->outputs, s->attached, s->ddc);
	}

	dumpreg(ctlr->name, "vgacntrl", igfx->vgacntrl);
}

static int
dpauxio(Igfx *igfx, Dp *dp, uchar buf[20], int len)
{
	int t, i;
	u32int w;

	if(dp->auxctl.a == 0){
		werrstr("not present");
		return -1;
	}

	t = 0;
	while(rr(igfx, dp->auxctl.a) & (1<<31)){
		if(++t >= 10){
			werrstr("busy");
			return -1;
		}
		sleep(5);
	}

	/* clear sticky bits */
	wr(igfx, dp->auxctl.a, (1<<28) | (1<<25) | (1<<30));

	for(i=0; i<nelem(dp->auxdat); i++){
		w  = buf[i*4+0]<<24;
		w |= buf[i*4+1]<<16;
		w |= buf[i*4+2]<<8;
		w |= buf[i*4+3];
		wr(igfx, dp->auxdat[i].a, w);
	}

	if(igfx->type == TypeSKL){
		/* no divider; sync pulses: 18 for a fast wake, 32 */
		w = 1<<30 | 1<<28 | 1<<25 | 17<<5 | 31;
		goto Send;
	}

	/* 2X Bit Clock divider */
	w = ((dp == &igfx->dp[0]) ? igfx->cdclk : (igfx->rawclkfreq.v & 0x3ff)) >> 1;
	if(w < 1 || w > 0x3fd){
		werrstr("bad clock");
		return -1;
	}

	/* hack: slow down a bit */
	w += 2;
	w |= 1<<29;	/* interrupt disabled */
	w |= 5<<16;	/* precharge time (5*2 = 10µs) */

Send:
	w |= 1<<31;	/* SendBusy */
	w |= 3<<26;	/* timeout 1600µs */
	w |= len<<20;	/* send bytes */
	wr(igfx, dp->auxctl.a, w);

	t = 0;
	for(;;){
		w = rr(igfx, dp->auxctl.a);
		if((w & (1<<30)) != 0)
			break;
		if(++t >= 10){
			werrstr("busy");
			return -1;
		}
		sleep(5);
	}
	if(w & (1<<28)){
		werrstr("receive timeout");
		return -1;
	}
	if(w & (1<<25)){
		werrstr("receive error");
		return -1;
	}

	len = (w >> 20) & 0x1f;
	for(i=0; i<nelem(dp->auxdat); i++){
		w = rr(igfx, dp->auxdat[i].a);
		buf[i*4+0] = w>>24;
		buf[i*4+1] = w>>16;
		buf[i*4+2] = w>>8;
		buf[i*4+3] = w;
	}

	return len;
}

enum {
	CmdNative	= 8,
	CmdMot		= 4,
	CmdRead		= 1,
	CmdWrite	= 0,
};

static int
dpauxtra(Igfx *igfx, Dp *dp, int cmd, int addr, uchar *data, int len)
{
	uchar buf[20];
	int r, try;

	assert(len <= 16);

	try = 0;
Again:
	memset(buf, 0, sizeof(buf));
	buf[0] = (cmd << 4) | ((addr >> 16) & 0xF);
	buf[1] = addr >> 8;
	buf[2] = addr;
	buf[3] = len-1;
	r = 3;
	if(data != nil && len > 0){
		if((cmd & CmdRead) == 0)
			memmove(buf+4, data, len);
		r = 4;
		if((cmd & CmdRead) == 0)
			r += len;
	}
	if((r = dpauxio(igfx, dp, buf, r)) < 0){
		trace("%s: dpauxio: dp %c, cmd %x, addr %x, len %d: %r\n",
			igfx->ctlr->name, 'a'+(int)(dp - &igfx->dp[0]), cmd, addr, len);
		return -1;
	}
	if(r > 0 && igfx->type == TypeSKL){
		/* an adapter puts its answer off while it asks the monitor */
		if(buf[0] & (8|2)<<4 && ++try < 50){
			sleep(1);
			goto Again;
		}
		if(buf[0]>>4)
			return -1;
	}
	if(r == 0 || data == nil || len == 0)
		return 0;
	if((cmd & CmdRead) != 0){
		if(--r < len)
			len = r;
		memmove(data, buf+1, len);
	}
	return len;
}

static int
rdpaux(Igfx *igfx, Dp *dp, int addr)
{
	uchar buf[1];
	if(dpauxtra(igfx, dp, CmdNative|CmdRead, addr, buf, 1) != 1)
		return -1;
	return buf[0];
}

static int
wdpaux(Igfx *igfx, Dp *dp, int addr, uchar val)
{
	if(dpauxtra(igfx, dp, CmdNative|CmdWrite, addr, &val, 1) != 1)
		return -1;
	return 0;
}

static int
trainpatt(Igfx *igfx, Dp *dp, int w, int rd, int tr0, int mask1, int mask2)
{
	int ln[4], tr[4], retry, try, i, r;

	ln[0] = ln[1] = ln[2] = ln[3] = 0;
	tr[0] = tr[1] = tr[2] = tr[3] = tr0;
	for(try=0;; try++){
		if(try > 5)
			goto FailPatt;
		sleep(1 << rd);
		for(i=0; i<=w; i++)
			wdpaux(igfx, dp, 0x103 + i, tr[i]);
		sleep(1 << rd);
		if((r = rdpaux(igfx, dp, 0x202)) < 0)
			goto FailPatt;
		trace("lane 0,1 status is %x\n", r);
		retry = 0;
		ln[1] = (r & mask1 << 4) >> 4;
		ln[0] = r & mask1;
		if(r & 0x11){
			if(((r = rdpaux(igfx, dp, 0x204)) & 1) == 0){
				trace("lane 0,1 align status is %x\n", r);
				if((r = rdpaux(igfx, dp, 0x206)) >= 0){
					trace("adjust tr[0,1] %x\n", r);
					if(tr[0] != (r & mask2) << 1){
						tr[0] = (r & mask2) << 1;
						retry++;
					}
					if(tr[1] != ((r & mask2 << 4) >> 4) << 1){
						tr[1] = ((r & mask2 << 4) >> 4) << 1;
						retry++;
					}
				}
			}
		}
		if(w > 1){
			if((r = rdpaux(igfx, dp, 0x202)) < 0)
				goto FailPatt;
			trace("lane 2,3 status is %x\n", r);
			ln[2] = r & mask1;
			ln[3] = (r & mask1 << 4) >> 4;
			if(r & 0x11){
				if((r = rdpaux(igfx, dp, 0x204)) & 0x80){
					trace("lane 2,3 align status is %x\n", r);
					if((r = rdpaux(igfx, dp, 0x207)) >= 0){
						trace("adjust tr[2,3] %x\n", r);
						if(tr[2] != (r & mask2) << 1){
							tr[2] = (r & mask2) << 1;
							retry++;
						}
						if(tr[3] != ((r & mask2 << 4) >> 4) << 1){
							tr[3] = ((r & mask2 << 4) >> 4) << 1;
							retry++;
						}
					}
				}
			}
		}
		for(i=0; i<=w; i++)
			if(ln[i] != mask1)
				retry++;
		if(!retry)
			break;
	}
	trace("pattern finished after try %d: %x %x %x %x\n", try, ln[0], ln[1], ln[2], ln[3]);
	return 0;

FailPatt:
	trace("training pattern failed on try %d: %x %x %x %x\n", try, ln[0], ln[1], ln[2], ln[3]);
	/* disable port */
	dp->ctl.v &= ~(1<<31);
	loadreg(igfx, dp->ctl);
	wdpaux(igfx, dp, 0x102, 0x00);
	return -1;
}

static int
enabledp(Igfx *igfx, Dp *dp)
{
	int r, rd, try;
	u32int w;

	if(dp->ctl.a == 0)
		return 0;
	if((dp->ctl.v & (1<<31)) == 0)
		return 0;

	r = rdpaux(igfx, dp, 0x0);
	trace("DPCD Rev. 1.%d%c\n", (r & ~0xf) >> 4 & 0xf, (r & 0xf) + 0x60);

	/* Link configuration */
	for(try=0; try<30; try++)
		if(wdpaux(igfx, dp, 0x100, (270*MHz) / 27000000) >= 0)
			break;
	if(try >= 30)
		trace("can\'t start training\n");
	w = dp->bufctl.v >> (igfx->type == TypeHSW ? 1 : 19) & 7;
	if(igfx->type == TypeIVB || igfx->type == TypeSNB)
		w = (dp->ctl.v >> 19) & 7;
	trace("using %x lane(s)\n", w+1);
	wdpaux(igfx, dp, 0x101, w+1);

	rd = rdpaux(igfx, dp, 0x0e);
	trace("read interval is %x\n", rd);

	/* Link training pattern 1, see DisplayPort 1.2 Spec, p. 356ff. */
	trace("link training pattern 	\n");
	dp->ctl.v &= ~(7<<8);
	loadreg(igfx, dp->ctl);
	wdpaux(igfx, dp, 0x102, 0x10001);
	wdpaux(igfx, dp, 0x102, 0x21);
	if(trainpatt(igfx, dp, w, rd, 0x1, 0x1, 0x3))
		return -1;

	/* Link training pattern 2, see DisplayPort 1.2 Spec, p. 358ff.  */
	trace("link training pattern 2\n");
	dp->ctl.v &= ~(7<<8);
	dp->ctl.v |= 1<<8;
	loadreg(igfx, dp->ctl);
	wdpaux(igfx, dp, 0x102, 0x10002);
	wdpaux(igfx, dp, 0x102, 0x22);
	if(trainpatt(igfx, dp, w, rd, 0x8, 0x7, 0xc))
		return -1;

	if(igfx->type == TypeHSW){
		/* set link training to idle pattern and wait for 5 idle
		 * patterns */
		trace("idle pattern\n");
		dp->ctl.v &= ~(7<<8);
		dp->ctl.v |= 2<<8;
		loadreg(igfx, dp->ctl);
		for(try=0; try<10; try++){
			sleep(10);
			if(rr(igfx, dp->stat.a) & (1<<25))
				break;
		}
	}

	/* stop training */
	wdpaux(igfx, dp, 0x102, 0x00);
	return 1;
}

/*
 * DisplayPort's link training: send a pattern, and set each lane's
 * voltage and emphasis as the monitor asks until it has locked on.
 * The first pattern is for its clock, the second for the rest.
 */
static int
trainskl(Igfx *igfx, Dp *dp)
{
	/* DDI_BUF_TRANS by voltage and emphasis; the last voltage has no more to give */
	static uchar level[3][4] = {
		0, 1, 2, 3,
		4, 5, 6, 6,
		7, 8, 8, 8,
	};
	static uchar maxpre[3] = { 3, 2, 1 };
	uchar set[4], st[6];
	int i, try, pat, want, ok, v, e, d;

	d = dp - igfx->dp;
	memset(set, 0, sizeof set);
	for(pat=1; pat<=2; pat++){
		csr(igfx, dp->ctl.a, 7<<8, pat-1<<8);
		if(wdpaux(igfx, dp, 0x102, 1<<5 | pat) < 0)	/* not scrambled */
			return -1;
		want = pat == 1 ? 1 : 7;
		for(try=0;; try++){
			v = set[0] & 3;
			e = set[0]>>3 & 3;
			csr(igfx, dp->bufctl.a, 0xF<<24, level[v][e]<<24);
			/* the entries that boost, by 1 */
			i = level[v][e] == 2 || level[v][e] == 3 || level[v][e] == 5
				|| level[v][e] == 6 || level[v][e] == 8;
			csr(igfx, Balance, 7<<8+3*d | 1<<23+d, i ? 1<<8+3*d : 1<<23+d);
			if(dpauxtra(igfx, dp, CmdNative|CmdWrite, 0x103, set, dp->lanes) < 0)
				return -1;
			sleep(20);
			if(dpauxtra(igfx, dp, CmdNative|CmdRead, 0x202, st, sizeof st) != sizeof st)
				return -1;
			ok = pat == 1 || st[2] & 1;
			for(i=0; i<dp->lanes; i++)
				if((st[i/2]>>4*(i&1) & want) != want)
					ok = 0;
			trace("%s: dp %c: pattern %d: set %#ux, status %#ux %#ux %#ux\n",
				igfx->ctlr->name, 'a'+d, pat, set[0], st[0], st[1], st[2]);
			if(ok)
				break;
			if(try == 10)
				return -1;

			/* the port has one setting for all lanes: the most any asks for */
			v = e = 0;
			for(i=0; i<dp->lanes; i++){
				ok = st[4+i/2]>>4*(i&1);
				if((ok & 3) > v)
					v = ok & 3;
				if((ok>>2 & 3) > e)
					e = ok>>2 & 3;
			}
			if(v > 2)
				v = 2;
			if(e > maxpre[v])
				e = maxpre[v];
			memset(set, v | (v == 2)<<2 | e<<3 | (e == maxpre[v])<<5, sizeof set);
		}
	}

	/* idle, then the picture */
	csr(igfx, dp->ctl.a, 7<<8, 2<<8);
	if(sklwait(igfx, dp->stat.a, 1<<25, 1<<25) < 0)
		return -1;
	csr(igfx, dp->ctl.a, 7<<8, 3<<8);
	return wdpaux(igfx, dp, 0x102, 0);
}

/* DisplayPort on the port: its voltages, then the link, before the pipe */
static int
loadskldp(Igfx *igfx, Dp *dp)
{
	static u32int trans[][2] = {
		0x0000201B, 0xA2,
		0x00005012, 0x88,
		0x80007011, 0xCD,
		0x80009010, 0xC0,
		0x0000201B, 0x9D,
		0x80005012, 0xC0,
		0x80007011, 0xC0,
		0x00002016, 0x88,
		0x80005012, 0xC0,
	};
	uchar conf[2];
	int i, d, enh;

	/* on already, if this is to train it again */
	csr(igfx, dp->bufctl.a, 1<<31, 0);
	csr(igfx, dp->ctl.a, 1<<31 | 7<<8, 0);
	sklwait(igfx, dp->bufctl.a, 1<<7, 1<<7);

	d = dp - igfx->dp;
	for(i=0; i<nelem(trans); i++){
		wr(igfx, 0x64E00 + 0x60*d + 8*i, trans[i][0]);
		wr(igfx, 0x64E04 + 0x60*d + 8*i, trans[i][1]);
	}

	/* the monitor awake; it may take a moment to answer */
	for(i=0; wdpaux(igfx, dp, 0x600, 1) < 0; i++){
		if(i == 10)
			return -1;
		sleep(10);
	}
	enh = dp->dpcd[2]>>7;
	conf[0] = dp->rate/(27*MHz);
	conf[1] = enh<<7 | dp->lanes;
	if(dpauxtra(igfx, dp, CmdNative|CmdWrite, 0x100, conf, 2) < 0)
		return -1;
	conf[0] = 0;	/* no spread */
	conf[1] = 1;	/* 8b/10b */
	if(dpauxtra(igfx, dp, CmdNative|CmdWrite, 0x107, conf, 2) < 0)
		return -1;

	wr(igfx, dp->ctl.a, 1<<31 | enh<<18);
	wr(igfx, dp->bufctl.a, 1<<31 | dp->lanes-1<<1);
	if(sklwait(igfx, dp->bufctl.a, 1<<7, 0) < 0)
		return -1;
	if(trainskl(igfx, dp) < 0){
		trace("%s: dp %c: link training failed\n", igfx->ctlr->name, 'a'+d);
		return -1;
	}
	return 0;
}

/*
 * A monitor that wakes up may unplug itself for a second or two, and
 * then an adapter before it forgets the link.  Set up again as soon as
 * it is back, the pipe left on, it holds; later, or with the picture
 * gone meanwhile, the monitor is asleep again and does the same.
 */
static void
relink(Vga *vga, Ctlr *ctlr)
{
	Igfx *igfx;
	Dp *dp;
	uchar st[3];
	int d, i, n, code;

	snarfregs(vga, ctlr);
	igfx = vga->private;
	if(igfx->type != TypeSKL)
		return;
	for(d=1; d<nelem(igfx->dp); d++){
		dp = &igfx->dp[d];
		if((dp->bufctl.v & 1<<31) == 0 || (dp->ctl.v & 1<<31) == 0)
			continue;
		for(i=0; (rr(igfx, 0xC4000) & 1<<20+d) == 0; i++){	/* SDE_ISR */
			if(i == 250)
				break;
			sleep(10);
		}
		if(i == 250)
			continue;
		dp->lanes = (dp->bufctl.v>>1 & 7) + 1;
		if(dpauxtra(igfx, dp, CmdNative|CmdRead, 0x202, st, sizeof st) != sizeof st)
			continue;
		n = 0;
		for(i=0; i<dp->lanes; i++)
			if((st[i/2]>>4*(i&1) & 7) == 7)
				n++;
		if(n == dp->lanes && st[2] & 1)
			continue;
		dp->dpcd[2] = (dp->ctl.v>>18 & 1)<<7;		/* enhanced framing */
		code = rr(igfx, Pllctl1)>>6*sklpll(igfx, d)+1 & 7;
		for(i=0; i<nelem(dprates)-1 && dprates[i].code != code; i++)
			;
		dp->rate = dprates[i].rate;
		if(loadskldp(igfx, dp) < 0)
			trace("%s: dp %c: no link\n", ctlr->name, 'a'+d);
	}
}

static Edid*
snarfdpedid(Igfx *igfx, Dp *dp, int addr)
{
	uchar buf[256];
	int i;
	Edid *e;

	for(i=0; i<sizeof(dp->dpcd); i+=16)
		if(dpauxtra(igfx, dp, CmdNative|CmdRead, i, dp->dpcd+i, 16) != 16)
			return nil;

	if(dp->dpcd[0] == 0)	/* nothing there, dont try to get edid */
		return nil;

	/* start at byte 0: some panels go on from where the last read ended */
	buf[0] = 0;
	if(dpauxtra(igfx, dp, CmdMot|CmdWrite, addr, buf, 1) < 0)
		return nil;

	if(dpauxtra(igfx, dp, CmdMot|CmdRead, addr, nil, 0) < 0)
		return nil;

	for(i=0; i<sizeof(buf); i+=16){
		if(dpauxtra(igfx, dp, CmdMot|CmdRead, addr, buf+i, 16) == 16)
			continue;
		if(dpauxtra(igfx, dp, CmdMot|CmdRead, addr, buf+i, 16) == 16)
			continue;
		if(dpauxtra(igfx, dp, CmdMot|CmdRead, addr, buf+i, 16) == 16)
			continue;
		if(dpauxtra(igfx, dp, CmdMot|CmdRead, addr, buf+i, 16) == 16)
			continue;
		if(dpauxtra(igfx, dp, CmdMot|CmdRead, addr, buf+i, 16) == 16)
			continue;
		return nil;
	}

	dpauxtra(igfx, dp, CmdRead, addr, nil, 0);

	if((e = parseedid128(edidshift(buf))) == nil)
		trace("%s: snarfdpedid: dp %c: %r\n", igfx->ctlr->name, 'a'+(int)(dp - &igfx->dp[0]));
	return e;
}

enum {
	GMBUSCP = 0,	/* Clock/Port selection */
	GMBUSCS = 1,	/* Command/Status */
	GMBUSST = 2,	/* Status Register */
	GMBUSDB	= 3,	/* Data Buffer Register */
	GMBUSIM = 4,	/* Interrupt Mask */
	GMBUSIX = 5,	/* Index Register */
};
	
/*
 * GMBUS2's in-use bit is a lock in the hardware: reading it sets
 * it, writing it 1 clears it.  Two aux/vga at once (a watcher's
 * poll and one by hand) otherwise mix their transfers and an EDID
 * read fails.  One left set by a program that died goes after a
 * second.
 */
static void
gmbuslock(Igfx *igfx)
{
	int t;

	/* an erratum: the unit's clock must not stop meanwhile */
	if(igfx->type == TypeSKL)
		csr(igfx, 0xC2020, 0, 1<<31);
	for(t=0; t<200; t++){
		if((rr(igfx, igfx->gmbus[GMBUSST].a) & 1<<15) == 0)
			return;
		sleep(5);
	}
	trace("%s: gmbus lock broken\n", igfx->ctlr->name);
}

static void
gmbusunlock(Igfx *igfx)
{
	/* a transfer left hanging (NAK or timeout): the engine reset */
	if(rr(igfx, igfx->gmbus[GMBUSST].a) & (1<<10 | 1<<9)){
		wr(igfx, igfx->gmbus[GMBUSCS].a, 1<<31);
		wr(igfx, igfx->gmbus[GMBUSCS].a, 0);
	}
	wr(igfx, igfx->gmbus[GMBUSCP].a, 0);
	wr(igfx, igfx->gmbus[GMBUSST].a, 1<<15);
	if(igfx->type == TypeSKL)
		csr(igfx, 0xC2020, 1<<31, 0);
}

static int gmbusread1(Igfx*, int, int, uchar*, int);

static int
gmbusread(Igfx *igfx, int port, int addr, uchar *data, int len)
{
	int n;

	if(igfx->gmbus[GMBUSCP].a == 0)
		return -1;
	gmbuslock(igfx);
	n = gmbusread1(igfx, port, addr, data, len);
	gmbusunlock(igfx);
	return n;
}

static int
gmbusread1(Igfx *igfx, int port, int addr, uchar *data, int len)
{
	u32int x, y;
	int n, t;

	x = 0;
	wr(igfx, igfx->gmbus[GMBUSCP].a, port);
	wr(igfx, igfx->gmbus[GMBUSIX].a, 0);

	/* bus cycle without index and stop, byte count, slave address, read */
	wr(igfx, igfx->gmbus[GMBUSCS].a, 1<<30 | 5<<25 | len<<16 | addr<<1 | 1);

	n = 0;
	while(len > 0){
		x = 0;
		for(t=0; t<100; t++){
			x = rr(igfx, igfx->gmbus[GMBUSST].a);
			if(x & (1<<11))
				break;
			sleep(5);
		}
		if((x & (1<<11)) == 0 || (x & 1<<10) != 0)
			return -1;	/* timeout, or no acknowledge */

		t = 4 - (x & 3);
		if(t > len)
			t = len;
		len -= t;

		y = rr(igfx, igfx->gmbus[GMBUSDB].a);
		switch(t){
		case 4:
			data[n++] = y & 0xff, y >>= 8;
		case 3:
			data[n++] = y & 0xff, y >>= 8;
		case 2:
			data[n++] = y & 0xff, y >>= 8;
		case 1:
			data[n++] = y & 0xff;
		}
	}

	/*
	 * the stop cycle runs on after the last byte: wait for the bus
	 * to go idle, or the next transfer, started at full speed, is
	 * not acknowledged
	 */
	for(t=0; t<100; t++){
		x = rr(igfx, igfx->gmbus[GMBUSST].a);
		if((x & 1<<9) == 0)
			break;
		sleep(1);
	}
	if(x & (1<<10 | 1<<9))
		return -1;

	return n;
}

static Edid*
snarfgmedid(Igfx *igfx, int port, int addr)
{
	uchar buf[256];
	int i;

	/*
	 * read twice; a few tries, as a monitor or panel may not
	 * answer every time (a reset in gmbusunlock between them)
	 */
	for(i=0; i<3; i++){
		if(i > 0)
			sleep(20);
		if(gmbusread(igfx, port, addr, buf, 128) != 128)
			continue;
		if(gmbusread(igfx, port, addr, buf + 128, 128) != 128)
			continue;
		return parseedid128(edidshift(buf));
	}
	return nil;
}

/*
 * The SDVO chips' control bus, bit-banged through its GPIO pair
 * like the other OSes do: the GMBUS engine fails to talk to them.
 */
enum {
	SdvoPin		= 5,	/* default control bus: GMBUS pin pair 5 (dpb) */

	GpClkdirmask	= 1<<0,
	GpClkdirout	= 1<<1,
	GpClkvalmask	= 1<<2,
	GpClkin		= 1<<4,
	GpDatdirmask	= 1<<8,
	GpDatdirout	= 1<<9,
	GpDatvalmask	= 1<<10,
	GpDatin		= 1<<12,
	GpPullupoff	= 1<<5 | 1<<13,
};

typedef struct Bb Bb;
struct Bb {
	Igfx	*igfx;
	u32int	a;
	u32int	keep;
};

/* a few register reads: some microseconds, under 100 kHz */
static void
bbdelay(Bb *b)
{
	int i;

	for(i=0; i<8; i++)
		rr(b->igfx, b->a);
}

/* a line goes high by letting go of it, low by driving it */
static int
bbscl(Bb *b, int hi)
{
	int t;

	wr(b->igfx, b->a, b->keep | GpClkdirmask | (hi ? 0 : GpClkdirout|GpClkvalmask));
	bbdelay(b);
	if(!hi)
		return 0;
	for(t=0; (rr(b->igfx, b->a) & GpClkin) == 0; t++){
		if(t >= 2000){
			werrstr("clock held low");
			return -1;
		}
		bbdelay(b);
	}
	return 0;
}

static void
bbsda(Bb *b, int hi)
{
	wr(b->igfx, b->a, b->keep | GpDatdirmask | (hi ? 0 : GpDatdirout|GpDatvalmask));
	bbdelay(b);
}

static int
bbstart(Bb *b)
{
	bbsda(b, 1);
	if(bbscl(b, 1) < 0)
		return -1;
	bbsda(b, 0);
	bbscl(b, 0);
	return 0;
}

static void
bbstop(Bb *b)
{
	bbsda(b, 0);
	bbscl(b, 1);
	bbsda(b, 1);
}

/* 0 when acknowledged */
static int
bbput(Bb *b, int v)
{
	int i, nak;

	for(i=7; i>=0; i--){
		bbsda(b, v>>i & 1);
		if(bbscl(b, 1) < 0)
			return -1;
		bbscl(b, 0);
	}
	bbsda(b, 1);
	if(bbscl(b, 1) < 0)
		return -1;
	nak = (rr(b->igfx, b->a) & GpDatin) != 0;
	bbscl(b, 0);
	if(nak){
		werrstr("nak");
		return -1;
	}
	return 0;
}

static int
bbget(Bb *b, int ack)
{
	int i, v;

	v = 0;
	bbsda(b, 1);
	for(i=0; i<8; i++){
		if(bbscl(b, 1) < 0)
			return -1;
		v = v<<1 | (rr(b->igfx, b->a) & GpDatin) != 0;
		bbscl(b, 0);
	}
	bbsda(b, !ack);
	if(bbscl(b, 1) < 0)
		return -1;
	bbscl(b, 0);
	bbsda(b, 1);
	return v;
}

/* GPIO register of a GMBUS pin pair */
static u32int
gpioreg(int pin)
{
	static u32int reg[] = {
		0, 0x5014, 0x5010, 0x5018, 0x501C, 0x5020, 0x5024,
	};

	if(pin <= 0 || pin >= nelem(reg))
		return 0;
	return reg[pin];
}

static int
bbinit(Bb *b, Igfx *igfx, int pin)
{
	u32int v;

	b->igfx = igfx;
	if((b->a = gpioreg(pin)) == 0){
		werrstr("bad pin %d", pin);
		return -1;
	}
	trace("%s: gmbus %#.8ux %#.8ux %#.8ux %#.8ux %#.8ux %#.8ux\n", igfx->ctlr->name,
		rr(igfx, igfx->gmbus[0].a), rr(igfx, igfx->gmbus[1].a),
		rr(igfx, igfx->gmbus[2].a), rr(igfx, igfx->gmbus[3].a),
		rr(igfx, igfx->gmbus[4].a), rr(igfx, igfx->gmbus[5].a));
	/*
	 * hand the pins from the GMBUS engine to the GPIO bits,
	 * resetting the engine in case a transfer was left hanging
	 */
	if(rr(igfx, igfx->gmbus[GMBUSST].a) & 1<<9){
		wr(igfx, igfx->gmbus[GMBUSCS].a, 1<<31);
		wr(igfx, igfx->gmbus[GMBUSCS].a, 0);
	}
	wr(igfx, igfx->gmbus[GMBUSCP].a, 0);
	trace("%s: gpio a-f %#.8ux %#.8ux %#.8ux %#.8ux %#.8ux %#.8ux\n", igfx->ctlr->name,
		rr(igfx, 0x5010), rr(igfx, 0x5014), rr(igfx, 0x5018),
		rr(igfx, 0x501C), rr(igfx, 0x5020), rr(igfx, 0x5024));
	v = rr(igfx, b->a);
	b->keep = v & GpPullupoff;
	bbsda(b, 1);
	bbscl(b, 1);
	trace("%s: gpio %#ux: %#.8ux, released %#.8ux\n", igfx->ctlr->name,
		b->a, v, rr(igfx, b->a));
	return 0;
}

/* write wn bytes, then read rn bytes after a repeated start; -1 on error */
static int
bbxfer(Bb *b, int addr, uchar *w, int wn, uchar *r, int rn)
{
	int i, v;

	if(bbstart(b) < 0)
		return -1;
	if(wn > 0){
		if(bbput(b, addr<<1) < 0)
			goto Err;
		for(i=0; i<wn; i++)
			if(bbput(b, w[i]) < 0)
				goto Err;
		if(rn > 0 && bbstart(b) < 0)
			goto Err;
	}
	if(rn > 0){
		if(bbput(b, addr<<1 | 1) < 0)
			goto Err;
		for(i=0; i<rn; i++){
			if((v = bbget(b, i < rn-1)) < 0)
				goto Err;
			r[i] = v;
		}
	}
	bbstop(b);
	return 0;
Err:
	bbstop(b);
	return -1;
}

/*
 * The video BIOS's tables (VBT) list the outputs the board wired:
 * for SDVO, the chip's address and the pin pair of its control bus.
 */
static void
snarfvbt(Igfx *igfx)
{
	enum { Romsize = 0x10000 };
	uchar *rom, *p, *e, *b, *d;
	int fd, i, n, len, bdb, size, nchild;
	Sdvo *s;

	if((fd = open("#P/realmodemem", OREAD)) < 0)
		return;
	rom = alloc(Romsize);
	n = pread(fd, rom, Romsize, 0xC0000);
	close(fd);
	if(n < 0x100 || rom[0] != 0x55 || rom[1] != 0xAA)
		goto Out;
	for(p = rom; p+4 <= rom+n; p++)
		if(memcmp(p, "$VBT", 4) == 0)
			break;
	if(p+0x30 > rom+n)
		goto Out;
	bdb = p[0x1C] | p[0x1D]<<8 | p[0x1E]<<16 | p[0x1F]<<24;
	b = p + bdb;
	if(bdb <= 0 || b+0x16 > rom+n || memcmp(b, "BIOS_DATA_BLOCK", 15) != 0)
		goto Out;
	trace("%s: vbt: bdb version %d\n", igfx->ctlr->name, b[0x10] | b[0x11]<<8);
	e = b + (b[0x14] | b[0x15]<<8);
	if(e > rom+n)
		e = rom+n;
	b += b[0x12] | b[0x13]<<8;
	for(; b+3 <= e; b += 3+len){
		len = b[1] | b[2]<<8;
		if(b+3+len > e)
			break;
		if(b[0] != 2 || len < 5)	/* general definitions */
			continue;
		size = b[3+4];
		if(size < 20)
			break;
		nchild = (len - 5) / size;
		for(i=0; i<nchild; i++){
			d = b+3+5 + i*size;
			if((d[2] | d[3]) == 0)
				continue;
			trace("%s: vbt: child %d: type %#.4ux port %d i2c pin %d addr %#.2ux ddc pin %d\n",
				igfx->ctlr->name, i, d[2] | d[3]<<8, d[16], d[17], d[18], d[19]);
			/* dvo port 1 = SDVO B, 2 = SDVO C */
			if(d[16] < 1 || d[16] > 2 || d[18] == 0)
				continue;
			s = &igfx->sdvo[d[16]-1];
			s->addr = d[18] >> 1;
			if(gpioreg(d[17]) != 0)
				s->pin = d[17];
		}
		break;
	}
Out:
	free(rom);
}

/*
 * The SDVO command protocol: arguments go into registers 7 down to 0,
 * the opcode into 8, which runs it; register 9 then holds the status
 * and 10 on the return values.
 */
enum {
	SdvoAddr	= 0x38,	/* SDVO B's chip; C's is 0x39 */

	SdvoArg0	= 0x07,
	SdvoOpcode	= 0x08,
	SdvoStatus	= 0x09,
	SdvoReturn0	= 0x0A,

	SdvoOK		= 1,
	SdvoPending	= 4,

	SdvoGetcaps	= 0x02,
	SdvoGettrained	= 0x03,
	SdvoSetactive	= 0x05,
	SdvoSetinoutmap	= 0x07,
	SdvoGetattached	= 0x0B,
	SdvoSettargetin	= 0x10,
	SdvoSettargetout	= 0x11,
	SdvoSetintimings1	= 0x14,
	SdvoSetintimings2	= 0x15,
	SdvoSetouttimings1	= 0x16,
	SdvoSetouttimings2	= 0x17,
	SdvoSetclockmult	= 0x21,
	SdvoBusswitch	= 0x7A,

	SdvoTmds	= 1<<0 | 1<<8,	/* TMDS0, TMDS1 output flags */

	SdvoDetected	= 1<<2,	/* in SDVOx: a chip is strapped there */
};

static int
sdvowr(Bb *b, Sdvo *s, int reg, int val)
{
	uchar w[2];

	w[0] = reg;
	w[1] = val;
	return bbxfer(b, s->addr, w, 2, nil, 0);
}

static int
sdvord(Bb *b, Sdvo *s, int reg, uchar *val)
{
	uchar w;

	w = reg;
	return bbxfer(b, s->addr, &w, 1, val, 1);
}

static int
sdvocmd(Bb *b, Sdvo *s, int cmd, uchar *arg, int narg, uchar *ret, int nret)
{
	uchar st;
	int i, t;

	for(i=0; i<narg; i++)
		if(sdvowr(b, s, SdvoArg0-i, arg[i]) < 0)
			goto Err;
	if(sdvowr(b, s, SdvoOpcode, cmd) < 0)
		goto Err;
	st = SdvoPending;
	for(t=0; t<50; t++){
		if(sdvord(b, s, SdvoStatus, &st) < 0)
			goto Err;
		if(st != SdvoPending)
			break;
		sleep(1);
	}
	if(st != SdvoOK){
		werrstr("status %d", st);
		goto Err;
	}
	for(i=0; i<nret; i++)
		if(sdvord(b, s, SdvoReturn0+i, ret+i) < 0)
			goto Err;
	return 0;
Err:
	trace("%s: sdvo %#ux: command %#ux: %r\n", b->igfx->ctlr->name, s->addr, cmd);
	return -1;
}

/* x: 0 = SDVO B, 1 = C; leaves addr 0 if no chip answers */
static void
snarfsdvo(Igfx *igfx, int x)
{
	Sdvo *s;
	Bb b;
	uchar r[2];

	s = &igfx->sdvo[x];
	if(((x == 0 ? igfx->sdvob.v : igfx->sdvoc.v) & SdvoDetected) == 0
	&& s->addr == 0){
		s->addr = 0;
		return;
	}
	/* the BIOS's tables said where, else the usual place */
	if(s->addr == 0)
		s->addr = SdvoAddr + x;
	if(s->pin == 0)
		s->pin = SdvoPin;
	if(bbinit(&b, igfx, s->pin) < 0){
		s->addr = 0;
		return;
	}
	if(sdvocmd(&b, s, SdvoGetcaps, nil, 0, s->caps, sizeof s->caps) < 0){
		s->addr = 0;
		return;
	}
	s->outputs = s->caps[6] | s->caps[7]<<8;
	if(sdvocmd(&b, s, SdvoGetattached, nil, 0, r, 2) == 0)
		s->attached = r[0] | r[1]<<8;
	trace("%s: sdvo %c: chip %#ux/%#ux outputs %#ux attached %#ux\n", igfx->ctlr->name,
		'b'+x, s->caps[0], s->caps[1], s->outputs, s->attached);
}

/*
 * The monitor's EDID, through the chip: switch the control bus
 * to one of its DDC buses (which one the board wired, the BIOS's
 * tables would say; try each), then read it in the next transfer:
 * the switch holds until that transfer's stop.
 */
static Edid*
snarfsdvoedid(Igfx *igfx, Sdvo *s)
{
	uchar buf[256], b, z;
	Edid *e;
	Bb bb;
	int i;

	if(bbinit(&bb, igfx, s->pin) < 0)
		return nil;
	for(i=1; i<=3; i++){
		b = 1<<i;	/* DDC1, DDC2, DDC3 */
		if(sdvocmd(&bb, s, SdvoBusswitch, &b, 1, nil, 0) < 0)
			return nil;
		z = 0;
		if(bbxfer(&bb, 0x50, &z, 1, buf, 128) < 0){
			trace("%s: sdvo %#ux: ddc %d: %r\n", igfx->ctlr->name, s->addr, i);
			continue;
		}
		memmove(buf+128, buf, 128);
		if((e = parseedid128(edidshift(buf))) != nil){
			s->ddc = b;
			return e;
		}
		trace("%s: sdvo %#ux: ddc %d: bad edid\n", igfx->ctlr->name, s->addr, i);
	}
	return nil;
}

/* the chip of an SDVO port, if one answered */
static int
issdvo(Igfx *igfx, int port)
{
	if(igfx->type != TypeG45 || (port != PortDPB && port != PortDPC))
		return 0;
	return igfx->sdvo[port-PortDPB].addr != 0;
}

/*
 * A digital port with an HDMI or DVI monitor on a PCH (Ironlake to
 * Ivy Bridge): it has its own register (HDMI_CTL), not the DP one's;
 * a passive DP-to-HDMI adapter makes a DP port one.
 */
static int
ispchhdmi(Igfx *igfx, int port)
{
	if(igfx->type != TypeILK && igfx->type != TypeSNB && igfx->type != TypeIVB)
		return 0;
	if(port < PortDPB || port > PortDPD)
		return 0;
	return igfx->dp[port-PortDPA].hdmi && igfx->hdmi[port-PortDPA].ctl.a != 0;
}

/*
 * Where the SDVO pixel multiplier goes: 'p' in the port
 * register (915), 'd' in the DPLL (945, G33, Pineview), 0 where
 * aux/vga doesn't know (G4x keeps it in DPLL_MD).
 */
static int
sdvomultreg(Igfx *igfx)
{
	switch(igfx->pci->did){
	case 0x2582: case 0x2592: case 0x258a:
		return 'p';
	case 0x2772: case 0x27a2: case 0x27ae:
	case 0x29b2: case 0x29c2: case 0x29d2:
	case 0xa001: case 0xa011:
		return 'd';
	}
	return 0;
}

static int
lowbit(int v)
{
	return v & -v;
}

/* the mode as an EDID detailed timing descriptor, split in two */
static void
sdvodtd(uchar *d, Mode *m)
{
	int clk, hbl, hsl, hso, vbl, vsl, vso;

	clk = m->frequency / 10000;
	hbl = m->ht - m->x;
	hsl = m->ehs - m->shs;
	hso = m->shs - m->x;
	vbl = m->vt - m->y;
	vsl = m->vre - m->vrs;
	vso = m->vrs - m->y;

	d[0] = clk;
	d[1] = clk >> 8;
	d[2] = m->x;
	d[3] = hbl;
	d[4] = (m->x>>8 & 0xF)<<4 | (hbl>>8 & 0xF);
	d[5] = m->y;
	d[6] = vbl;
	d[7] = (m->y>>8 & 0xF)<<4 | (vbl>>8 & 0xF);

	d[8] = hso;
	d[9] = hsl;
	d[10] = (vso & 0xF)<<4 | (vsl & 0xF);
	d[11] = (hso & 0x300)>>2 | (hsl & 0x300)>>4 | (vso & 0x30)>>2 | (vsl & 0x30)>>4;
	d[12] = 0x18;
	if(m->interlace == 'v')
		d[12] |= 0x80;
	if(m->hsync != '-')
		d[12] |= 0x02;
	if(m->vsync != '-')
		d[12] |= 0x04;
	d[13] = 0;
	d[14] = vso & 0xC0;
	d[15] = 0;
}

/* set the port up for the mode on pipe A; returns the pipe */
static int
initsdvo(Igfx *igfx, int port, Mode *m)
{
	Sdvo *s;
	Reg *r;
	int x;

	s = &igfx->sdvo[port-PortDPB];
	r = port == PortDPB ? &igfx->sdvob : &igfx->sdvoc;
	x = 0;	/* pipe A: the BIOS puts the panel on B */

	/* a monitor on a TMDS output first, then any TMDS output, then any */
	if((s->output = lowbit(s->attached & SdvoTmds)) == 0)
	if((s->output = lowbit(s->outputs & SdvoTmds)) == 0)
	if((s->output = lowbit(s->attached)) == 0)
		s->output = lowbit(s->outputs);
	if(s->output == 0)
		error("%s: sdvo %c: no outputs\n", igfx->ctlr->name, 'b'+port-PortDPB);

	/* the link runs at 100 MHz or more */
	if(m->frequency >= 100*MHz)
		s->mult = 1;
	else if(m->frequency >= 50*MHz)
		s->mult = 2;
	else
		s->mult = 4;
	if(s->mult > 1 && sdvomultreg(igfx) == 0)
		error("%s: sdvo: dot clock %d too slow\n", igfx->ctlr->name, m->frequency);

	sdvodtd(s->dtd, m);

	/* keep the strap bits, then enable on pipe x with a border */
	if(port == PortDPB)
		r->v &= 1<<26 | 1<<17 | 1<<16 | 1<<14;
	else
		r->v &= 1<<26 | 1<<17;
	r->v |= 1<<31 | x<<30 | 9<<19 | 1<<7;
	if(sdvomultreg(igfx) == 'p')
		r->v |= (s->mult-1) << 23;

	s->on = 1;
	trace("%s: sdvo %c: output %#ux mult %d\n", igfx->ctlr->name,
		'b'+port-PortDPB, s->output, s->mult);
	return x;
}

static int
sdvocmd16(Bb *b, Sdvo *s, int cmd, int v)
{
	uchar a[2];

	a[0] = v;
	a[1] = v >> 8;
	return sdvocmd(b, s, cmd, a, 2, nil, 0);
}

/* all chips' outputs off */
static void
sdvooff(Igfx *igfx)
{
	Sdvo *s;
	Bb b;

	for(s = igfx->sdvo; s < igfx->sdvo + nelem(igfx->sdvo); s++){
		if(s->addr == 0 || bbinit(&b, igfx, s->pin) < 0)
			continue;
		sdvocmd16(&b, s, SdvoSetactive, 0);
	}
}

/* the driven chips' map and timings, before the pipe starts */
static void
sdvosetup(Igfx *igfx)
{
	uchar a[4];
	Sdvo *s;
	Bb b;

	for(s = igfx->sdvo; s < igfx->sdvo + nelem(igfx->sdvo); s++){
		if(!s->on || bbinit(&b, igfx, s->pin) < 0)
			continue;
		a[0] = s->output;
		a[1] = s->output >> 8;
		a[2] = a[3] = 0;
		sdvocmd(&b, s, SdvoSetinoutmap, a, 4, nil, 0);
		sdvocmd16(&b, s, SdvoSettargetout, s->output);
		sdvocmd(&b, s, SdvoSetouttimings1, s->dtd, 8, nil, 0);
		sdvocmd(&b, s, SdvoSetouttimings2, s->dtd+8, 8, nil, 0);
		a[0] = 0;	/* input 0 */
		sdvocmd(&b, s, SdvoSettargetin, a, 1, nil, 0);
		sdvocmd(&b, s, SdvoSetintimings1, s->dtd, 8, nil, 0);
		sdvocmd(&b, s, SdvoSetintimings2, s->dtd+8, 8, nil, 0);
		a[0] = s->mult == 4 ? 8 : s->mult;
		sdvocmd(&b, s, SdvoSetclockmult, a, 1, nil, 0);
	}
}

/* after the ports: a frame for the link to lock, then the outputs on */
static void
sdvoon(Igfx *igfx)
{
	uchar t[2];
	Sdvo *s;
	Bb b;

	for(s = igfx->sdvo; s < igfx->sdvo + nelem(igfx->sdvo); s++){
		if(!s->on || bbinit(&b, igfx, s->pin) < 0)
			continue;
		sleep(50);
		if(sdvocmd(&b, s, SdvoGettrained, nil, 0, t, 1) == 0 && (t[0] & 1) == 0)
			trace("%s: sdvo %#ux: input not trained\n", igfx->ctlr->name, s->addr);
		sdvocmd16(&b, s, SdvoSetactive, s->output);
	}
}

Ctlr igfx = {
	"igfx",			/* name */
	snarf,			/* snarf */
	options,		/* options */
	init,			/* init */
	load,			/* load */
	dump,			/* dump */
	.show = show,
	.relink = relink,
};

Ctlr igfxhwgc = {
	"igfxhwgc",
};
