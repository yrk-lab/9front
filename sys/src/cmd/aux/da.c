#include <u.h>
#include <libc.h>
#include <draw.h>
#include <memdraw.h>
#include "/sys/src/libmemdraw/prog.h"

/*
 * da: turns the text of a program into the bytes that 'B' takes
 * (drawprog(6)).
 *	da [file] > out
 * and with -d back into text, from which da makes the same bytes.
 * A client's mkfile runs it and makes the bytes part of the binary, on
 * Plan 9 with aux/data2s. Nothing else reads the text.
 */

enum
{
	Maxtok	= 32,
};

typedef struct Name Name;
struct Name
{
	char	*s;
	int	file;	/* where it is; Nread for a source */
	int	part;	/* the part that knows it, or -1 for both */
	int	reg;
	int	n;	/* registers, 0 unless written with [n] */
	Name	*next;
};

static char *fname = "<stdin>";
static int lineno;
static Name *names;
static int part = -1;
static int ntemp;
static u32int hdr[Phdr];
static u32int *field, *konst, *ins[2];
static int *insline[2];
static char *swiz = "xyzw";

static void
fatal(char *fmt, ...)
{
	va_list arg;
	char buf[256];

	va_start(arg, fmt);
	vseprint(buf, buf+sizeof buf, fmt, arg);
	va_end(arg);
	if(lineno > 0)
		fprint(2, "da: %s:%d: %s\n", fname, lineno, buf);
	else
		fprint(2, "da: %s: %s\n", fname, buf);
	exits("error");
}

static void*
grow(void *p, vlong n)
{
	p = realloc(p, n);
	if(p == nil)
		sysfatal("no memory");
	return p;
}

static void
addword(u32int **a, int n, u32int w)
{
	if((n & (n-1)) == 0)	/* full at every power of two */
		*a = grow(*a, (n ? 2*n : 1)*sizeof(u32int));
	(*a)[n] = w;
}

static int
isname(char *s)
{
	if(*s >= '0' && *s <= '9' || *s == 0)
		return 0;
	for(; *s; s++)
		if(strchr("-+,.[]#", *s) != nil)
			return 0;
	return 1;
}

static Name*
look(char *s)
{
	Name *n;

	for(n = names; n != nil; n = n->next)
		if((n->part < 0 || n->part == part) && strcmp(n->s, s) == 0)
			return n;
	return nil;
}

static int
number(char *s, int lo, int hi)
{
	char *e;
	long v;

	v = strtol(s, &e, 0);
	if(e == s || *e != 0 || v < lo || v > hi)
		fatal("%s: not a number from %d to %d", s, lo, hi);
	return v;
}

static u32int
real(char *s)
{
	union { float f; u32int u; } x;
	char *e;

	x.f = strtod(s, &e);
	if(e == s || *e != 0)
		fatal("%s: not a number", s);
	return x.u;
}

/* outN, inN: the N, or -1 */
static int
numbered(char *s, char *prefix)
{
	int n;

	n = strlen(prefix);
	if(strncmp(s, prefix, n) != 0 || s[n] < '0' || s[n] > '9')
		return -1;
	return number(s+n, 0, Maxreg-1);
}

static Name*
declare(char *s, int file, int in, int reg, int n)
{
	Name *a;

	if(!isname(s))
		fatal("%s: not a name", s);
	if(strcmp(s, "position") == 0 || strcmp(s, "addr") == 0 || strcmp(s, "out") == 0
	|| numbered(s, "out") >= 0 || numbered(s, "in") >= 0)
		fatal("%s: a name with a meaning of its own", s);
	if(look(s) != nil)
		fatal("%s: declared twice", s);
	a = grow(nil, sizeof *a);
	a->s = grow(nil, strlen(s)+1);
	strcpy(a->s, s);
	a->file = file;
	a->part = in;
	a->reg = reg;
	a->n = n;
	a->next = names;
	names = a;
	return a;
}

/* the order in s, "" for straight; the last one named repeats */
static int
order(char *s)
{
	char *p;
	int k, c, o;

	if(*s == 0)
		return Straight;
	if(strlen(s) > 4)
		fatal(".%s: more than four", s);
	o = c = 0;
	for(k = 0; k < 4; k++){
		if(*s != 0){
			if((p = strchr(swiz, *s++)) == nil)
				fatal("not one of x, y, z and w");
			c = p - swiz;
		}
		o |= c<<(2*k);
	}
	return o;
}

static int
mask(char *s)
{
	char *p;
	int m, last;

	if(*s == 0)
		return 0xF;
	m = 0;
	last = -1;
	for(; *s; s++){
		if((p = strchr(swiz, *s)) == nil || p-swiz <= last)
			fatal("a result takes x, y, z and w in that order");
		last = p - swiz;
		m |= 1<<last;
	}
	return m;
}

/*
 * Split -name[index].xyz, in place. Neg, index and parts are nil or ""
 * where there are none.
 */
static char*
split(char *s, int *neg, char **index, char **parts)
{
	char *p;

	*neg = 0;
	if(*s == '-'){
		*neg = 1;
		s++;
	}
	*index = nil;
	p = strchr(s, '[');
	if(p != nil){
		*p++ = 0;
		*index = p;
		p = strchr(p, ']');
		if(p == nil)
			fatal("%s[: no ]", s);
		*p++ = 0;
		if(*p != 0 && *p != '.')
			fatal("%s: not understood", p);
	}else
		p = strchr(s, '.');
	*parts = "";
	if(p != nil && *p == '.'){
		*p++ = 0;
		if(*p == 0)
			fatal("nothing after the dot");
		*parts = p;
	}
	if(!isname(s))
		fatal("%s: not a name", s);
	return s;
}

static u32int
operand(char *s)
{
	int neg, reg, file, size;
	char *index, *parts, *p;
	u32int w;
	Name *n;

	s = split(s, &neg, &index, &parts);
	w = order(parts)<<4 | (neg ? Oneg : 0);
	size = 0;
	if(part == 1 && (reg = numbered(s, "in")) >= 0){
		file = Rin;
		if(hdr[Hvert] == 0 && reg >= hdr[Hpass])
			hdr[Hpass] = reg+1;
	}else{
		if((n = look(s)) == nil)
			fatal("%s: not declared or written before", s);
		if(n->file >= Nread)
			fatal("%s: only tex and txl read a source", s);
		if(part == 1 && n->file == Rin)
			fatal("%s: a field, which only the vertex part has", s);
		file = n->file;
		reg = n->reg;
		size = n->n;
	}
	if(index != nil){
		if(size == 0)
			fatal("%s: has no [index]", s);
		if(strncmp(index, "addr.", 5) == 0){
			index += 5;
			p = strchr(swiz, *index);
			if(*index == 0 || p == nil)
				fatal("addr has x, y, z and w");
			w |= Orel | (p-swiz)<<13;
			index++;
			if(*index == '+')
				reg += number(index+1, 0, size-1);
			else if(*index != 0)
				fatal("%s: not understood", index);
		}else
			reg += number(index, 0, size-1);
	}else if(size > 0)
		fatal("%s: needs an [index]", s);
	return w | file | (u32int)reg<<16;
}

static u32int
result(char *s)
{
	int neg, reg, file;
	char *index, *parts;
	Name *n;

	s = split(s, &neg, &index, &parts);
	if(neg || index != nil)
		fatal("%s: a result is a name, and which parts", s);
	reg = 0;
	if(part == 0 && strcmp(s, "position") == 0)
		file = Rpos;
	else if(part == 0 && strcmp(s, "addr") == 0)
		file = Raddr;
	else if(part == 1 && strcmp(s, "out") == 0)
		file = Rout;
	else if(part == 0 && (reg = numbered(s, "out")) >= 0){
		file = Rout;
		if(reg >= hdr[Hpass])
			hdr[Hpass] = reg+1;
	}else{
		if((n = look(s)) == nil){
			if(ntemp >= Maxreg)
				fatal("too many temps");
			n = declare(s, Rtemp, part, ntemp++, 0);
		}
		if(n->file != Rtemp)
			fatal("%s: can't be written", s);
		file = Rtemp;
		reg = n->reg;
	}
	return file<<6 | mask(parts)<<12 | (u32int)reg<<16;
}

static void
instr(char **t, int nt)
{
	u32int w[Pins];
	int op, k, n, ns;
	Name *src;

	for(op = 1; op < Nopcode; op++)
		if(strcmp(t[0], _opinfo[op].name) == 0)
			break;
	if(op == Nopcode){
		fatal("%s: no such instruction", t[0]);
		return;
	}
	ns = _opinfo[op].nsrc;
	n = 1 + (op != Okil) + ns + (op == Otex || op == Otxl);
	if(nt != n)
		fatal("%s takes %d operands", t[0], n-1);
	memset(w, 0, sizeof w);
	/* operands first: a name is not yet written in the line that writes it */
	t += op == Okil ? 1 : 2;
	for(k = 0; k < ns; k++)
		w[1+k] = operand(t[k]);
	if(op == Otex || op == Otxl){
		if((src = look(t[k])) == nil || src->file != Nread)
			fatal("%s: not a source", t[k]);
		w[1+k] = src->reg;
	}
	w[0] = op;
	if(op != Okil)
		w[0] |= result(t[-1]);
	n = hdr[Hvert+part]++;
	if((n & (n-1)) == 0)
		insline[part] = grow(insline[part], (n ? 2*n : 1)*sizeof(int));
	insline[part][n] = lineno;
	for(k = 0; k < Pins; k++)
		addword(&ins[part], Pins*n+k, w[k]);
}

static void
decl(char **t, int nt)
{
	static char *types[Nftype] = { "f32", "fix", "rgba" };
	int k, n;

	if(strcmp(t[0], "row") == 0 && nt == 2){
		hdr[Hvsize] = number(t[1], 4, Maxreg);
	}else if(strcmp(t[0], "field") == 0 && (nt == 4 || nt == 5)){
		for(k = 0; k < Nftype; k++)
			if(strcmp(t[3], types[k]) == 0)
				break;
		if(k == Nftype || (k == Fcolour) != (nt == 4))
			fatal("a field's type is f32 n, fix n or rgba");
		n = nt == 4 ? 4 : number(t[4], 1, 4);
		declare(t[1], Rin, -1, hdr[Hfield], 0);
		addword(&field, hdr[Hfield]++, number(t[2], 0, Maxreg-1) | k<<16 | n<<24);
	}else if(strcmp(t[0], "arg") == 0 && (nt == 2 || nt == 3)){
		n = nt == 3 ? number(t[2], 1, Maxreg) : 1;
		declare(t[1], Rarg, -1, hdr[Harg], nt == 3 ? n : 0);
		hdr[Harg] += n;
	}else if(strcmp(t[0], "const") == 0 && nt == 6){
		declare(t[1], Rconst, -1, hdr[Hconst], 0);
		for(k = 0; k < 4; k++)
			addword(&konst, 4*hdr[Hconst]+k, real(t[2+k]));
		hdr[Hconst]++;
	}else if(strcmp(t[0], "source") == 0 && nt == 2){
		declare(t[1], Nread, -1, hdr[Hsrc]++, 0);
	}else
		fatal("%s: not a declaration, or not as it is written", t[0]);
}

static void
assemble(char *s)
{
	char *t[Maxtok], *next;
	int nt, k;

	for(lineno = 1; s != nil; s = next, lineno++){
		next = strchr(s, '\n');
		if(next != nil)
			*next++ = 0;
		if(strchr(s, '#') != nil)
			*strchr(s, '#') = 0;
		nt = 0;
		for(;;){
			while(*s != 0 && strchr(" \t\r,", *s) != nil)
				*s++ = 0;
			if(*s == 0)
				break;
			if(nt == Maxtok)
				fatal("too many words");
			t[nt++] = s;
			while(*s != 0 && strchr(" \t\r,", *s) == nil)
				s++;
		}
		if(nt == 0)
			continue;
		k = nt > 1 ? -1 : strcmp(t[0], "vertex") == 0 ? 0 : strcmp(t[0], "pixel") == 0 ? 1 : -1;
		if(k >= 0){
			if(k <= part)
				fatal("%s: a part twice, or out of order", t[0]);
			part = k;
			ntemp = 0;
		}else if(part < 0)
			decl(t, nt);
		else
			instr(t, nt);
	}
	lineno = 0;
}

static char*
readall(int fd, long *len)
{
	char *s;
	long n, k;

	s = nil;
	n = 0;
	do{
		s = grow(s, n+8192+1);
		k = read(fd, s+n, 8192);
		if(k < 0)
			sysfatal("%s: %r", fname);
		n += k;
	}while(k > 0);
	s[n] = 0;
	*len = n;
	return s;
}

/* the shortest text that reads back as the same number */
static char*
realtext(u32int u)
{
	static char buf[32];
	union { float f; u32int u; } x;
	int n;

	x.u = u;
	if(u == 0x80000000)
		return "-0";
	for(n = 6; n < 9; n++){
		sprint(buf, "%.*g", n, x.f);
		if(real(buf) == u)
			return buf;
	}
	sprint(buf, "%.9g", x.f);
	return buf;
}

static void
printresult(int part, u32int w)
{
	int k;

	switch(DFILE(w)){
	case Rtemp:
		print(" t%d", REG(w));
		break;
	case Rpos:
		print(" position");
		break;
	case Raddr:
		print(" addr");
		break;
	case Rout:
		if(part == 0)
			print(" out%d", REG(w));
		else
			print(" out");
		break;
	}
	if(DMASK(w) != 0xF)
		print(".");
	for(k = 0; k < 4 && DMASK(w) != 0xF; k++)
		if(DMASK(w) & 1<<k)
			print("%c", swiz[k]);
}

static void
printoperand(int part, u32int w)
{
	int k, n;

	print(w & Oneg ? "-" : "");
	switch(SFILE(w)){
	case Rtemp:
		print("t%d", REG(w));
		break;
	case Rin:
		print("%s%d", part == 0 ? "f" : "in", REG(w));
		break;
	case Rarg:
		if(w & Orel)
			print("a[addr.%c+%d]", swiz[SADDR(w)], REG(w));
		else
			print("a[%d]", REG(w));
		break;
	case Rconst:
		print("c%d", REG(w));
		break;
	}
	if((w>>4 & 0xFF) == Straight)
		return;
	/* the last one repeats */
	for(n = 4; n > 1 && SORDER(w, n-1) == SORDER(w, n-2); n--)
		;
	print(".");
	for(k = 0; k < n; k++)
		print("%c", swiz[SORDER(w, k)]);
}

static void
disassemble(uchar *b, long n)
{
	static char *types[Nftype] = { "f32", "fix", "rgba" };
	char err[ERRMAX];
	u32int *w;
	Memprog *p;
	int i, k, op, part, where;

	if((p = allocmemprog(b, n, err, &where)) == nil)
		fatal("%s", err);
	print("row %d\n", p->n[Hvsize]);
	for(i = 0; i < p->n[Hfield]; i++){
		k = p->field[i]>>16 & 0xFF;
		print("field f%d %d %s", i, p->field[i] & 0xFFFF, types[k]);
		if(k != Fcolour)
			print(" %d", p->field[i]>>24);
		print("\n");
	}
	if(p->n[Harg] > 0)
		print("arg a %d\n", p->n[Harg]);
	for(i = 0; i < p->n[Hconst]; i++){
		print("const c%d", i);
		for(k = 0; k < 4; k++)
			print(" %s", realtext(p->konst[4*i+k]));
		print("\n");
	}
	for(i = 0; p->n[Hpix] > 0 && i < p->n[Hsrc]; i++)
		print("source s%d\n", i);
	for(part = 0; part < 2; part++){
		if(p->n[Hvert+part] > 0)
			print("\n%s\n", part == 0 ? "vertex" : "pixel");
		w = p->ins[part];
		for(i = 0; i < p->n[Hvert+part]; i++, w += Pins){
			op = OP(w[0]);
			print("\t%s", _opinfo[op].name);
			if(op != Okil)
				printresult(part, w[0]);
			for(k = 0; k < _opinfo[op].nsrc; k++){
				print(k == 0 && op == Okil ? " " : ", ");
				printoperand(part, w[1+k]);
			}
			if(op == Otex || op == Otxl)
				print(", s%d", w[1+k]);
			print("\n");
		}
	}
	freememprog(p);
}

void
main(int argc, char **argv)
{
	u32int *out;
	uchar *b;
	char err[ERRMAX];
	char *text;
	long len;
	int fd, n, i, k, where, dflag;

	fd = 0;
	dflag = 0;
	if(argc > 1 && strcmp(argv[1], "-d") == 0){
		dflag = 1;
		argc--;
		argv++;
	}
	if(argc > 2 || argc == 2 && argv[1][0] == '-'){
		fprint(2, "usage: da [-d] [file]\n");
		exits("usage");
	}
	if(argc == 2){
		fname = argv[1];
		fd = open(fname, OREAD);
		if(fd < 0)
			sysfatal("%s: %r", fname);
	}
	text = readall(fd, &len);
	if(dflag){
		disassemble((uchar*)text, len);
		exits(nil);
	}
	assemble(text);
	hdr[Hmagic] = Pmagic;
	if(hdr[Hvsize] == 0)
		fatal("no row: how many bytes is a vertex?");
	if(hdr[Hpix] == 0 && hdr[Hsrc] == 0)
		hdr[Hsrc] = 1;	/* the texture */

	out = nil;
	n = 0;
	for(i = 0; i < Phdr; i++)
		addword(&out, n++, hdr[i]);
	for(i = 0; i < hdr[Hfield]; i++)
		addword(&out, n++, field[i]);
	for(i = 0; i < 4*hdr[Hconst]; i++)
		addword(&out, n++, konst[i]);
	for(k = 0; k < 2; k++)
		for(i = 0; i < Pins*hdr[Hvert+k]; i++)
			addword(&out, n++, ins[k][i]);

	b = grow(nil, 4*n);
	for(i = 0; i < n; i++){
		b[4*i] = out[i];
		b[4*i+1] = out[i]>>8;
		b[4*i+2] = out[i]>>16;
		b[4*i+3] = out[i]>>24;
	}

	/* what 'B' would say, with the line */
	if(allocmemprog(b, 4*n, err, &where) == nil){
		if(where >= 0){
			k = where >= hdr[Hvert];
			lineno = insline[k][where - (k ? hdr[Hvert] : 0)];
		}
		fatal("%s", err);
	}
	if(write(1, b, 4*n) != 4*n)
		sysfatal("write: %r");
	exits(nil);
}
