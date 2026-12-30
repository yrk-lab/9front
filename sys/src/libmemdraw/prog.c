#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "prog.h"

/*
 * Programs clients bring for 'G' (drawprog(6)): their checks. What
 * passes needs no check when it runs, but for an arg picked by a
 * computed number and where tex and txl read.
 */

struct Opinfo _opinfo[Nopcode] = {
	[Omov]	{ "mov", 1, 0 },
	[Oadd]	{ "add", 2, 0 },
	[Omul]	{ "mul", 2, 0 },
	[Omad]	{ "mad", 3, 0 },
	[Odp3]	{ "dp3", 2, 7 },
	[Odp4]	{ "dp4", 2, 15 },
	[Omin]	{ "min", 2, 0 },
	[Omax]	{ "max", 2, 0 },
	[Ocmp]	{ "cmp", 3, 0 },
	[Oflr]	{ "flr", 1, 0 },
	[Ofrc]	{ "frc", 1, 0 },
	[Orcp]	{ "rcp", 1, 1 },
	[Orsq]	{ "rsq", 1, 1 },
	[Olg2]	{ "lg2", 1, 1 },
	[Oex2]	{ "ex2", 1, 1 },
	[Otex]	{ "tex", 1, 3 },
	[Okil]	{ "kil", 1, 15 },
	[Oddx]	{ "ddx", 1, 0 },
	[Oddy]	{ "ddy", 1, 0 },
	[Otxl]	{ "txl", 1, 7 },
};

/* which parts of each register were written; [Raddr] is one register */
typedef struct Seen Seen;
struct Seen
{
	uchar	*temp;
	uchar	*pass;
	int	pos;
	int	addr;
	int	colour;
};

static char*
operand(Memprog *p, int part, u32int s, int need, Seen *seen)
{
	int f, k, reads, reg;

	f = SFILE(s);
	reg = REG(s);
	if(f >= Nread)
		return "an operand that can't be read";
	if(s & 1<<15)
		return "reserved bits set";
	reads = 0;
	for(k = 0; k < 4; k++)
		if(need & 1<<k)
			reads |= 1<<SORDER(s, k);
	if(s & Orel){
		if(part != 0 || f != Rarg)
			return "only a vertex part's args can be indexed";
		if((seen->addr & 1<<SADDR(s)) == 0)
			return "addr read before it is written";
	}else if(SADDR(s) != 0)
		return "reserved bits set";
	switch(f){
	case Rtemp:
		if((seen->temp[reg] & reads) != reads)
			return "a temp read before it is written";
		break;
	case Rin:
		if(reg >= p->n[part == 0 ? Hfield : Hpass])
			return "no such input";
		if(part == 1 && p->n[Hvert] > 0 && (seen->pass[reg] & reads) != reads)
			return "an input that the vertex part doesn't write";
		if(part == 1)
			p->in[reg] |= reads;
		break;
	case Rarg:
		if(reg >= p->n[Harg])
			return "no such arg";
		break;
	case Rconst:
		if(reg >= p->n[Hconst])
			return "no such constant";
		break;
	}
	return nil;
}

static char*
instr(Memprog *p, int part, u32int *w, Seen *seen)
{
	int op, mask, reg, k;
	char *e;

	op = OP(w[0]);
	mask = DMASK(w[0]);
	reg = REG(w[0]);
	if(op == 0 || op >= Nopcode)
		return "no such instruction";
	if(w[0] & 7<<9)
		return "reserved bits set";
	if(part == 0 && op >= Otex && op != Otxl)
		return "only a pixel part has tex, kil, ddx and ddy";
	if(op == Otxl && p->n[Hpix] == 0)
		return "txl without a pixel part";
	if(op == Otxl && part == 0)
		p->vtex = 1;
	if(op == Oddx || op == Oddy)
		p->block = 1;
	for(k = 0; k < 3; k++){
		if(k < _opinfo[op].nsrc){
			e = operand(p, part, w[1+k], _opinfo[op].reads ? _opinfo[op].reads : mask, seen);
			if(e != nil)
				return e;
		}else if((op == Otex || op == Otxl) && k == 1){
			if(w[1+k] >= p->n[Hsrc])
				return "no such source";
		}else if(w[1+k] != 0)
			return "too many operands";
	}
	if(op == Okil){
		if(w[0] != Okil)
			return "kil has no result";
		return nil;
	}
	if(mask == 0)
		return "a result that is written nowhere";
	switch(DFILE(w[0])){
	case Rtemp:
		seen->temp[reg] |= mask;
		if(reg >= p->ntemp[part])
			p->ntemp[part] = reg+1;
		return nil;
	case Rpos:
		if(part != 0 || reg != 0)
			break;
		seen->pos |= mask;
		return nil;
	case Raddr:
		if(part != 0 || reg != 0)
			break;
		seen->addr |= mask;
		return nil;
	case Rout:
		if(part == 0){
			if(reg >= p->n[Hpass])
				break;
			seen->pass[reg] |= mask;
		}else{
			if(reg != 0)
				break;
			seen->colour |= mask;
		}
		return nil;
	}
	return "no such result";
}

static u32int
word(uchar *a)
{
	return a[0] | a[1]<<8 | a[2]<<16 | (u32int)a[3]<<24;
}

static char*
header(Memprog *p, uchar *a, ulong na)
{
	uvlong need, i;
	u32int w[Phdr];

	if(na < 4*Phdr || word(a) != Pmagic)
		return "not a program";
	for(i=0; i<Phdr; i++)
		w[i] = word(a+4*i);
	for(i=Hvsize; i<Hvert; i++)
		if(w[i] > Maxreg)
			return "a count too large";
	need = Phdr + (uvlong)w[Hfield] + 4*(uvlong)w[Hconst] + Pins*((uvlong)w[Hvert] + w[Hpix]);
	if(need > na/4 || need > 0x1FFFFFFF)
		return "cut short";
	for(i=0; i<Phdr; i++)
		p->n[i] = w[i];
	if(p->n[Hvsize] == 0 || p->n[Hvsize]%4 != 0)
		return "vertex size not a multiple of 4";
	if(p->n[Hsrc] > Maxpsrc)
		return "too many sources";
	if(p->n[Hvert] == 0){
		if(p->n[Hvsize] < 4*4)
			return "a vertex without x, y, z and q";
		if(p->n[Hpix] > 0 && p->n[Hpass] > p->n[Hfield])
			return "more values passed on than fields without a vertex part";
	}
	p->in = mallocz(p->n[Hpass]+1, 1);
	if(p->in == nil)
		return "no memory";
	p->w = malloc(need*sizeof(u32int));
	if(p->w == nil)
		return "no memory";
	for(i=0; i<need; i++)
		p->w[i] = word(a+4*i);
	p->field = p->w + Phdr;
	p->konst = p->field + p->n[Hfield];
	p->ins[0] = p->konst + 4*p->n[Hconst];
	p->ins[1] = p->ins[0] + Pins*p->n[Hvert];
	return nil;
}

static char*
decls(Memprog *p)
{
	int i, off, type, n;

	for(i = 0; i < p->n[Hfield]; i++){
		off = p->field[i] & 0xFFFF;
		type = p->field[i]>>16 & 0xFF;
		n = p->field[i]>>24;
		if(type >= Nftype || n < 1 || n > 4 || type == Fcolour && n != 4)
			return "a field of no known type";
		if(type == Fcolour)
			n = 1;
		if(off%4 != 0 || off + 4*n > p->n[Hvsize])
			return "a field outside the vertex";
	}
	for(i = 0; i < 4*p->n[Hconst]; i++)
		if((p->konst[i]>>23 & 0xFF) == 0xFF)
			return "a constant that is infinite or not a number";
	return nil;
}

static char*
parts(Memprog *p, Seen *seen, int *where)
{
	int part, i;
	char *e;

	for(part = 0; part < 2; part++){
		memset(seen->temp, 0, Maxreg);
		for(i = 0; i < p->n[Hvert+part]; i++){
			*where = (part ? p->n[Hvert] : 0) + i;
			e = instr(p, part, p->ins[part] + Pins*i, seen);
			if(e != nil)
				return e;
		}
	}
	*where = -1;
	if(p->n[Hvert] > 0 && seen->pos != 0xF)
		return "position is not all written";
	if(p->n[Hpix] > 0)
		return seen->colour != 0xF ? "the colour is not all written" : nil;
	if(p->n[Hvert] == 0)
		return "no instructions";
	/* a texture times a colour */
	if(p->n[Hsrc] != 1)
		return "one source without a pixel part";
	if(p->n[Hpass] != 2)
		return "out0 and out1 without a pixel part";
	if((seen->pass[0] & 3) != 3)
		return "u and v are not written";
	if(seen->pass[1] != 0xF)
		return "the colour is not all written";
	return nil;
}

/*
 * The program in the n bytes at a, or nil, with why in err, of ERRMAX
 * bytes, and in where the number of the instruction at fault, counted
 * over both parts, or -1.
 */
Memprog*
allocmemprog(uchar *a, ulong n, char *err, int *where)
{
	Memprog *p;
	Seen seen;
	char *e;

	*where = -1;
	p = mallocz(sizeof *p, 1);
	memset(&seen, 0, sizeof seen);
	seen.temp = malloc(Maxreg);
	seen.pass = mallocz(Maxreg, 1);
	if(p == nil || seen.temp == nil || seen.pass == nil)
		e = "no memory";
	else if((e = header(p, a, n)) == nil && (e = decls(p)) == nil)
		e = parts(p, &seen, where);
	free(seen.temp);
	free(seen.pass);
	if(e == nil){
		p->vsize = p->n[Hvsize];
		p->nsrc = p->n[Hsrc];
		p->narg = 4*p->n[Harg];
		p->nvert = p->n[Hvert];
		p->npix = p->n[Hpix];
		if(p->npix > 0)
			p->npass = p->n[Hpass];
		p->cpu[0] = _progcpu(p, 0);
		p->cpu[1] = _progcpu(p, 1);
		if(p->cpu[0] != nil && p->cpu[1] != nil)
			return p;
		*where = -1;
		e = "no memory";
	}
	if(*where < 0)
		snprint(err, ERRMAX, "bad program: %s", e);
	else if(*where < p->n[Hvert])
		snprint(err, ERRMAX, "bad program: vertex instruction %d: %s", *where, e);
	else
		snprint(err, ERRMAX, "bad program: pixel instruction %d: %s", *where - p->n[Hvert], e);
	freememprog(p);
	return nil;
}

void
freememprog(Memprog *p)
{
	if(p == nil)
		return;
	free(p->w);
	free(p->in);
	free(p->cpu[0]);
	free(p->cpu[1]);
	free(p);
}
