#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "ureg.h"

#include "vmx.h"

static Vmops *vmops;	/* the back end in use, nil without one */
static Vmops *vmopstab[4];
static int nvmopstab;

static char Equit[] = "vmx: ending";

static char *statenames[] = {
	[VMXINIT] "init",
	[VMXREADY] "ready",
	[VMXRUNNING] "running",
	[VMXDEAD] "dead",
	[VMXENDING]"ending"
};

static Vmx *moribund;
static RWLock vmxtablock;	/* read at each exit of each VM: no QLock */
static Vmx **vmxtab;
static int nvmxtab;

static uvlong
parseval(char *s)
{
	uvlong v;
	char *p;

	v = strtoull(s, &p, 0);
	if(p == s || *p != 0)
		error("invalid value");
	return v;
}

static void
xcr0write(Vmx *vmx, uvlong v)
{
	vmx->xcr0 = (v | 1) & m->xcr0;
}

static void
dr6write(Vmx *vmx, uvlong v)
{
	vmx->dr[6] = (u32int) v;
}

/* for the back ends' link functions: vmxreset takes the first that is there */
void
addvmops(Vmops *o)
{
	if(nvmopstab < nelem(vmopstab))
		vmopstab[nvmopstab++] = o;
}

void
vmxprocrestore(Proc *p)
{
	int s;
	Vmx *vmx;

	s = splhi();
	vmx = p->vmx;
	if(vmxmach->active != vmx){
		if(vmx != nil && vmops->load != nil)
			vmops->load(vmx);
		vmxmach->active = vmx;
	}
	splx(s);
}

typedef struct GuestReg GuestReg;
struct GuestReg {
	int offset; /* the back end's number for it, or a VMXVAR */
	u8int size; /* in bytes; 0 means == uintptr */
	char *name;
	void (*write)(Vmx *, uvlong);
};
#define VMXVAR(x) ~(ulong)&(((Vmx*)0)->x)
#define UREG(x) VMXVAR(ureg.x)

/*
 * regs lists the registers in this order, and register i is at offset
 * 8*i in regsraw.  The first NUREG are kept in vmx->ureg while the guest
 * is stopped, so regsraw gets at them without waiting for whoever has the VM.
 */
static GuestReg guestregs[] = {
	{UREG(pc), 0, "pc"},
	{UREG(sp), 0, "sp"},
	{UREG(flags), 0, "flags"},
	{UREG(ax), 0, "ax"},
	{UREG(bx), 0, "bx"},
	{UREG(cx), 0, "cx"},
	{UREG(dx), 0, "dx"},
	{UREG(bp), 0, "bp"},
	{UREG(si), 0, "si"},
	{UREG(di), 0, "di"},
#ifdef RMACH
	{UREG(r8), 0, "r8"},
	{UREG(r9), 0, "r9"},
	{UREG(r10), 0, "r10"},
	{UREG(r11), 0, "r11"},
	{UREG(r12), 0, "r12"},
	{UREG(r13), 0, "r13"},
	{UREG(r14), 0, "r14"},
	{UREG(r15), 0, "r15"},
#endif
#ifdef RMACH
#define NUREG 18
#else
#define NUREG 10
#endif
	{Rgdtrbase, 0, "gdtrbase"},
	{Rgdtrlimit, 4, "gdtrlimit"},
	{Ridtrbase, 0, "idtrbase"},
	{Ridtrlimit, 4, "idtrlimit"},
	{Rcs, 2, "cs"},
	{Rcsbase, 0, "csbase"},
	{Rcslimit, 4, "cslimit"},
	{Rcsperm, 4, "csperm"},
	{Rds, 2, "ds"},
	{Rdsbase, 0, "dsbase"},
	{Rdslimit, 4, "dslimit"},
	{Rdsperm, 4, "dsperm"},
	{Res, 2, "es"},
	{Resbase, 0, "esbase"},
	{Reslimit, 4, "eslimit"},
	{Resperm, 4, "esperm"},
	{Rfs, 2, "fs"},
	{Rfsbase, 0, "fsbase"},
	{Rfslimit, 4, "fslimit"},
	{Rfsperm, 4, "fsperm"},
	{Rgs, 2, "gs"},
	{Rgsbase, 0, "gsbase"},
	{Rgslimit, 4, "gslimit"},
	{Rgsperm, 4, "gsperm"},
	{Rss, 2, "ss"},
	{Rssbase, 0, "ssbase"},
	{Rsslimit, 4, "sslimit"},
	{Rssperm, 4, "ssperm"},
	{Rtr, 2, "tr"},
	{Rtrbase, 0, "trbase"},
	{Rtrlimit, 4, "trlimit"},
	{Rtrperm, 4, "trperm"},
	{Rldtr, 2, "ldtr"},
	{Rldtrbase, 0, "ldtrbase"},
	{Rldtrlimit, 4, "ldtrlimit"},
	{Rldtrperm, 4, "ldtrperm"},
	{Rcr0real, 0, "cr0real"},
	{Rcr0fake, 0, "cr0fake"},
	{Rcr0mask, 0, "cr0mask"},
	{VMXVAR(cr2), 0, "cr2"},
	{Rcr3, 0, "cr3"},
	{Rcr4real, 0, "cr4real"},
	{Rcr4fake, 0, "cr4fake"},
	{Rcr4mask, 0, "cr4mask"},
	{Rpat, 8, "pat"},
	{Refer, 8, "efer"},
	{Rsysentercs, 4, "sysentercs"},
	{Rsysenteresp, 0, "sysenteresp"},
	{Rsysentereip, 0, "sysentereip"},
	{VMXVAR(dr[0]), 0, "dr0"},
	{VMXVAR(dr[1]), 0, "dr1"},
	{VMXVAR(dr[2]), 0, "dr2"},
	{VMXVAR(dr[3]), 0, "dr3"},
	{VMXVAR(dr[6]), 0, "dr6", dr6write},
	{VMXVAR(xcr0), 0, "xcr0", xcr0write},
	{Rdr7, 0, "dr7"},
	{Rtscoffset, 8, "tscoffset"},
	{Rinstrerr, 4, "instructionerror"},
	{Rexreason, 4, "exitreason"},
	{Rexqual, 0, "exitqualification"},
	{Rexintrinfo, 4, "exitinterruptinfo"},
	{Rexintrcode, 4, "exitinterruptcode"},
	{Rexinstrlen, 4, "exitinstructionlen"},
	{Rexinstrinfo, 4, "exitinstructioninfo"},
	{Rexva, 0, "exitva"},
	{Rexpa, 0, "exitpa"},
	{Ridtvecinfo, 4, "idtinterruptinfo"},
	{Ridtveccode, 4, "idtinterruptcode"},
};

static int
vmokpage(u64int addr)
{
	return (addr & 0xfff) == 0 && addr >> 48 == 0;
}

static uvlong *
eptwalk(Vmx *vmx, uvlong addr)
{
	uvlong *tab, *nt;
	uvlong v;
	int i;
	
	tab = vmx->pml4;
	if(tab == nil)
		error(Egreg);
	for(i = 3; i >= 1; i--){
		tab += addr >> 12 + 9 * i & 0x1ff;
		v = *tab;
		if((v & 3) == 0){
			nt = mallocalign(BY2PG, BY2PG, 0, 0);
			if(nt == nil)
				error(Enomem);
			memset(nt, 0, BY2PG);
			v = PADDR(nt) | vmops->tabbits;
			*tab = v;
		}
		tab = KADDR(v & ~0xfff);
	}
	return tab + (addr >> 12 & 0x1ff);
}

static void
eptfree(uvlong *tab, int level)
{
	int i;
	uvlong v, *t;
	
	if(tab == nil)
		error(Egreg);
	if(level < 3){
		for(i = 0; i < 512; i++){
			v = tab[i];
			if((v & 3) == 0)
				continue;
			t = KADDR(v & ~0xfff);
			eptfree(t, level + 1);
			tab[i] = 0;
		}
	}
	if(level > 0)
		free(tab);		
}

static void
epttranslate(Vmx *vmx, VmMem *mp, uvlong end)
{
	uvlong p, v, bits;

	if((mp->addr & 0xfff) != 0 || (end & 0xfff) != 0 || (uint)mp->attr >= 0x1000)
		error(Egreg);
	if(mp->seg != nil){
		switch(mp->seg->type & SG_TYPE){
		default:
			error(Egreg);
		case SG_FIXED:
		case SG_STICKY:
			break;
		}
		if(mp->seg->base + mp->off + (end - mp->addr) > mp->seg->top)
			error(Egreg);
		bits = vmops->mapbits(mp->attr);
		for(p = mp->addr, v = mp->off; p != end; p += BY2PG, v += BY2PG)
			*eptwalk(vmx, p) = mp->seg->map[v/PTEMAPMEM]->pages[(v & PTEMAPMEM-1)/BY2PG]->pa | bits;
	}else {
		for(p = mp->addr; p != end; p += BY2PG)
			*eptwalk(vmx, p) = 0;
	}
	vmx->onentry |= FLUSH;
}

static char *mtype[] = {"uc", "wc", "02", "03", "wt", "wp", "wb", "07"};

static int
cmdgetmeminfo(VmCmd *cmd, va_list va)
{
	VmMem *mp;
	char *p0, *e, *p;
	char attr[4];
	char mt[4];
	
	p0 = va_arg(va, char *);
	e = va_arg(va, char *);
	p = p0;
	if(p < e)
		*p = 0;
	for(mp = cmd->vmx->mem.next; mp != &cmd->vmx->mem; mp = mp->next){
		if(mp->seg == nil)
			continue;
		attr[0] = (mp->attr & 1) != 0 ? 'r' : '-';
		attr[1] = (mp->attr & 2) != 0 ? 'w' : '-';
		attr[2] = (mp->attr & 4) != 0 ? 'x' : '-';
		attr[3] = 0;
		*(ushort*)mt = *(u16int*)mtype[mp->attr >> 3 & 7];
		mt[2] = (mp->attr & 0x40) != 0 ? '!' : 0;
		mt[3] = 0;
		p = seprint(p, e, "%s %s %#llux %#llux %s %#llux\n",
			attr, mt, mp->addr, mp->next->addr, mp->name, (uvlong)mp->off);
	}
	return p - p0;
}

static void
vmmeminsert(VmMem *l, VmMem *p)
{
	p->prev = l->prev;
	p->next = l;
	p->prev->next = p;
	p->next->prev = p;
}

static VmMem *
vmmemremove(VmMem *p)
{
	VmMem *r;
	
	r = p->next;
	p->next->prev = p->prev;
	p->prev->next = p->next;
	free(p->name);
	putseg(p->seg);
	free(p);
	return r;
}

static int
cmdclearmeminfo(VmCmd *cmd, va_list)
{
	VmMem *mp;
	Vmx *vmx;

	vmx = cmd->vmx;
	eptfree(cmd->vmx->pml4, 0);
	for(mp = vmx->mem.next; mp != &vmx->mem; )
		mp = vmmemremove(mp);
	vmx->mem.prev = &vmx->mem;
	vmx->mem.next = &vmx->mem;
	vmx->onentry |= FLUSH;
	return 0;
}


static void
vmmemupdate(Vmx *vmx, VmMem *mp, uvlong end)
{
	VmMem *p, *q;
	
	for(p = vmx->mem.prev; p != &vmx->mem; p = p->prev)
		if(p->addr <= end || end == 0)
			break;
	if(p == &vmx->mem || p->addr < mp->addr){
		q = smalloc(sizeof(VmMem));
		*q = *p;
		if(p->seg != nil){
			incref(q->seg);
			kstrdup(&q->name, p->name);
		}
		vmmeminsert(p->next, q);
	}else
		q = p;
	if(q->seg != nil)
		q->off += end - q->addr;
	q->addr = end;
	for(p = vmx->mem.next; p != &vmx->mem; p = p->next)
		if(p->addr >= mp->addr)
			break;
	vmmeminsert(p, mp);
	while(p != q)
		p = vmmemremove(p);
	for(p = vmx->mem.next; p != &vmx->mem; )
		if(p->seg == p->prev->seg && (p->seg == nil || p->addr - p->prev->addr == p->off - p->prev->off))
			p = vmmemremove(p);
		else
			p = p->next;
}

extern Segment* (*_globalsegattach)(char*);

static int
cmdsetmeminfo(VmCmd *cmd, va_list va)
{
	char *p0, *p, *q, *r;
	int j;
	char *f[10];
	VmMem *mp;
	int rc;
	uvlong end;
	
	p0 = va_arg(va, char *);
	p = p0;
	mp = nil;
	for(;;){
		q = strchr(p, '\n');
		if(q == 0)
			break;
		*q = 0;
		if(mp == nil){
			mp = malloc(sizeof(VmMem));
			if(mp == nil)
				error(Enomem);
		}
		memset(mp, 0, sizeof(VmMem));
		if(waserror()){
			putseg(mp->seg);
			free(mp->name);
			free(mp);
			nexterror();
		}
		rc = tokenize(p, f, nelem(f));
		p = q + 1;
		if(rc == 0){
			poperror();
			continue;
		}
		if(rc != 4 && rc != 6)
			error("number of fields wrong");
		for(q = f[0]; *q != 0; q++)
			switch(*q){
			case 'r':
				if((mp->attr & 1) != 0)
					goto tinval;
				mp->attr |= 1;
				break;
			case 'w':
				if((mp->attr & 2) != 0)
					goto tinval;
				mp->attr |= 2;
				break;
			case 'x':
				if((mp->attr & 4) != 0)
					goto tinval;
				mp->attr |= 0x404;
				break;
			case '-':
				break;
			default:
			tinval:
				error("invalid access field");
			}
		for(j = 0; j < 8; j++)
			if(strncmp(mtype[j], f[1], 2) == 0){
				mp->attr |= j << 3;
				break;
			}
		if(j == 8 || strlen(f[1]) > 3)
			error("invalid memory type");
		if(f[1][2] == '!')
			mp->attr |= 0x40;
		else if(f[1][2] != 0)
			error("invalid memory type");
		mp->addr = strtoull(f[2], &r, 0);
		if(*r != 0 || !vmokpage(mp->addr))
			error("invalid low guest physical address");
		end = strtoull(f[3], &r, 0);
		if(*r != 0 || !vmokpage(end) || end <= mp->addr)
			error("invalid high guest physical address");
		if((mp->attr & 7) != 0){
			if(rc != 6)
				error("number of fields wrong");
			mp->seg = _globalsegattach(f[4]);
			if(mp->seg == nil)
				error("no such segment");
			if(mp->seg->base + mp->off + (end - mp->addr) > mp->seg->top)
				error("out of bounds");
			kstrdup(&mp->name, f[4]);
			mp->off = strtoull(f[5], &r, 0);
			if(*r != 0 || !vmokpage(mp->off))
				error("invalid offset");
		}
		poperror();
		epttranslate(cmd->vmx, mp, end);
		vmmemupdate(cmd->vmx, mp, end);
		mp = nil;
	}
	free(mp);
	return p - p0;
}

static void
vmxreset(void)
{
	int i;

	for(i = 0; i < nvmopstab; i++)
		if(vmopstab[i]->probe())
			break;
	if(i == nvmopstab)
		return;
	vmops = vmopstab[i];
	for(i = 0; i < conf.nmach; i++){
		MACHP(i)->vmx = mallocalign(sizeof(VmxMach), 4096, 0, 0);
		if(vmxmachp(i) == nil)
			error(Enomem);
	}
}

static void
vmxstart(Vmx *vmx)
{
	int s;

	qlock(vmxmach);
	if(waserror()){
		qunlock(vmxmach);
		nexterror();
	}
	if(vmxmach->vms == 0)
		vmops->on();
	vmxmach->vms++;
	qunlock(vmxmach);
	poperror();

	memset(&vmx->ureg, 0, sizeof(vmx->ureg));
	vmx->ureg.flags = 2;
	vmx->onentry = FLUSH;

	s = splhi();
#ifdef KFPSTATE
	fpukexit(nil);
#endif
	fpinit();
	fpsave(&vmx->fp);
	vmx->xcr0 = m->xcr0 & 1;	/* x87 only */
	splx(s);

	vmops->init(vmx);
}

static void
cmdrelease(VmCmd *p, int f)
{
	lock(p);
	p->flags |= CMDFDONE | f;
	wakeup(p);
	unlock(p);
}

static void
killcmds(Vmx *vmx, VmCmd *notme)
{
	VmCmd *p, *pn;
	
	for(p = vmx->postponed; p != nil; p = pn){
		pn = p->next;
		p->next = nil;
		if(p == notme)
			continue;
		kstrcpy(p->errstr, Equit, ERRMAX);
		cmdrelease(p, CMDFFAIL);
	}
	vmx->postponed = nil;
	ilock(&vmx->cmdlock);
	for(p = vmx->firstcmd; p != nil; p = pn){
		pn = p->next;
		p->next = nil;
		if(p == notme)
			continue;
		kstrcpy(p->errstr, Equit, ERRMAX);
		cmdrelease(p, CMDFFAIL);
	}
	vmx->firstcmd = nil;
	vmx->lastcmd = &vmx->firstcmd;
	iunlock(&vmx->cmdlock);
}

static int
cmdquit(VmCmd *p, va_list va)
{
	Vmx *vmx;
	int n;
	
	vmx = p->vmx;
	vmx->state = VMXENDING;
	killcmds(vmx, p);

	cmdclearmeminfo(p, va);
	
	up->vmx = nil;
	vmxprocrestore(up);
	vmops->fini(vmx);
	
	qlock(vmxmach);
	if(--vmxmach->vms == 0)
		vmops->off();
	qunlock(vmxmach);
	
	wlock(&vmxtablock);
	if(moribund == vmx)
		moribund = nil;
	vmxtab[vmx->index] = nil;
	wunlock(&vmxtablock);
	qunlock(&vmx->run);

	/* let the readers of wait notice */
	for(;;){
		wlock(&vmxtablock);
		n = vmx->nwait.ref;
		wunlock(&vmxtablock);
		if(n == 0)
			break;
		wakeup(&vmx->waitwait);
		tsleep(&up->sleep, return0, nil, 10);
	}
	free(vmx->hw);
	free(vmx);

	cmdrelease(p, 0);
	pexit(Equit, 1);
}

static uvlong
getreg(Vmx *vmx, GuestReg *r)
{
	if(r->offset >= 0)
		return vmops->getreg(vmx, r->offset);
	return *(uintptr*)((uchar*)vmx + ~r->offset);
}

static void
setreg(Vmx *vmx, GuestReg *r, uvlong val)
{
	if(r->write != nil)
		r->write(vmx, val);
	else if(r->offset < 0)
		*(uintptr*)((uchar*)vmx + ~r->offset) = val;
	else if(r->offset < Rinstrerr)
		vmops->setreg(vmx, r->offset, val);
}

static int
cmdgetregs(VmCmd *cmd, va_list va)
{
	char *p0, *e;
	GuestReg *r;
	int s;
	char *p;

	p0 = va_arg(va, char *);
	e = va_arg(va, char *);
	p = p0;
	for(r = guestregs; r < guestregs + nelem(guestregs); r++){
		s = r->size;
		if(s == 0)
			s = sizeof(uintptr);
		p = seprint(p, e, "%s %#.*llux\n", r->name, s * 2, getreg(cmd->vmx, r));
	}
	return p - p0;
}

static int
setregs(Vmx *vmx, char *p0, char rs, char *fs)
{
	char *p, *q;
	char *f[10];
	GuestReg *r;
	int rc;

	p = p0;
	for(;;){
		q = strchr(p, rs);
		if(q == 0)
			break;
		*q = 0;
		rc = getfields(p, f, nelem(f), 1, fs);
		p = q + 1;
		if(rc == 0)
			continue;
		if(rc != 2)
			error("wrong number of fields");

		for(r = guestregs; r < guestregs + nelem(guestregs); r++)
			if(strcmp(r->name, f[0]) == 0)
				break;
		if(r == guestregs + nelem(guestregs))
			error("unknown register");
		setreg(vmx, r, parseval(f[1]));
	}
	return p - p0;
}

/*
 * regsraw: n registers starting with number i, as 64-bit values
 */
static int
cmdrawregs(VmCmd *cmd, va_list va)
{
	uvlong *v;
	int i, n, wr;

	v = va_arg(va, uvlong *);
	i = va_arg(va, int);
	n = va_arg(va, int);
	wr = va_arg(va, int);
	for(; n > 0; n--, i++, v++)
		if(wr)
			setreg(cmd->vmx, &guestregs[i], *v);
		else
			*v = getreg(cmd->vmx, &guestregs[i]);
	return 0;
}

static int
cmdsetregs(VmCmd *cmd, va_list va)
{
	return setregs(cmd->vmx, va_arg(va, char *), '\n', " \t");
}

static int
cmdgetfpregs(VmCmd *cmd, va_list va)
{
	uchar *p;
	
	p = va_arg(va, uchar *);
	memmove(p, &cmd->vmx->fp, sizeof(FPsave));
	return sizeof(FPsave);
}

static int
cmdsetfpregs(VmCmd *cmd, va_list va)
{
	uchar *p;
	ulong n;
	vlong off;
	
	p = va_arg(va, uchar *);
	n = va_arg(va, ulong);
	off = va_arg(va, vlong);
	if(off < 0 || off >= sizeof(FPsave))
		n = 0;
	else if(off + n > sizeof(FPsave))
		n = sizeof(FPsave) - off;
	memmove((uchar*)&cmd->vmx->fp + off, p, n);
	return n;
}

static void
start(Vmx *vmx)
{
	ilock(&vmx->ureglock);
	if(vmx->state != VMXREADY){
		iunlock(&vmx->ureglock);
		error("VM not ready");
	}
	vmx->state = VMXRUNNING;
	iunlock(&vmx->ureglock);
	wakeup(&vmx->waitwait);
}

static int
cmdgo(VmCmd *cmd, va_list va)
{
	int step;
	char *r;
	Vmx *vmx;

	vmx = cmd->vmx;
	if(vmx->state != VMXREADY)
		error("VM not ready");
	step = va_arg(va, int);
	r = va_arg(va, char *);
	if(r != nil)
		setregs(vmx, r, ';', "=");
	if(step)
		vmx->onentry |= STEP;
	start(vmx);
	return 0;
}

static int
cmdstop(VmCmd *cmd, va_list)
{
	Vmx *vmx;
	
	vmx = cmd->vmx;
	if(vmx->state != VMXREADY && vmx->state != VMXRUNNING)
		error("VM not ready or running");
	vmx->state = VMXREADY;
	return 0;
}

static int
cmdstatus(VmCmd *cmd, va_list va)
{	
	kstrcpy(va_arg(va, char *), cmd->vmx->errstr, ERRMAX);
	return cmd->vmx->state;
}

static char *exitreasons[] = {
	[0] "exc",
	[1] "extirq",
	[2] "triplef",
	[3] "initsig",
	[4] "sipi",
	[5] "smiio",
	[6] "smiother",
	[7] "irqwin",
	[8] "nmiwin",
	[9] "taskswitch",
	[10] ".cpuid",
	[11] ".getsec",
	[12] ".hlt",
	[13] ".invd",
	[14] ".invlpg",
	[15] ".rdpmc",
	[16] ".rdtsc",
	[17] ".rsm",
	[18] ".vmcall",
	[19] ".vmclear",
	[20] ".vmlaunch",
	[21] ".vmptrld",
	[22] ".vmptrst",
	[23] ".vmread",
	[24] ".vmresume",
	[25] ".vmwrite",
	[26] ".vmxoff",
	[27] ".vmxon",
	[28] "movcr",
	[29] ".movdr",
	[30] "io",
	[31] ".rdmsr",
	[32] ".wrmsr",
	[33] "entrystate",
	[34] "entrymsr",
	[36] ".mwait",
	[37] "monitortrap",
	[39] ".monitor",
	[40] ".pause",
	[41] "mcheck",
	[43] "tpr",
	[44] "apicacc",
	[45] "eoi",
	[46] "gdtr_idtr",
	[47] "ldtr_tr",
	[48] "eptfault",
	[49] "eptinval",
	[50] ".invept",
	[51] ".rdtscp",
	[52] "preempt",
	[53] ".invvpid",
	[54] ".wbinvd",
	[55] ".xsetbv",
	[56] "apicwrite",
	[57] ".rdrand",
	[58] ".invpcid",
	[59] ".vmfunc",
	[60] ".encls",
	[61] ".rdseed",
	[62] "pmlfull",
	[63] ".xsaves",
	[64] ".xrstors",
	
};

static char *except[] = {
	[0] "#de",
	[1] "#db",
	[3] "#bp",
	[4] "#of",
	[5] "#br",
	[6] "#ud",
	[7] "#nm",
	[8] "#df",
	[10] "#ts",
	[11] "#np",
	[12] "#ss",
	[13] "#gp",
	[14] "#pf",
	[16] "#mf",
	[17] "#ac",
	[18] "#mc",
	[19] "#xm",
	[20] "#ve",
};

/* what there is to tell a reader of wait, if anything */
static int
waitmsg(Vmx *vmx, char *p, char *e)
{
	char *p0;
	VmExit x;
	u16int rno;

	p0 = p;
	if((vmx->got & GOTIRQACK) != 0){
		p = seprint(p, e, "*ack %d\n", vmx->irqack.info & 0xff);
		vmx->got &= ~GOTIRQACK;
		return p - p0;
	}
	if((vmx->got & GOTEXIT) == 0)
		return 0;
	vmx->got &= ~GOTEXIT;
	memset(&x, 0, sizeof(x));
	vmops->exit(vmx, &x);
	rno = x.reason;
	if((x.reason & 1<<31) != 0)
		p = seprint(p, e, "!");
	if(rno == 0 && (x.intr & 1<<31) != 0){
		if((x.intr & 0xff) >= nelem(except) || except[x.intr & 0xff] == nil)
			p = seprint(p, e, "#%d ", x.intr & 0xff);
		else
			p = seprint(p, e, "%s ", except[x.intr & 0xff]);
	}else if(rno >= nelem(exitreasons) || exitreasons[rno] == nil)
		p = seprint(p, e, "?%d ", rno);
	else
		p = seprint(p, e, "%s ", exitreasons[rno]);
	p = seprint(p, e, "%#ullx pc %#ullx sp %#ullx ilen %#ullx iinfo %#ullx",
		x.qual, (uvlong)vmx->ureg.pc, (uvlong)vmx->ureg.sp,
		(uvlong)x.ilen, (uvlong)x.iinfo);
	if((x.intr & 1<<11) != 0)
		p = seprint(p, e, " excode %#ullx", (uvlong)x.code);
	if(rno == 48 && (x.qual & 0x80) != 0)
		p = seprint(p, e, " va %#ullx", x.va);
	if(rno == 48 || rno == 49)
		p = seprint(p, e, " pa %#ullx", x.pa);
	if(rno == 30)
		p = seprint(p, e, " ax %#ullx", (uvlong)vmx->ureg.ax);
	p = seprint(p, e, "\n");
	return p - p0;
}

static void
eventparse(char *p, VmIntr *vi)
{
	char *q, *r;
	int i;
	
	memset(vi, 0, sizeof(VmIntr));
	q = nil;
	kstrdup(&q, p);
	if(waserror()){
		free(q);
		memset(vi, 0, sizeof(VmIntr));
		nexterror();
	}
	vi->info = 1<<31;
	r = strchr(q, ',');
	if(r != nil)
		*r++ = 0;
	for(i = 0; i < nelem(except); i++)
		if(except[i] != nil && strcmp(except[i], q) == 0)
			break;
	if(*q == '#'){
		q++;
		vi->info |= 3 << 8;
	}
	if(i == nelem(except)){
		i = strtoul(q, &q, 10);
		if(*q != 0 || i > 255)
			error(Ebadctl);
	}
	vi->info |= i;
	if((vi->info & 0x7ff) == 3 || (vi->info & 0x7ff) == 4)
		vi->info += 3 << 8;
	if(r == nil)
		goto out;
	if(*r != ','){
		vi->code = strtoul(r, &r, 0);
		vi->info |= 1<<11;
	}else
		r++;
	if(*r == ',')
		vi->ilen = strtoul(r + 1, &r, 0);
	if(*r != 0)
		error(Ebadctl);
out:
	poperror();
	free(q);
}

static int
cmdexcept(VmCmd *cp, va_list va)
{
	Vmx *vmx;
	
	vmx = cp->vmx;
	if(cp->scratched)
		error(Eintr);
	if((vmx->onentry & POSTEX) != 0){
		cp->flags |= CMDFPOSTP;
		return 0;
	}
	eventparse(va_arg(va, char *), &vmx->exc);
	vmx->onentry |= POSTEX;
	return 0;
}

static void
postirq(Vmx *vmx, char *p)
{
	VmIntr vi;

	if(p != nil)
		eventparse(p, &vi);
	ilock(&vmx->ureglock);
	if(p != nil)
		vmx->irq = vi;
	vmx->postirq = p != nil;
	iunlock(&vmx->ureglock);
}

static int
cmdextrap(VmCmd *cmd, va_list va)
{
	char *p, *q;
	u32int v;
	
	p = va_arg(va, char *);
	v = strtoul(p, &q, 0);
	if(q == p || *q != 0)
		error(Ebadarg);
	vmops->extrap(cmd->vmx, v);
	return 0;
}

static int
gotcmd(void *vmxp)
{
	Vmx *vmx = vmxp;
	return vmx->firstcmd != nil && (!vmx->waiting || vmx->quit);
}

static void
markcmddone(VmCmd *p, VmCmd ***pp)
{
	if((p->flags & (CMDFFAIL|CMDFPOSTP)) == CMDFPOSTP){
		**pp = p;
		*pp = &p->next;
	}else{
		p->flags = p->flags & ~CMDFPOSTP;
		cmdrelease(p, 0);
	}
}

static VmCmd **
markppcmddone(VmCmd **pp)
{
	VmCmd *p;
	
	p = *pp;
	if((p->flags & (CMDFFAIL|CMDFPOSTP)) == CMDFPOSTP)
		return &p->next;
	*pp = p->next;
	p->next = nil;
	p->flags = p->flags & ~CMDFPOSTP;
	cmdrelease(p, 0);
	return pp;
}


static void
runcmd(Vmx *vmx)
{
	VmCmd *p, **pp;
	
	for(pp = &vmx->postponed; p = *pp, p != nil; ){
		if(waserror()){
			kstrcpy(p->errstr, up->errstr, ERRMAX);
			p->flags |= CMDFFAIL;
			pp = markppcmddone(pp);
			continue;
		}
		p->flags &= ~CMDFPOSTP;
		p->retval = p->cmd(p, p->va);
		poperror();
		pp = markppcmddone(pp);
	}
	for(;;){
		ilock(&vmx->cmdlock);
		p = vmx->firstcmd;
		if(p == nil){
			iunlock(&vmx->cmdlock);
			break;
		}
		vmx->firstcmd = p->next;
		if(vmx->lastcmd == &p->next)
			vmx->lastcmd = &vmx->firstcmd;
		iunlock(&vmx->cmdlock);
		p->next = nil;
		if(waserror()){
			kstrcpy(p->errstr, up->errstr, ERRMAX);
			p->flags |= CMDFFAIL;
			markcmddone(p, &pp);
			continue;
		}
		/* a quit stands: a killed process may close ctl with notes pending */
		if(p->scratched && p->cmd != cmdquit)
			error(Eintr);
		p->retval = p->cmd(p, p->va);
		poperror();
		markcmddone(p, &pp);
	}
}

/*
 * The guest exited while the event given to it was on its way: give it
 * again at the next entry.  Its own events come again by themselves,
 * with the instruction that caused them.
 */
static void
againevent(Vmx *vmx, VmIntr *ev, uintptr pc)
{
	u32int info;

	info = vmops->getreg(vmx, Ridtvecinfo);
	if((info & 1<<31) == 0 || (info & 0xff) != (ev->info & 0xff))
		return;
	if(ev != &vmx->exc)
		vmx->exc = *ev;
	vmx->ureg.pc = pc;
	vmx->onentry |= POSTEX;
}

/*
 * run the guest until it exits
 */
static void
vmxenter(Vmx *vmx)
{
	int rc, x, window;
	uintptr pc;
	VmIntr *ev;

	ev = nil;
	window = 0;
	if((vmx->onentry & POSTEX) != 0)
		ev = &vmx->exc;
	if(vmx->postirq && (vmx->onentry & STEP) == 0){
		if(ev == nil && (vmx->ureg.flags & 1<<9) != 0 && vmops->canintr(vmx)){
			ilock(&vmx->ureglock);
			if(vmx->postirq){
				vmx->postirq = 0;
				vmx->got |= GOTIRQACK;
				vmx->irqack = vmx->irq;
			}
			iunlock(&vmx->ureglock);
			if((vmx->got & GOTIRQACK) != 0)
				ev = &vmx->irqack;
		}else
			window = 1;
	}
	pc = vmx->ureg.pc;
	vmops->prep(vmx, ev, window);
	vmx->onentry &= ~(POSTEX|FLUSH);
	vmx->got &= ~GOTEXIT;

	x = splhi();
	if((vmx->dr[7] & ~0xd400) != 0)
		putdr01236(vmx->dr);
	fpuprocsave(up);
#ifdef KFPSTATE
	fpukexit(nil);
#endif
	fprestore(&vmx->fp);
	if(vmx->xcr0 != m->xcr0)
		putxcr0(vmx->xcr0);
	rc = vmops->run(vmx);
	if(vmx->xcr0 != m->xcr0)
		putxcr0(m->xcr0);
	fpsave(&vmx->fp);
	splx(x);
	if(rc < 0)
		error("vm entry failed");
	x = vmops->hostexit(vmx);
	if(ev != nil && (vmx->onentry & POSTEX) == 0)
		againevent(vmx, ev, pc);
	if(x)
		return;
	coherence();	/* ureg before state, for rawuregs */
	vmx->state = VMXREADY;
	vmx->got |= GOTEXIT;
	vmx->onentry &= ~STEP;
}

/*
 * kvmx sets the VM up, takes it down, and does the commands that come
 * while nobody reads wait.
 */
static void
vmxproc(void *vmxp)
{
	Vmx *vmx;

	vmx = vmxp;
	procwired(up, vmx->machno);
	sched();
	qlock(&vmx->run);
	if(!waserror()){
		vmxstart(vmx);
		vmx->state = VMXREADY;
		poperror();
	}else{
		kstrcpy(vmx->errstr, up->errstr, ERRMAX);
		vmx->state = VMXDEAD;
	}
	qunlock(&vmx->run);
	while(waserror())
		;
	for(;;){
		up->psstate = "Idle";
		sleep(&vmx->cmdwait, gotcmd, vmx);
		up->psstate = nil;
		qlock(&vmx->run);
		runcmd(vmx);
		qunlock(&vmx->run);
	}
}

static Vmx *vmxlook(vlong);

static int
waitwork(void *vmxp)
{
	Vmx *vmx = vmxp;
	return vmx->firstcmd != nil || vmx->state == VMXRUNNING || vmx->quit;
}

static void
setwaiting(Vmx *vmx, int on)
{
	int work;

	ilock(&vmx->cmdlock);
	vmx->waiting = on;
	work = vmx->firstcmd != nil;
	iunlock(&vmx->cmdlock);
	if(!on && work)
		wakeup(&vmx->cmdwait);
}

/*
 * A read of wait runs the guest, in the process that reads, until there is
 * something to tell: an exit costs no context switch then.  That ties
 * the process to the VM's cpu, as VT-x's VMCS is.
 */
static int
vmxwait(vlong slot, char *buf, char *e)
{
	Vmx *vmx;
	int n;

	rlock(&vmxtablock);
	vmx = vmxlook(slot);
	if(vmx == nil){
		runlock(&vmxtablock);
		error(Enonexist);
	}
	incref(&vmx->nwait);
	runlock(&vmxtablock);
	if(waserror()){
		rlock(&vmxtablock);
		decref(&vmx->nwait);
		runlock(&vmxtablock);
		nexterror();
	}
	eqlock(&vmx->run);
	if(waserror()){
		up->vmx = nil;
		setwaiting(vmx, 0);
		qunlock(&vmx->run);
		nexterror();
	}
	if(!up->wired || up->affinity != vmx->machno)
		procwired(up, vmx->machno);
	while(m->machno != vmx->machno)
		sched();
	if(vmx->state == VMXENDING)
		error(Equit);
	setwaiting(vmx, 1);
	up->vmx = vmx;
	vmxprocrestore(up);
	for(;;){
		if(vmx->quit)
			error(Equit);
		runcmd(vmx);
		n = waitmsg(vmx, buf, e);
		if(n != 0)
			break;
		if(vmx->state == VMXDEAD)
			error(vmx->errstr);
		if(up->notepending){
			up->notepending = 0;
			interrupted();
		}
		if(vmx->state != VMXRUNNING){
			sleep(&vmx->waitwait, waitwork, vmx);
			continue;
		}
		if(waserror()){
			kstrcpy(vmx->errstr, up->errstr, ERRMAX);
			vmx->state = VMXDEAD;
			nexterror();
		}
		vmxenter(vmx);
		poperror();
	}
	up->vmx = nil;
	setwaiting(vmx, 0);
	qunlock(&vmx->run);
	poperror();
	rlock(&vmxtablock);
	decref(&vmx->nwait);
	runlock(&vmxtablock);
	poperror();
	return n;
}

enum {
	/* Qdir */
	Qclone = 1,
};

enum {
	Qdir,
	Qctl,
	Qregs,
	Qstatus,
	Qmap,
	Qwait,
	Qfpregs,
	Qregsraw,
};

static Dirtab vmxdir[] = {
	"ctl",		{ Qctl, 0, 0 },		0,		0660,
	"regs",		{ Qregs, 0, 0 },	0,		0660,
	"status",	{ Qstatus, 0, 0 },	0,		0440,
	"map",		{ Qmap, 0, 0 },		0,		0660,
	"wait",		{ Qwait, 0, 0 },	0,		0440,
	"fpregs",	{ Qfpregs, 0, 0 },	0,		0660,
	"regsraw",	{ Qregsraw, 0, 0 },	nelem(guestregs)*8,	0660,
};

enum {
	CMquit,
	CMgo,
	CMstop,
	CMstep,
	CMexc,
	CMirq,
	CMextrap,
};

static Cmdtab vmxctlmsg[] = {
	CMquit,		"quit",		1,
	CMgo,		"go",		0,
	CMstop,		"stop",		1,
	CMstep,		"step",		0,
	CMexc,		"exc",		2,
	CMirq,		"irq",		0,
	CMextrap,	"extrap",	2,
};

enum { AUXSIZE = 4096 };

static Vmx *
vmxlook(vlong n)
{
	if(n < 0)
		return nil;
	if(n >= nvmxtab)
		return nil;
	return vmxtab[n];
}
#define QIDPATH(q,e) ((q) + 1 << 8 | (e)) 
#define SLOT(q) ((vlong)((q).path >> 8) - 1)
#define FILE(q) ((int)(q).path & 0xff)
static Vmx *
vmxent(Qid q)
{
	Vmx *vmx;

	rlock(&vmxtablock);
	if(waserror()){
		runlock(&vmxtablock);
		nexterror();
	}
	vmx = vmxlook(SLOT(q));
	runlock(&vmxtablock);
	poperror();
	return vmx;
}

static int
iscmddone(void *cp)
{
	return (((VmCmd*)cp)->flags & CMDFDONE) != 0;
}

static int
vmxcmd(Vmx *vmx, int (*f)(VmCmd *, va_list), ...)
{
	VmCmd cmd;
	int waiting;

	if(vmx->state == VMXENDING)
	ending:
		error(Equit);
	memset(&cmd, 0, sizeof(VmCmd));
	cmd.vmx = vmx;
	cmd.errstr = up->errstr;
	cmd.cmd = f;
	va_start(cmd.va, f);
	 
	ilock(&vmx->cmdlock);
	if(vmx->state == VMXENDING){
		iunlock(&vmx->cmdlock);
		goto ending;
	}
	*vmx->lastcmd = &cmd;
	vmx->lastcmd = &cmd.next;
	if(f == cmdquit)
		vmx->quit = 1;
	waiting = vmx->waiting;
	iunlock(&vmx->cmdlock);
	
	while(waserror())
		cmd.scratched = 1;
	if(waiting)
		wakeup(&vmx->waitwait);
	if(!waiting || f == cmdquit)
		wakeup(&vmx->cmdwait);
	do
		sleep(&cmd, iscmddone, &cmd);
	while(!iscmddone(&cmd));
	poperror();
	lock(&cmd);
	unlock(&cmd);
	if((cmd.flags & CMDFFAIL) != 0)
		error(up->errstr);
	return cmd.retval;
}

static Vmx *
vmxnew(void)
{
	Vmx *vmx;
	Vmx **newtab;
	int i, mi, n[MAXMACH];
	
	vmx = mallocalign(sizeof(Vmx), 4096, 0, 0);
	if(vmx == nil)
		error(Enomem);
	memset(vmx, 0, sizeof(Vmx));
	if(waserror()){
		free(vmx->hw);
		free(vmx);
		nexterror();
	}
	vmx->hw = mallocalign(vmops->size, 4096, 0, 0);
	if(vmx->hw == nil)
		error(Enomem);
	vmx->state = VMXINIT;
	vmx->lastcmd = &vmx->firstcmd;
	vmx->mem.next = &vmx->mem;
	vmx->mem.prev = &vmx->mem;
	vmx->index = -1;
	
	wlock(&vmxtablock);
	if(waserror()){
		if(vmx->index >= 0)
			vmxtab[vmx->index] = 0;
		wunlock(&vmxtablock);
		nexterror();
	}
	for(i = 0; i < nvmxtab; i++)
		if(vmxtab[i] == nil){
			vmxtab[i] = vmx;
			vmx->index = i;
			break;
		}
	if(i == nvmxtab){
		newtab = realloc(vmxtab, (nvmxtab + 1) * sizeof(Vmx *));
		if(newtab == nil)
			error(Enomem);
		vmxtab = newtab;
		vmxtab[nvmxtab] = vmx;
		vmx->index = nvmxtab++;
	}
	/* the processor with the fewest VMs, counting those yet to start */
	memset(n, 0, sizeof(n));
	for(i = 0; i < nvmxtab; i++)
		if(vmxtab[i] != nil && vmxtab[i] != vmx)
			n[vmxtab[i]->machno]++;
	mi = 0;
	for(i = 1; i < conf.nmach; i++)
		if(n[i] < n[mi])
			mi = i;
	vmx->machno = mi;
	kproc("kvmx", vmxproc, vmx);
	wunlock(&vmxtablock);
	poperror();
	poperror();
	if(vmxcmd(vmx, cmdstatus, up->errstr) == VMXDEAD)
		error(up->errstr);
	return vmx;
}

void
vmxshutdown(void)
{
	int i;
	
	for(i = 0; i < nvmxtab; i++)
		if(vmxtab[i] != nil)
			vmxcmd(vmxtab[i], cmdquit);
}

static Chan *
vmxattach(char *spec)
{
	if(vmops == nil)
		error(Enodev);
	return devattach('X', spec);
}

static int
vmxgen(Chan *c, char *, Dirtab *, int, int s, Dir *dp)
{
	Dirtab *tab;
	int path;

	if(s == DEVDOTDOT){
		devdir(c, (Qid){Qdir, 0, QTDIR}, "#X", 0, eve, 0555, dp);
		return 1;
	}
	if(c->qid.path == Qdir){
		if(s-- == 0)
			goto clone;
		if(s >= nvmxtab)
			return -1;
		if(vmxlook(s) == nil)
			return 0;
		sprint(up->genbuf, "%d", s);
		devdir(c, (Qid){QIDPATH(s, Qdir), 0, QTDIR}, up->genbuf, 0, eve, DMDIR|0555, dp);
		return 1;
	}
	if(c->qid.path == Qclone){
	clone:
		strcpy(up->genbuf, "clone");
		devdir(c, (Qid){Qclone, 0, QTFILE}, up->genbuf, 0, eve, 0444, dp);
		return 1;
	}
	if(s >= nelem(vmxdir))
		return -1;
	tab = &vmxdir[s];
	path = QIDPATH(SLOT(c->qid), 0);
	devdir(c, (Qid){tab->qid.path|path, tab->qid.vers, tab->qid.type}, tab->name, tab->length, eve, tab->perm, dp);
	return 1;
}

static Walkqid*
vmxwalk(Chan *c, Chan *nc, char **name, int nname)
{
	Walkqid *rc;

	rlock(&vmxtablock);
	if(waserror()){
		runlock(&vmxtablock);
		nexterror();
	}
	rc = devwalk(c, nc, name, nname, nil, 0, vmxgen);
	runlock(&vmxtablock);
	poperror();
	return rc;
}

static int
vmxstat(Chan *c, uchar *dp, int n)
{
	int rc;
	
	rlock(&vmxtablock);
	if(waserror()){
		runlock(&vmxtablock);
		nexterror();
	}
	rc = devstat(c, dp, n, nil, 0, vmxgen);
	runlock(&vmxtablock);
	poperror();
	return rc;
}

static Chan*
vmxopen(Chan* c, int omode)
{
	Chan *ch;
	Vmx *vmx;

	if(c->qid.path == Qclone){
		if(!iseve())
			error(Eperm);
		vmx = vmxnew();
		c->qid.path = QIDPATH(vmx->index, Qctl);
	}
	rlock(&vmxtablock);
	if(waserror()){
		runlock(&vmxtablock);
		nexterror();
	}
	vmx = vmxlook(SLOT(c->qid));
	if(SLOT(c->qid) >= 0 && vmx == nil)
		error(Enonexist);
	if(FILE(c->qid) != Qdir && !iseve())
		error(Eperm);
	ch = devopen(c, omode, nil, 0, vmxgen);
	runlock(&vmxtablock);
	poperror();
	ch->aux = smalloc(AUXSIZE);
	if(SLOT(ch->qid) >= 0 && FILE(ch->qid) == Qmap){
		if((omode & OTRUNC) != 0)
			vmxcmd(vmx, cmdclearmeminfo);
	}
	return ch;
}

static void
vmxclunk(Chan *ch)
{
	free(ch->aux);
	ch->aux = nil;
}

/*
 * remove of ctl, or close with ORCLOSE (vmx(1) opens clone that way, so
 * this runs when its process exits, however it dies): end the VM now.
 * It used to be only marked moribund and quit when the next VM went
 * away, so the last VM kept its slot, memory and cpu, and went on
 * running guest code with nobody to serve its exits.
 */
static void
vmxremove(Chan *ch)
{
	Vmx *vmx, *old;

	vmxclunk(ch);
	if(SLOT(ch->qid) == -1 || FILE(ch->qid) != Qctl)
		error(Eperm);
	wlock(&vmxtablock);
	vmx = vmxlook(SLOT(ch->qid));
	if(vmx == nil){
		wunlock(&vmxtablock);
		error(Enonexist);
	}
	old = moribund;
	moribund = nil;
	wunlock(&vmxtablock);
	if(old != nil && old != vmx && !waserror()){
		vmxcmd(old, cmdquit);
		poperror();
	}
	if(!waserror()){
		vmxcmd(vmx, cmdquit);	/* fails if it is ending already */
		poperror();
	}
}

static void
vmxclose(Chan *ch)
{
	if((ch->flag & CRCLOSE) != 0)
		vmxremove(ch);
	else
		vmxclunk(ch);
}


/*
 * Registers in vmx->ureg while the guest is stopped: no command needed,
 * which saves two context switches for each exit vmx(1) handles.
 * Vmxtablock keeps the VM from going away.
 */
static int
rawuregs(vlong slot, uvlong *v, int i, int n, int wr)
{
	Vmx *vmx;
	int ok;

	if(i + n > NUREG)
		return 0;
	rlock(&vmxtablock);
	vmx = vmxlook(slot);
	if(vmx == nil){
		runlock(&vmxtablock);
		return 0;
	}
	ilock(&vmx->ureglock);
	ok = vmx->state == VMXREADY;
	if(ok)
		for(; n > 0; n--, i++, v++)
			if(wr)
				setreg(vmx, &guestregs[i], *v);
			else
				*v = getreg(vmx, &guestregs[i]);
	iunlock(&vmx->ureglock);
	runlock(&vmxtablock);
	return ok;
}

static long
regsraw(vlong slot, Vmx *vmx, void *a, long n, vlong off, int wr)
{
	uvlong v[nelem(guestregs)];

	if(n < 0 || off < 0 || (n & 7) != 0 || (off & 7) != 0)
		error(Ebadarg);
	if(off >= sizeof(v))
		return 0;
	if(n > sizeof(v) - off)
		n = sizeof(v) - off;
	if(n == 0)
		return 0;
	if(wr)
		memmove(v, a, n);
	if(!rawuregs(slot, v, off/8, n/8, wr))
		vmxcmd(vmx, cmdrawregs, v, (int)(off/8), (int)(n/8), wr);
	if(!wr)
		memmove(a, v, n);
	return n;
}

static long
vmxread(Chan* c, void* a, long n, vlong off)
{
	int rc;
	Vmx *vmx;

	if(SLOT(c->qid) == -1){
		switch((int)c->qid.path){
		case Qdir:
		dirread:
			rlock(&vmxtablock);
			if(waserror()){
				runlock(&vmxtablock);
				nexterror();
			}
			rc = devdirread(c, a, n, nil, 0, vmxgen);
			runlock(&vmxtablock);
			poperror();
			return rc;
		default:
			error(Egreg);
		}
	}
	vmx = vmxent(c->qid);
	if(vmx == nil)
		error(Enonexist);
	switch(FILE(c->qid)){
	case Qdir:
		goto dirread;
	case Qctl:
		{
			char buf[20];
			
			sprint(buf, "%d", vmx->index);
			return readstr(off, a, n, buf);
		}
	case Qregs:
		if(off == 0)
			vmxcmd(vmx, cmdgetregs, c->aux, (char *) c->aux + AUXSIZE);
		return readstr(off, a, n, c->aux);
	case Qregsraw:
		return regsraw(SLOT(c->qid), vmx, a, n, off, 0);
	case Qmap:
		if(off == 0)
			vmxcmd(vmx, cmdgetmeminfo, c->aux, (char *) c->aux + AUXSIZE);
		return readstr(off, a, n, c->aux);
	case Qstatus:
		{
			char buf[ERRMAX+128];
			char errbuf[ERRMAX];
			int status;
			
			status = vmx->state;
			if(status == VMXDEAD){
				vmxcmd(vmx, cmdstatus, errbuf);
				snprint(buf, sizeof(buf), "%s %#q\n", statenames[status], errbuf);
			}else if(status >= 0 && status < nelem(statenames))
				snprint(buf, sizeof(buf), "%s\n", statenames[status]);
			else
				snprint(buf, sizeof(buf), "%d\n", status);
			return readstr(off, a, n, buf);
		}
	case Qwait:
		{
			char buf[512];
			
			rc = vmxwait(SLOT(c->qid), buf, buf + sizeof(buf));
			if(rc > n)
				rc = n;
			if(rc > 0)
				memmove(a, buf, rc);
			return rc;
		}
	case Qfpregs:
		{
			char buf[sizeof(FPsave)];
			
			vmxcmd(vmx, cmdgetfpregs, buf);
			if(n < 0 || off < 0 || off >= sizeof(buf))
				n = 0;
			else if(off + n > sizeof(buf))
				n = sizeof(buf) - off;
			if(n != 0)
				memmove(a, buf + off, n);
			return n;
		}
	default:
		error(Egreg);
		break;
	}
}

static long
vmxwrite(Chan* c, void* a, long n, vlong off)
{
	Cmdbuf *cb;
	Cmdtab *ct;
	char *s;
	int rc;
	Vmx *vmx;

	if(SLOT(c->qid) == -1){
		switch((int)c->qid.path){
		case Qdir:
			error(Eperm);
		default:
			error(Egreg);
		}
	}
	vmx = vmxent(c->qid);
	if(vmx == nil)
		error(Enonexist);
	switch(FILE(c->qid)){
	case Qdir:
		error(Eperm);
	case Qctl:
		cb = parsecmd(a, n);
		if(waserror()){
			free(cb);
			nexterror();
		}
		ct = lookupcmd(cb, vmxctlmsg, nelem(vmxctlmsg));
		switch(ct->index){
		case CMquit:
			vmxcmd(vmx, cmdquit);
			break;
		case CMgo:
		case CMstep:
			s = nil;
			if(cb->nf == 2)
				kstrdup(&s, cb->f[1]);
			else if(cb->nf != 1)
				error(Ebadarg);
			if(waserror()){
				free(s);
				nexterror();
			}
			if(ct->index == CMgo && s == nil)
				start(vmx);
			else
				vmxcmd(vmx, cmdgo, ct->index == CMstep, s);
			poperror();
			free(s);
			break;
		case CMstop:
			vmxcmd(vmx, cmdstop);
			break;
		case CMexc:
			s = nil;
			kstrdup(&s, cb->f[1]);
			if(waserror()){
				free(s);
				nexterror();
			}
			vmxcmd(vmx, cmdexcept, s);
			poperror();
			free(s);
			break;
		case CMirq:
			s = nil;
			if(cb->nf == 2)
				kstrdup(&s, cb->f[1]);
			if(waserror()){
				free(s);
				nexterror();
			}
			postirq(vmx, s);
			poperror();
			free(s);
			break;
		case CMextrap:
			s = nil;
			kstrdup(&s, cb->f[1]);
			if(waserror()){
				free(s);
				nexterror();
			}
			vmxcmd(vmx, cmdextrap, s);
			poperror();
			free(s);
			break;

		default:
			error(Egreg);
		}
		poperror();
		free(cb);
		break;
	case Qmap:
	case Qregs:
		s = malloc(n+1);
		if(s == nil)
			error(Enomem);
		if(waserror()){
			free(s);
			nexterror();
		}
		memmove(s, a, n);
		s[n] = 0;
		rc = vmxcmd(vmx, FILE(c->qid) == Qregs ? cmdsetregs : cmdsetmeminfo, s);
		poperror();
		free(s);
		return rc;
	case Qregsraw:
		return regsraw(SLOT(c->qid), vmx, a, n, off, 1);
	case Qfpregs:
		{
			char buf[sizeof(FPsave)];
			
			if(n > sizeof(FPsave))
				n = sizeof(FPsave);
			memmove(buf, a, n);
			return vmxcmd(vmx, cmdsetfpregs, buf, n, off);
		}
	default:
		error(Egreg);
		break;
	}
	return n;
}

Dev vmxdevtab = {
	'X',
	"vmx",
	
	vmxreset,
	devinit,
	devshutdown,
	vmxattach,
	vmxwalk,
	vmxstat,
	vmxopen,
	devcreate,
	vmxclose,
	vmxread,
	devbread,
	vmxwrite,
	devbwrite,
	vmxremove,
	devwstat,
};
