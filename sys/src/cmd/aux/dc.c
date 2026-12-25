#include <u.h>
#include <libc.h>

/*
 * dc: turns a program in a small language like C into the text that da
 * takes.
 *	dc [file] | da > out
 *
 * The text is read into a tree, and the tree is walked as it would run:
 * calls are entered, loops of a known count gone round, and both sides
 * of an if. What is walked over becomes instructions, each writing a
 * register nothing else writes, so a value is only where it is found:
 * four numbers, each a Ref. Then the instructions are joined, dropped
 * where nothing reads them, and given as few registers as will do.
 */

enum
{
	/* tokens past the characters */
	Tname	= 256,
	Tint,
	Tfloat,
	Teq,
	Tne,
	Tle,
	Tge,
	Tand,
	Tor,
	Taddeq,
	Tsubeq,
	Tmuleq,
	Tdiveq,
	Tinc,
	Tdec,
	Teof,

	/* tree operations that no token names */
	Nblock,
	Ndecl,
	Nset,
	Nif,
	Nfor,
	Nreturn,
	Ncall,
	Nindex,
	Npart,
	Nneg,

	/* types */
	Void	= 0,
	Int,
	Float,
	Vec,
	Array,	/* args */

	/* where a Ref is */
	Fnone	= 0,	/* not set yet */
	Fconst,
	Ftemp,
	Fin,
	Farg,
	/* and only results */
	Fpos,
	Fout,
	Faddr,

	Maxsrc	= 3,
	Maxreg	= 1<<16,
	Maxturn	= 10000,	/* times round a loop */
	Maxdeep	= 100,	/* calls in calls */
	Maxins	= 1<<16,
};

typedef struct Node Node;
struct Node
{
	int	op;
	int	line;
	Node	*l, *r, *x, *y;
	Node	*next;
	char	*s;
	double	f;
	int	i;
	int	type;
};

/* one number: a register's c'th, negated or not, or a constant */
typedef struct Ref Ref;
struct Ref
{
	int	file;
	int	reg;
	int	c;
	int	neg;
	int	rel;	/* 0, or 1 + which of index[] is added to reg */
	double	k;
};

typedef struct Val Val;
struct Val
{
	int	type;
	int	i;	/* an Int; an Array's first register */
	int	n;	/* how many an Array has */
	Ref	r[4];
};

typedef struct Sym Sym;
struct Sym
{
	char	*s;
	int	writeonly;
	int	readonly;
	Val	v;
};

typedef struct Func Func;
struct Func
{
	char	*s;
	int	type;
	Node	*param;
	Node	*body;
	Func	*next;
};

/* an operand: for each number of the result, which of reg's it takes */
typedef struct Src Src;
struct Src
{
	int	file;
	int	reg;
	int	o[4];
	int	neg;
	int	rel;
	double	k[4];	/* Fconst's, until they have a register */
};

typedef struct Ins Ins;
struct Ins
{
	int	op;
	int	file, reg, mask;
	Src	s[Maxsrc];
	int	gone;
};

enum
{
	Imov, Iadd, Imul, Imad, Idp3, Idp4, Imin, Imax, Icmp, Iflr, Ifrc,
	Ircp, Irsq, Ilg2, Iex2, Nop,
};

/* reads: a mask of what is read, or 0 for what the result's mask has */
static struct
{
	char	*name;
	int	nsrc;
	int	reads;
} ops[Nop] =
{
[Imov]	"mov", 1, 0,
[Iadd]	"add", 2, 0,
[Imul]	"mul", 2, 0,
[Imad]	"mad", 3, 0,
[Idp3]	"dp3", 2, 7,
[Idp4]	"dp4", 2, 15,
[Imin]	"min", 2, 0,
[Imax]	"max", 2, 0,
[Icmp]	"cmp", 3, 0,
[Iflr]	"flr", 1, 0,
[Ifrc]	"frc", 1, 0,
[Ircp]	"rcp", 1, 1,
[Irsq]	"rsq", 1, 1,
[Ilg2]	"lg2", 1, 1,
[Iex2]	"ex2", 1, 1,
};

/* a condition: known, or true where r is below 0 (where it isn't, if not) */
typedef struct Cond Cond;
struct Cond
{
	int	known;
	int	yes;
	int	not;
	Ref	r;
};

typedef struct Decl Decl;	/* a field or an arg */
struct Decl
{
	char	*s;
	int	off, type, n;	/* a field's */
	int	reg, size;	/* an arg's; size 0 if it is no array */
	int	used;
};

static char *fname = "<stdin>";
static int line;

static char *in;
static int tok;
static char *tokname;
static double tokf;
static int toki;

static Decl *fields, *args;
static int nfield, narg, argreg, row;
static Func *funcs;

static Sym *syms;	/* the globals, then the locals of each call */
static int nsym, nglobal, frame;
static int npass;
static int deep;

static Ins *code;
static int ncode;
static int ntemp;
static Ref *indexes;
static int nindex;
static double (*konst)[4];
static int (*kset);
static int nkonst;

static char *types[] = { "void", "int", "float", "vec", "array" };
static char *swiz = "xyzw";

static Val	eval(Node*);
static Node*	expr(void);
static Node*	stmt(void);
static void	walk(Node*);

static void
fatal(char *fmt, ...)
{
	va_list arg;
	char buf[256];

	va_start(arg, fmt);
	vseprint(buf, buf+sizeof buf, fmt, arg);
	va_end(arg);
	if(line > 0)
		fprint(2, "dc: %s:%d: %s\n", fname, line, buf);
	else
		fprint(2, "dc: %s: %s\n", fname, buf);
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

/* room for one more after n things of size bytes */
static void*
more(void *p, int n, int size)
{
	if((n & (n-1)) == 0)
		p = grow(p, (vlong)(n ? 2*n : 1)*size);
	return p;
}

/*
 * The words.
 */

static int
alpha(int c)
{
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c == '_';
}

static int
digit(int c)
{
	return c >= '0' && c <= '9';
}

static void
skip(void)
{
	for(;;){
		while(*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n')
			if(*in++ == '\n')
				line++;
		if(in[0] == '/' && in[1] == '/'){
			while(*in != 0 && *in != '\n')
				in++;
		}else if(in[0] == '/' && in[1] == '*'){
			for(in += 2; in[0] != '*' || in[1] != '/'; in++){
				if(*in == 0)
					fatal("a comment without an end");
				if(*in == '\n')
					line++;
			}
			in += 2;
		}else
			break;
	}
}

static void
next(void)
{
	static struct { char *s; int t; } two[] = {
		"==", Teq, "!=", Tne, "<=", Tle, ">=", Tge, "&&", Tand,
		"||", Tor, "+=", Taddeq, "-=", Tsubeq, "*=", Tmuleq,
		"/=", Tdiveq, "++", Tinc, "--", Tdec,
	};
	char *s, *e;
	int i;

	skip();
	if(*in == 0){
		tok = Teof;
		return;
	}
	s = in;
	if(alpha(*s)){
		while(alpha(*in) || digit(*in))
			in++;
		tokname = grow(nil, in-s+1);
		memmove(tokname, s, in-s);
		tokname[in-s] = 0;
		tok = Tname;
		return;
	}
	if(digit(*s) || *s == '.' && digit(s[1])){
		tok = Tint;
		toki = strtol(s, &e, 0);
		in = e;
		if(*in == '.' || *in == 'e' || *in == 'E'){
			tok = Tfloat;
			tokf = strtod(s, &e);
			in = e;
			if(*in == 'f')
				in++;
		}
		if(alpha(*in) || digit(*in) || *in == '.')
			fatal("a number not understood");
		return;
	}
	for(i = 0; i < nelem(two); i++)
		if(s[0] == two[i].s[0] && s[1] == two[i].s[1]){
			in += 2;
			tok = two[i].t;
			return;
		}
	tok = *in++ & 0xFF;
}

static char*
tokstr(void)
{
	static char buf[8];

	switch(tok){
	case Tname:
		return tokname;
	case Tint:
	case Tfloat:
		return "a number";
	case Teof:
		return "the end";
	}
	if(tok > Tfloat)
		return "an operator";
	sprint(buf, "%c", tok);
	return buf;
}

static int
got(int t)
{
	if(tok != t)
		return 0;
	next();
	return 1;
}

static void
want(int t)
{
	if(tok != t)
		fatal("%c expected, not %s", t, tokstr());
	next();
}

static int
isword(char *s)
{
	return tok == Tname && strcmp(tokname, s) == 0;
}

static int
gotword(char *s)
{
	if(!isword(s))
		return 0;
	next();
	return 1;
}

/* the N of outN, or -1 */
static int
outnum(char *s)
{
	int n;

	if(strncmp(s, "out", 3) != 0 || !digit(s[3]))
		return -1;
	n = 0;
	for(s += 3; digit(*s); s++)
		if((n = 10*n + *s-'0') >= Maxreg)
			return -1;
	return *s == 0 ? n : -1;
}

static char*
newname(void)
{
	static char *taken[] = {
		"void", "int", "float", "vec", "fix", "rgba", "struct", "enum",
		"arg", "const", "if", "else", "for", "return",
	};
	char *s;
	int i;

	if(tok != Tname)
		fatal("a name expected, not %s", tokstr());
	s = tokname;
	for(i = 0; i < nelem(taken); i++)
		if(strcmp(s, taken[i]) == 0)
			fatal("%s: a word of the language", s);
	for(i = 0; i < Nop; i++)
		if(strcmp(s, ops[i].name) == 0)
			fatal("%s: a function that is there already", s);
	if(s[0] == '_' || strcmp(s, "position") == 0 || strcmp(s, "addr") == 0
	|| strcmp(s, "out") == 0 || outnum(s) >= 0)
		fatal("%s: a name with a meaning of its own", s);
	next();
	return s;
}

/*
 * The tree.
 */

static Node*
node(int op, Node *l, Node *r)
{
	Node *n;

	n = grow(nil, sizeof *n);
	memset(n, 0, sizeof *n);
	n->op = op;
	n->line = line;
	n->l = l;
	n->r = r;
	return n;
}

static int
gettype(void)
{
	int t;

	for(t = Void; t <= Vec; t++)
		if(gotword(types[t]))
			return t;
	return -1;
}

static Node*
primary(void)
{
	Node *n, **e;

	n = nil;
	switch(tok){
	case Tint:
		n = node(Tint, nil, nil);
		n->i = toki;
		next();
		break;
	case Tfloat:
		n = node(Tfloat, nil, nil);
		n->f = tokf;
		next();
		break;
	case '(':
		next();
		n = expr();
		want(')');
		break;
	case Tname:
		n = node(Tname, nil, nil);
		n->s = tokname;
		next();
		if(got('(')){
			n->op = Ncall;
			e = &n->l;
			if(!got(')')){
				do{
					*e = expr();
					e = &(*e)->next;
				}while(got(','));
				want(')');
			}
		}
		break;
	default:
		fatal("%s: not understood here", tokstr());
	}
	for(;;){
		if(got('[')){
			n = node(Nindex, n, expr());
			want(']');
		}else if(got('.')){
			n = node(Npart, n, nil);
			if(tok != Tname)
				fatal("nothing after the dot");
			n->s = tokname;
			next();
		}else
			return n;
	}
}

static Node*
unary(void)
{
	if(got('-'))
		return node(Nneg, unary(), nil);
	if(got('!'))
		return node('!', unary(), nil);
	if(got('+'))
		return unary();
	return primary();
}

static Node*
binary(int prec)
{
	static struct { int t, prec; } lev[] = {
		'*', 6, '/', 6, '%', 6, '+', 5, '-', 5,
		'<', 4, '>', 4, Tle, 4, Tge, 4, Teq, 3, Tne, 3, Tand, 2, Tor, 1,
	};
	Node *n;
	int i, op;

	n = unary();
	for(;;){
		for(i = 0; i < nelem(lev); i++)
			if(lev[i].t == tok)
				break;
		if(i == nelem(lev) || lev[i].prec < prec)
			return n;
		op = tok;
		next();
		n = node(op, n, binary(lev[i].prec+1));
	}
}

static Node*
expr(void)
{
	Node *n;

	n = binary(1);
	if(got('?')){
		n = node('?', n, expr());
		want(':');
		n->x = expr();
	}
	return n;
}

/* n once more, as what op= starts from: of p.yz, p, whose y goes to y */
static Node*
again(Node *n)
{
	Node *m;

	if(n->op == Npart && n->s[1] != 0)
		n = n->l;
	m = node(n->op, nil, nil);
	*m = *n;
	m->next = nil;
	return m;
}

/* an assignment, a call, ++ or --, without what ends it */
static Node*
simple(void)
{
	Node *n, *one;
	int op;

	n = unary();
	op = 0;
	switch(tok){
	case '=':
		next();
		return node(Nset, n, expr());
	case Taddeq:
		op = '+';
		break;
	case Tsubeq:
		op = '-';
		break;
	case Tmuleq:
		op = '*';
		break;
	case Tdiveq:
		op = '/';
		break;
	case Tinc:
	case Tdec:
		op = tok == Tinc ? '+' : '-';
		next();
		one = node(Tint, nil, nil);
		one->i = 1;
		return node(Nset, n, node(op, again(n), one));
	default:
		if(n->op != Ncall)
			fatal("this does nothing");
		return n;
	}
	next();
	return node(Nset, n, node(op, again(n), expr()));
}

/* type name = value, name... ; */
static Node*
locals(int type)
{
	Node *n, *all, **e;

	if(type == Void)
		fatal("a void variable");
	all = node(Nblock, nil, nil);
	all->i = 1;	/* no scope of its own */
	e = &all->l;
	do{
		n = node(Ndecl, nil, nil);
		n->type = type;
		n->s = newname();
		if(got('='))
			n->l = expr();
		*e = n;
		e = &n->next;
	}while(got(','));
	want(';');
	return all;
}

static Node*
block(void)
{
	Node *n, **e;

	n = node(Nblock, nil, nil);
	e = &n->l;
	while(!got('}')){
		if(tok == Teof)
			fatal("} missing");
		*e = stmt();
		e = &(*e)->next;
	}
	return n;
}

static Node*
stmt(void)
{
	Node *n;
	int t;

	if(got('{'))
		return block();
	if(got(';'))
		return node(Nblock, nil, nil);
	if(gotword("if")){
		want('(');
		n = node(Nif, expr(), nil);
		want(')');
		n->r = stmt();
		if(gotword("else"))
			n->x = stmt();
		return n;
	}
	if(gotword("for")){
		want('(');
		n = node(Nfor, nil, nil);
		if(!got(';')){
			if((t = gettype()) >= 0)
				n->l = locals(t);
			else{
				n->l = simple();
				want(';');
			}
		}
		if(tok != ';')
			n->r = expr();
		want(';');
		if(tok != ')')
			n->x = simple();
		want(')');
		n->y = stmt();
		return n;
	}
	if(gotword("return")){
		n = node(Nreturn, nil, nil);
		if(tok != ';')
			n->l = expr();
		want(';');
		return n;
	}
	if((t = gettype()) >= 0)
		return locals(t);
	n = simple();
	want(';');
	return n;
}

/*
 * Instructions, and the values they give.
 */

static Ref
kref(double k)
{
	Ref r;

	memset(&r, 0, sizeof r);
	r.file = Fconst;
	r.k = (float)k;
	return r;
}

static int
samereg(Ref *a, Ref *b)
{
	if(a->file != b->file)
		return 0;
	return a->file == Fconst || a->reg == b->reg && a->neg == b->neg && a->rel == b->rel;
}

static int
sameref(Ref *a, Ref *b)
{
	if(!samereg(a, b))
		return 0;
	return a->file == Fconst ? a->k == b->k : a->c == b->c;
}

static int
samesrc(Src *a, Src *b, int reads)
{
	int k;

	if(a->file != b->file)
		return 0;
	if(a->file != Fconst && (a->reg != b->reg || a->neg != b->neg || a->rel != b->rel))
		return 0;
	for(k = 0; k < 4; k++)
		if(reads & 1<<k)
		if(a->file == Fconst ? a->k[k] != b->k[k] : a->o[k] != b->o[k])
			return 0;
	return 1;
}

/* what in's operands give */
static int
reads(Ins *in)
{
	return ops[in->op].reads ? ops[in->op].reads : in->mask;
}

static void
setsrc(Src *s, Ref *r, int reads)
{
	int k;

	memset(s, 0, sizeof *s);
	for(k = 0; k < 4; k++){
		if((reads & 1<<k) == 0)
			continue;
		s->file = r[k].file;
		s->reg = r[k].reg;
		s->neg = r[k].neg;
		s->rel = r[k].rel;
		s->o[k] = r[k].c;
		s->k[k] = r[k].k;
	}
}

static void
addins(Ins *in)
{
	if(ncode >= Maxins)
		fatal("more than %d instructions", Maxins);
	code = more(code, ncode, sizeof *code);
	code[ncode++] = *in;
}

/* movs of r's numbers in mask, one from each register they are in */
static void
movs(int file, int reg, int mask, Ref *r)
{
	Ins in;
	int k, j, m;

	while(mask != 0){
		for(k = 0; (mask & 1<<k) == 0; k++)
			;
		m = 0;
		for(j = k; j < 4; j++)
			if((mask & 1<<j) && samereg(&r[k], &r[j]))
				m |= 1<<j;
		memset(&in, 0, sizeof in);
		in.op = Imov;
		in.file = file;
		in.reg = reg;
		in.mask = m;
		setsrc(&in.s[0], r, m);
		addins(&in);
		mask &= ~m;
	}
}

/* r's numbers in mask as an operand: from one register, made if need be */
static void
operand(Src *s, Ref *r, int mask)
{
	static struct { Ref r[4]; int mask, reg; } *seen;
	static int nseen;
	Ref t[4];
	int i, k, first, one;

	one = 1;
	first = -1;
	for(k = 0; k < 4; k++){
		if((mask & 1<<k) == 0)
			continue;
		if(r[k].file == Fnone)
			fatal("a number read before it is set");
		if(first < 0)
			first = k;
		else if(!samereg(&r[first], &r[k]))
			one = 0;
	}
	if(one){
		setsrc(s, r, mask);
		return;
	}
	for(i = 0; i < nseen; i++){
		for(k = 0; k < 4; k++)
			if((mask & 1<<k) && ((seen[i].mask & 1<<k) == 0 || !sameref(&seen[i].r[k], &r[k])))
				break;
		if(k == 4)
			break;
	}
	if(i == nseen){
		seen = more(seen, nseen, sizeof *seen);
		memmove(seen[i].r, r, sizeof seen[i].r);
		seen[i].mask = mask;
		seen[i].reg = ntemp++;
		nseen++;
		movs(Ftemp, seen[i].reg, mask, r);
	}
	memset(t, 0, sizeof t);
	for(k = 0; k < 4; k++){
		t[k].file = Ftemp;
		t[k].reg = seen[i].reg;
		t[k].c = k;
	}
	setsrc(s, t, mask);
}

/* op of constants; 0 if it has no value that a constant can be */
static int
fold(int op, double (*a)[4], int k, double *d)
{
	double x, y, z;

	x = a[0][k];
	y = a[1][k];
	z = a[2][k];
	switch(op){
	case Imov:	break;
	case Iadd:	x = x + y; break;
	case Imul:	x = x * y; break;
	case Imad:	x = (float)(x*y) + z; break;
	case Imin:	x = y < x ? y : x; break;
	case Imax:	x = x < y ? y : x; break;
	case Icmp:	x = x < 0 ? y : z; break;
	case Iflr:	x = floor(x); break;
	case Ifrc:	x = x - floor(x); break;
	case Ircp:
		if(x == 0)
			return 0;
		x = 1/x;
		break;
	case Irsq:
		if(x <= 0)
			return 0;
		x = 1/sqrt(x);
		break;
	case Iex2:
		if(x > 127 || x < -126)
			return 0;
		x = pow(2, x);
		break;
	default:
		return 0;
	}
	if(!(x < 3.4e38 && x > -3.4e38))
		return 0;
	*d = (float)x;
	return 1;
}

static int
allk(Ref *r, int mask, double v)
{
	int k;

	for(k = 0; k < 4; k++)
		if((mask & 1<<k) && (r[k].file != Fconst || r[k].k != v))
			return 0;
	return 1;
}

/* the value of op over a, b and c */
static Val
emit(int op, int type, Val *a, Val *b, Val *c)
{
	Val v, *x[Maxsrc];
	Ins in, *o;
	double ks[Maxsrc][4], d;
	int i, j, k, m, n, mask;

	x[0] = a;
	x[1] = b;
	x[2] = c;
	n = ops[op].nsrc;
	memset(&v, 0, sizeof v);
	v.type = type;
	m = ops[op].reads;
	mask = type == Vec ? 0xF : 1;
	if(m == 0){
		/* only what all of them have, if there is any */
		for(k = 0; k < 4; k++)
			for(i = 0; i < n; i++)
				if(x[i]->r[k].file == Fnone)
					mask &= ~(1<<k);
		if(mask == 0)
			fatal("read before it is set");
		m = mask;
	}

	/* nothing to do, or done here */
	if(op == Iadd && allk(b->r, m, 0) || op == Imul && allk(b->r, m, 1)){
		v = *a;
		v.type = type;
		return v;
	}
	if(op == Iadd && allk(a->r, m, 0) || op == Imul && allk(a->r, m, 1)){
		v = *b;
		v.type = type;
		return v;
	}
	for(i = 0; i < n; i++)
		for(k = 0; k < 4; k++){
			if((m & 1<<k) && x[i]->r[k].file != Fconst)
				goto Run;
			ks[i][k] = x[i]->r[k].k;
		}
	for(k = 0; k < 4; k++)
		if((m & 1<<k) || type == Float && ops[op].reads != 7 && ops[op].reads != 15){
			if(!fold(op, ks, type == Float ? 0 : k, &d))
				goto Run;
			v.r[k] = kref(d);
		}
	if(op != Idp3 && op != Idp4)
		return v;
Run:
	memset(&in, 0, sizeof in);
	in.op = op;
	in.file = Ftemp;
	in.mask = mask;
	for(i = 0; i < n; i++)
		operand(&in.s[i], x[i]->r, m);
	/* made before? */
	for(j = ncode-1; j >= 0; j--){
		o = &code[j];
		if(o->op != op || o->file != Ftemp || o->mask != mask)
			continue;
		for(i = 0; i < n; i++)
			if(!samesrc(&in.s[i], &o->s[i], m))
				break;
		if(i == n)
			break;
	}
	if(j >= 0)
		in.reg = code[j].reg;
	else{
		in.reg = ntemp++;
		addins(&in);
	}
	for(k = 0; k < 4; k++)
		if(type == Float || (mask & 1<<k)){
			v.r[k].file = Ftemp;
			v.r[k].reg = in.reg;
			v.r[k].c = type == Float ? 0 : k;
		}
	return v;
}

static Val
negate(Val v)
{
	int k;

	v.i = -v.i;
	for(k = 0; k < 4; k++)
		if(v.r[k].file == Fconst)
			v.r[k].k = -v.r[k].k;
		else
			v.r[k].neg ^= 1;
	return v;
}

static Val
kval(double k)
{
	Val v;
	int i;

	memset(&v, 0, sizeof v);
	v.type = Float;
	for(i = 0; i < 4; i++)
		v.r[i] = kref(k);
	return v;
}

static Val
ival(int i)
{
	Val v;

	memset(&v, 0, sizeof v);
	v.type = Int;
	v.i = i;
	return v;
}

/* v as a float or a vec: an int is a float, and a float four times itself a vec */
static Val
conv(Val v, int type)
{
	if(v.type == type)
		return v;
	if(type == Int || type == Void || type == Array || v.type == Void || v.type == Array || v.type == Vec)
		fatal("%s where %s belongs", types[v.type], types[type]);
	if(v.type == Int)
		v = kval(v.i);
	v.type = type;
	return v;
}

static Val
arith(int op, Val a, Val b, Val c)
{
	int type;

	type = a.type == Vec || ops[op].nsrc > 1 && b.type == Vec
		|| ops[op].nsrc > 2 && c.type == Vec ? Vec : Float;
	a = conv(a, type);
	if(ops[op].nsrc > 1)
		b = conv(b, type);
	if(ops[op].nsrc > 2)
		c = conv(c, type);
	return emit(op, type, &a, &b, &c);
}

/*
 * Names.
 */

static Sym*
look(char *s)
{
	int i;

	for(i = nsym-1; i >= frame; i--)
		if(strcmp(syms[i].s, s) == 0)
			return &syms[i];
	for(i = nglobal-1; i >= 0; i--)
		if(strcmp(syms[i].s, s) == 0)
			return &syms[i];
	return nil;
}

static Sym*
addsym(char *s, int from)
{
	int i;

	for(i = from; i < nsym; i++)
		if(strcmp(syms[i].s, s) == 0)
			fatal("%s: declared twice", s);
	syms = more(syms, nsym, sizeof *syms);
	memset(&syms[nsym], 0, sizeof *syms);
	syms[nsym].s = s;
	return &syms[nsym++];
}

static Func*
lookfunc(char *s)
{
	Func *f;

	for(f = funcs; f != nil; f = f->next)
		if(strcmp(f->s, s) == 0)
			return f;
	return nil;
}

static Val
regval(int file, int reg, int type)
{
	Val v;
	int k;

	memset(&v, 0, sizeof v);
	v.type = type;
	for(k = 0; k < 4; k++){
		v.r[k].file = file;
		v.r[k].reg = reg;
		v.r[k].c = type == Float ? 0 : k;
	}
	return v;
}

/*
 * The walk.
 */

/* the parts named after a dot, the last one repeated: how many */
static int
order(char *s, int *o)
{
	char *p;
	int k, n;

	n = strlen(s);
	if(n > 4)
		fatal(".%s: more than four", s);
	for(k = 0; k < 4; k++){
		p = strchr(swiz, s[k < n ? k : n-1]);
		if(p == nil)
			fatal(".%s: not of x, y, z and w", s);
		o[k] = p - swiz;
	}
	return n;
}

static int
evalint(Node *n)
{
	Val v;

	v = eval(n);
	if(v.type != Int)
		fatal("%s where a number known beforehand belongs", types[v.type]);
	return v.i;
}

/* an index as a number that runs, if any, and one that is known */
static int
splitindex(Node *n, Val *run)
{
	Val a, b;
	int k;

	line = n->line;
	if(n->op == '+' || n->op == '-'){
		k = splitindex(n->l, &a);
		k += n->op == '+' ? splitindex(n->r, &b) : -splitindex(n->r, &b);
		if(n->op == '-' && b.type != Void)
			b = negate(b);
		if(a.type == Void)
			*run = b;
		else if(b.type == Void)
			*run = a;
		else
			*run = arith(Iadd, a, b, b);
		return k;
	}
	a = eval(n);
	run->type = Void;
	if(a.type == Int)
		return a.i;
	if(a.type != Float)
		fatal("%s as an index", types[a.type]);
	*run = a;
	return 0;
}

static Val
evalindex(Node *n)
{
	Val a, v, run;
	int i, k;

	a = eval(n->l);
	if(a.type == Vec){
		i = evalint(n->r);
		if(i < 0 || i > 3)
			fatal("[%d]: a vec has 0 to 3", i);
		v = a;
		v.type = Float;
		for(k = 0; k < 4; k++)
			v.r[k] = a.r[i];
		return v;
	}
	if(a.type != Array)
		fatal("%s has no [index]", types[a.type]);
	i = splitindex(n->r, &run);
	if(i < 0 || i >= a.n)
		fatal("[%d]: there are 0 to %d", i, a.n-1);
	v = regval(Farg, a.i+i, Vec);
	if(run.type != Void){
		if(run.r[0].file == Fconst)
			fatal("an index that isn't an int");
		if(run.r[0].rel)	/* picked by a number itself */
			run = emit(Imov, Float, &run, nil, nil);
		for(k = 0; k < nindex; k++)
			if(sameref(&indexes[k], &run.r[0]))
				break;
		if(k == nindex){
			indexes = more(indexes, nindex, sizeof *indexes);
			indexes[nindex++] = run.r[0];
		}
		for(i = 0; i < 4; i++)
			v.r[i].rel = k+1;
	}
	return v;
}

/* a condition as a number below 0 where it is true */
static Ref
below(Cond c)
{
	Val v, a, b;

	if(!c.not)
		return c.r;
	memset(&v, 0, sizeof v);
	v.type = Float;
	v.r[0] = v.r[1] = v.r[2] = v.r[3] = c.r;
	a = kval(1);
	b = kval(-1);
	v = emit(Icmp, Float, &v, &a, &b);
	return v.r[0];
}

/* both, or either */
static Cond
join(int both, Cond a, Cond b)
{
	Val x, y;
	int k;

	if(a.known)
		return a.yes == both ? b : a;
	if(b.known)
		return b.yes == both ? a : b;
	if(a.not != b.not){
		a.r = below(a);
		b.r = below(b);
		a.not = b.not = 0;
	}
	x = y = kval(0);
	for(k = 0; k < 4; k++){
		x.r[k] = a.r;
		y.r[k] = b.r;
	}
	/* both are below 0 if the larger is; both aren't if the smaller isn't */
	x = emit(both != a.not ? Imax : Imin, Float, &x, &y, &y);
	a.r = x.r[0];
	return a;
}

static Cond
less(Val a, Val b)
{
	Cond c;

	memset(&c, 0, sizeof c);
	if(a.type == Int && b.type == Int){
		c.known = 1;
		c.yes = a.i < b.i;
		return c;
	}
	if(a.type == Vec || b.type == Vec)
		fatal("a vec in a comparison");
	a = arith(Iadd, a, conv(negate(conv(b, Float)), Float), a);
	c.r = a.r[0];
	if(c.r.file == Fnone)
		fatal("read before it is set");
	if(c.r.file == Fconst){
		c.known = 1;
		c.yes = c.r.k < 0;
	}
	return c;
}

static Cond
not(Cond c)
{
	c.yes = !c.yes;
	c.not = !c.not;
	return c;
}

static Cond
cond(Node *n)
{
	Cond c, d;
	Val a, b;

	line = n->line;
	switch(n->op){
	case '!':
		return not(cond(n->l));
	case Tand:
	case Tor:
		c = cond(n->l);
		if(c.known && c.yes == (n->op == Tor))
			return c;
		return join(n->op == Tand, c, cond(n->r));
	case '<':
	case '>':
	case Tle:
	case Tge:
	case Teq:
	case Tne:
		a = eval(n->l);
		b = eval(n->r);
		line = n->line;
		break;
	default:
		a = eval(n);
		b = ival(0);
	}
	switch(n->op){
	case '<':
		return less(a, b);
	case '>':
		return less(b, a);
	case Tge:
		return not(less(a, b));
	case Tle:
		return not(less(b, a));
	}
	/* neither is less, or one is */
	c = less(a, b);
	d = less(b, a);
	if(n->op == Teq)
		return join(1, not(c), not(d));
	return join(0, c, d);
}

/* a where c is true, else b */
static Val
choose(Cond c, Val a, Val b)
{
	Val v, *t;
	int k, type;

	type = a.type == Vec || b.type == Vec ? Vec : Float;
	a = conv(a, type);
	b = conv(b, type);
	memset(&v, 0, sizeof v);
	v.type = Vec;
	for(k = 0; k < 4; k++)
		v.r[k] = c.r;
	t = &a;
	if(c.not)
		t = &b;
	return emit(Icmp, type, &v, t, t == &a ? &b : &a);
}

static Val
call(Node *n)
{
	Val v[4], r;
	Node *a, *p, *s;
	Func *f;
	int i, k, op, oframe, osym, base;

	if(strcmp(n->s, "vec") == 0){
		memset(&r, 0, sizeof r);
		r.type = Vec;
		k = 0;
		for(a = n->l; a != nil; a = a->next){
			if(k == 4)
				fatal("vec takes four numbers");
			v[0] = conv(eval(a), Float);
			r.r[k++] = v[0].r[0];
		}
		line = n->line;
		if(k != 4)
			fatal("vec takes four numbers");
		return r;
	}
	for(op = 0; op < Nop; op++)
		if(strcmp(n->s, ops[op].name) == 0){
			k = 0;
			memset(v, 0, sizeof v);
			for(a = n->l; a != nil; a = a->next){
				if(k == ops[op].nsrc)
					break;
				v[k++] = eval(a);
			}
			line = n->line;
			if(a != nil || k != ops[op].nsrc)
				fatal("%s takes %d operands", n->s, ops[op].nsrc);
			if(ops[op].reads == 0)
				return arith(op, v[0], v[1], v[2]);
			for(i = 0; i < k; i++)
				v[i] = conv(v[i], k == 2 ? Vec : Float);
			return emit(op, Float, &v[0], &v[1], &v[2]);
		}

	f = lookfunc(n->s);
	if(f == nil)
		fatal("%s: no such function", n->s);
	if(++deep > Maxdeep)
		fatal("%s: calls itself", n->s);
	/* evaluated here, named there */
	base = nsym;
	a = n->l;
	for(p = f->param; p != nil && a != nil; p = p->next){
		r = eval(a);
		line = n->line;
		if(p->type == Array){
			if(r.type != Array || p->i != 0 && p->i > r.n)
				fatal("%s: not an array of args, or too short", p->s);
		}else
			r = conv(r, p->type);
		if(p->type == Int)
			r.n = 1;	/* set */
		addsym("", nsym)->v = r;
		a = a->next;
	}
	if(p != nil || a != nil)
		fatal("%s: not as many operands as it takes", n->s);
	oframe = frame;
	osym = base;
	frame = base;
	i = base;
	for(p = f->param; p != nil; p = p->next){
		syms[i].s = p->s;
		syms[i].readonly = p->type == Array;
		i++;
	}
	memset(&r, 0, sizeof r);
	r.type = Void;
	for(s = f->body->l; s != nil; s = s->next){
		if(s->op != Nreturn){
			walk(s);
			continue;
		}
		if(s->next != nil)
			fatal("code after return");
		if(s->l != nil){
			r = eval(s->l);
			line = s->line;
			if(f->type == Void)
				fatal("%s: is void and returns something", f->s);
			r = conv(r, f->type);
		}
	}
	if(r.type != f->type)
		fatal("%s: returns nothing", f->s);
	line = n->line;
	frame = oframe;
	nsym = osym;
	deep--;
	return r;
}

/* v is l times r, with what is added to it */
static int
product(Node *n, Val *a, Val *b)
{
	if(n->op != '*')
		return 0;
	*a = eval(n->l);
	*b = eval(n->r);
	return 1;
}

static int
isconst(Val *v)
{
	int k;

	if(v->type == Int)
		return 1;
	for(k = 0; k < 4; k++)
		if(v->r[k].file != Fconst)
			return 0;
	return 1;
}

static int
isk(Val *v, double k)
{
	if(v->type == Int)
		return v->i == k;
	return allk(v->r, 0xF, k);
}

static Val
sum(Node *n)
{
	Val a, b, c, d;
	int sub;

	/* a product added to something is one instruction */
	sub = n->op == '-';
	if(product(n->l, &a, &b)){
		c = eval(n->r);
		line = n->line;
		if(!isk(&c, 0) && !isk(&a, 1) && !isk(&b, 1) && !(isconst(&a) && isconst(&b))){
			if(sub)
				c = negate(c);
			return arith(Imad, a, b, c);
		}
		if(a.type == Int && b.type == Int)
			a = ival(a.i*b.i);
		else
			a = arith(Imul, a, b, a);
	}else{
		a = eval(n->l);
		if(product(n->r, &b, &c)){
			line = n->line;
			if(!isk(&a, 0) && !isk(&b, 1) && !isk(&c, 1) && !(isconst(&b) && isconst(&c))){
				if(sub)
					b = negate(b);
				return arith(Imad, b, c, a);
			}
			if(b.type == Int && c.type == Int)
				c = ival(b.i*c.i);
			else
				c = arith(Imul, b, c, b);
		}else
			c = eval(n->r);
	}
	line = n->line;
	if(a.type == Int && c.type == Int)
		return ival(sub ? a.i-c.i : a.i+c.i);
	d = c;
	if(sub)
		d = negate(d);
	return arith(Iadd, a, d, d);
}

static Val
eval(Node *n)
{
	Val a, b, v;
	Cond c;
	Sym *s;
	int k, o[4];

	line = n->line;
	switch(n->op){
	case Tint:
		return ival(n->i);
	case Tfloat:
		return kval(n->f);
	case Tname:
		s = look(n->s);
		if(s == nil)
			fatal("%s: not declared", n->s);
		if(s->writeonly)
			fatal("%s: a result, which can't be read", n->s);
		if(s->v.type == Int && s->v.n < 0)
			fatal("%s: an int that was set under a condition only the running program knows", n->s);
		if(s->v.type == Int && s->v.n == 0)
			fatal("%s: read before it is set", n->s);
		if(s->v.type == Float && s->v.r[0].file == Fnone)
			fatal("%s: read before it is set", n->s);
		return s->v;
	case Ncall:
		return call(n);
	case Nindex:
		return evalindex(n);
	case Npart:
		a = eval(n->l);
		line = n->line;
		if(a.type != Vec)
			fatal("%s has no .%s", types[a.type], n->s);
		k = order(n->s, o);
		v = a;
		if(k == 1)
			v.type = Float;
		for(k = 0; k < 4; k++)
			v.r[k] = a.r[o[k]];
		if(v.type == Float && v.r[0].file == Fnone)
			fatal(".%s: read before it is set", n->s);
		return v;
	case Nneg:
		a = eval(n->l);
		if(a.type == Void || a.type == Array)
			fatal("- %s", types[a.type]);
		return negate(a);
	case '+':
	case '-':
		return sum(n);
	case '*':
	case '/':
	case '%':
		a = eval(n->l);
		b = eval(n->r);
		line = n->line;
		if(a.type == Int && b.type == Int){
			if(n->op == '*')
				return ival(a.i*b.i);
			if(b.i == 0)
				fatal("division by 0");
			return ival(n->op == '/' ? a.i/b.i : a.i%b.i);
		}
		if(n->op == '%')
			fatal("%% is for ints");
		if(n->op == '*')
			return arith(Imul, a, b, a);
		if(b.type == Vec)
			fatal("division by a vec");
		b = conv(b, Float);
		b = emit(Ircp, Float, &b, nil, nil);
		return arith(Imul, a, b, a);
	case '?':
		c = cond(n->l);
		if(c.known)
			return eval(c.yes ? n->r : n->x);
		a = eval(n->r);
		b = eval(n->x);
		line = n->line;
		return choose(c, a, b);
	}
	fatal("a condition where a number belongs");
	return ival(0);
}

static void
assign(Node *l, Val v)
{
	Node *n;
	Sym *s;
	Val w;
	int k, i, m, o[4];

	m = 0xF;
	n = l;
	if(l->op == Npart || l->op == Nindex)
		n = l->l;
	if(n->op != Tname)
		fatal("this can't be set");
	if((s = look(n->s)) == nil)
		fatal("%s: not declared", n->s);
	if(s->readonly)
		fatal("%s: can't be set", n->s);
	if(l->op != Tname){
		if(s->v.type != Vec)
			fatal("%s has no parts", types[s->v.type]);
		if(l->op == Npart){
			i = order(l->s, o);
			m = 1<<o[0];
			for(k = 1; k < i; k++){
				if(o[k] <= o[k-1])
					fatal(".%s: what is set is in the order x, y, z and w", l->s);
				m |= 1<<o[k];
			}
		}else{
			i = evalint(l->r);
			if(i < 0 || i > 3)
				fatal("[%d]: a vec has 0 to 3", i);
			m = 1<<i;
		}
		s = look(n->s);
	}
	w = conv(v, s->v.type == Vec && (m & (m-1)) == 0 ? Float : s->v.type);
	if(s->v.type != Vec){
		s->v = w;
		s->v.n = 1;	/* an int is set */
		return;
	}
	for(k = 0; k < 4; k++)
		if(m & 1<<k)
			s->v.r[k] = w.r[k];
}

/* both sides ran: c chooses where they left something different */
static void
merge(Cond c, Val *yes, Val *no, int n)
{
	Val a, b, v;
	int i, k, m;

	for(i = 0; i < n; i++){
		syms[i].v = yes[i];
		if(yes[i].type == Array || yes[i].type == Void)
			continue;
		if(yes[i].type == Int){
			if(yes[i].n != no[i].n || yes[i].i != no[i].i)
				syms[i].v.n = -1;
			continue;
		}
		m = 0;
		a = yes[i];
		b = no[i];
		for(k = 0; k < 4; k++){
			if(sameref(&a.r[k], &b.r[k]) || b.r[k].file == Fnone)
				continue;
			if(a.r[k].file == Fnone){
				syms[i].v.r[k] = b.r[k];
				continue;
			}
			m |= 1<<k;
		}
		if(m == 0)
			continue;
		/* what is alike need not be there */
		if(a.type == Vec)
			for(k = 0; k < 4; k++)
				if((m & 1<<k) == 0)
					a.r[k].file = Fnone;
		v = choose(c, a, b);
		for(k = 0; k < 4; k++)
			if(m & 1<<k)
				syms[i].v.r[k] = v.r[k];
	}
}

static void
walk(Node *n)
{
	Node *s;
	Cond c;
	Val v, *yes, *no;
	Sym *y;
	static int from;	/* where this block's names begin */
	int i, k, nsave, ofrom;

	line = n->line;
	switch(n->op){
	case Nblock:
		if(n->i){
			for(s = n->l; s != nil; s = s->next)
				walk(s);
			break;
		}
		nsave = nsym;
		ofrom = from;
		from = nsym;
		for(s = n->l; s != nil; s = s->next)
			walk(s);
		from = ofrom;
		nsym = nsave;
		break;
	case Ndecl:
		memset(&v, 0, sizeof v);
		v.type = n->type;
		if(n->l != nil){
			v = conv(eval(n->l), n->type);
			v.n = 1;
		}
		line = n->line;
		y = addsym(n->s, from > frame ? from : frame);
		y->v = v;
		break;
	case Nset:
		v = eval(n->r);
		line = n->line;
		assign(n->l, v);
		break;
	case Ncall:
		call(n);
		break;
	case Nreturn:
		fatal("return is only for a function's last line");
	case Nif:
		c = cond(n->l);
		if(c.known){
			if(c.yes)
				walk(n->r);
			else if(n->x != nil)
				walk(n->x);
			break;
		}
		nsave = nsym;
		yes = grow(nil, 2*(nsym+1)*sizeof(Val));
		no = yes + nsym+1;
		for(i = 0; i < nsym; i++)
			no[i] = syms[i].v;
		k = from;
		from = nsym;
		walk(n->r);
		nsym = nsave;
		for(i = 0; i < nsym; i++){
			yes[i] = syms[i].v;
			syms[i].v = no[i];
		}
		if(n->x != nil)
			walk(n->x);
		nsym = nsave;
		from = k;
		for(i = 0; i < nsym; i++)
			no[i] = syms[i].v;
		line = n->line;
		merge(c, yes, no, nsym);
		free(yes);
		break;
	case Nfor:
		nsave = nsym;
		ofrom = from;
		from = nsym;
		if(n->l != nil)
			walk(n->l);
		for(i = 0;; i++){
			if(i > Maxturn)
				fatal("a loop of more than %d turns", Maxturn);
			if(n->r != nil){
				c = cond(n->r);
				line = n->line;
				if(!c.known)
					fatal("a loop whose count isn't known beforehand");
				if(!c.yes)
					break;
			}
			k = nsym;
			walk(n->y);
			nsym = k;
			if(n->x != nil)
				walk(n->x);
		}
		from = ofrom;
		nsym = nsave;
		break;
	}
}

/*
 * The instructions made better.
 */

/* temps that s reads: itself and its index; how many, into reg and mask */
static int
tempsof(Src *s, int reads, int *reg, int *mask)
{
	int n, k;

	n = 0;
	if(s->file == Ftemp){
		reg[n] = s->reg;
		mask[n] = 0;
		for(k = 0; k < 4; k++)
			if(reads & 1<<k)
				mask[n] |= 1<<s->o[k];
		n++;
	}
	if(s->rel && indexes[s->rel-1].file == Ftemp){
		reg[n] = indexes[s->rel-1].reg;
		mask[n++] = 1<<indexes[s->rel-1].c;
	}
	return n;
}

/*
 * A mov whose temp nothing else reads: what made the temp writes where
 * the mov did. A temp is written before all that reads it, and what the
 * mov writes is not read before the mov.
 */
static void
joinmovs(void)
{
	Ins *in, *d, was;
	int *nread, *def, *link;
	int i, j, k, n, c, m, t, reg[2], mask[2];

	nread = grow(nil, (ntemp+1)*sizeof(int));
	memset(nread, 0, (ntemp+1)*sizeof(int));
	for(i = 0; i < ncode; i++)
		for(j = 0; j < ops[code[i].op].nsrc; j++){
			n = tempsof(&code[i].s[j], reads(&code[i]), reg, mask);
			for(k = 0; k < n; k++)
				nread[reg[k]]++;
		}
	/* the instructions that write each temp, the last first */
	def = grow(nil, (ntemp+1)*sizeof(int));
	link = grow(nil, (ncode+1)*sizeof(int));
	for(i = 0; i < ntemp; i++)
		def[i] = -1;
	for(i = 0; i < ncode; i++)
		if(code[i].file == Ftemp){
			link[i] = def[code[i].reg];
			def[code[i].reg] = i;
		}
	for(i = ncode-1; i >= 0; i--){
		in = &code[i];
		if(in->op != Imov || in->s[0].file != Ftemp || in->s[0].neg)
			continue;
		t = in->s[0].reg;
		if(nread[t] != 1)
			continue;
		for(j = def[t]; j >= 0; j = k){
			k = link[j];
			d = &code[j];
			was = *d;
			m = 0;
			for(c = 0; c < 4; c++)
				if((in->mask & 1<<c) && (was.mask & 1<<in->s[0].o[c])){
					m |= 1<<c;
					if(ops[d->op].reads == 0)
						for(n = 0; n < ops[d->op].nsrc; n++){
							d->s[n].o[c] = was.s[n].o[in->s[0].o[c]];
							d->s[n].k[c] = was.s[n].k[in->s[0].o[c]];
						}
				}
			d->file = in->file;
			d->reg = in->reg;
			d->mask = m;
			if(m == 0)
				d->gone = 1;
			else if(d->file == Ftemp){
				link[j] = def[d->reg];
				def[d->reg] = j;
			}
		}
		in->gone = 1;
	}
	free(nread);
	free(def);
	free(link);
}

/* drop what nothing reads */
static void
dropunread(void)
{
	Ins *in;
	uchar *live;
	int i, j, k, n, reg[2], mask[2];

	live = grow(nil, ntemp+1);
	memset(live, 0, ntemp+1);
	for(i = ncode-1; i >= 0; i--){
		in = &code[i];
		if(in->gone)
			continue;
		if(in->file == Ftemp){
			in->mask &= live[in->reg];
			if(in->mask == 0){
				in->gone = 1;
				continue;
			}
		}
		for(j = 0; j < ops[in->op].nsrc; j++){
			n = tempsof(&in->s[j], reads(in), reg, mask);
			for(k = 0; k < n; k++)
				live[reg[k]] |= mask[k];
		}
	}
	free(live);
	for(i = j = 0; i < ncode; i++)
		if(!code[i].gone)
			code[j++] = code[i];
	ncode = j;
}

/*
 * Where an index is first needed, and addr doesn't have it: put it
 * there, and with it others of the same register that come later.
 */
static void
loadaddr(void)
{
	Ins *old, in;
	int has[4], used[4], *last, nold;
	int i, j, k, n, m, a, b;

	old = code;
	nold = ncode;
	code = nil;
	ncode = 0;
	last = grow(nil, (ntemp+1)*sizeof(int));
	for(i = 0; i < nold; i++)
		if(old[i].file == Ftemp)
			last[old[i].reg] = i;
	for(k = 0; k < 4; k++){
		has[k] = 0;
		used[k] = -1;
	}
	for(i = 0; i < nold; i++){
		n = ops[old[i].op].nsrc;
		for(j = 0; j < n; j++){
			a = old[i].s[j].rel;
			if(a == 0)
				continue;
			for(k = 0; k < 4; k++)
				if(has[k] == a)
					used[k] = i;
		}
		for(j = 0; j < n; j++){
			a = old[i].s[j].rel;
			if(a == 0)
				continue;
			for(k = 0; k < 4 && has[k] != a; k++)
				;
			if(k < 4)
				continue;
			memset(&in, 0, sizeof in);
			in.op = Imov;
			in.file = Faddr;
			for(m = i; m < nold; m++)
				for(k = 0; k < ops[old[m].op].nsrc; k++){
					b = old[m].s[k].rel;
					if(b == 0 || !samereg(&indexes[a-1], &indexes[b-1]))
						continue;
					if(has[0] == b || has[1] == b || has[2] == b || has[3] == b)
						continue;
					if(indexes[b-1].file == Ftemp && last[indexes[b-1].reg] >= i)
						continue;
					/* the place not used for longest; not one this needs */
					for(b = 0, n = 1; n < 4; n++)
						if(used[n] < used[b])
							b = n;
					if(used[b] >= i)
						continue;
					if(m > i && used[b] >= 0)
						continue;
					has[b] = old[m].s[k].rel;
					used[b] = i;
					in.mask |= 1<<b;
					in.s[0].file = indexes[has[b]-1].file;
					in.s[0].reg = indexes[has[b]-1].reg;
					in.s[0].neg = indexes[has[b]-1].neg;
					in.s[0].o[b] = indexes[has[b]-1].c;
				}
			addins(&in);
			n = ops[old[i].op].nsrc;
		}
		/* from which of the four to where it is */
		in = old[i];
		for(j = 0; j < n; j++)
			for(k = 0; k < 4; k++)
				if(in.s[j].rel != 0 && has[k] == in.s[j].rel){
					in.s[j].rel = -(k+1);
					break;
				}
		addins(&in);
	}
	free(old);
	free(last);
}

/* temps numbered again, each from its first line to its last */
static void
packtemps(void)
{
	Ins *in;
	int *last, *to, *owner;
	int i, j, k, n, r;

	last = grow(nil, (ntemp+1)*sizeof(int));
	to = grow(nil, (ntemp+1)*sizeof(int));
	owner = grow(nil, (ntemp+1)*sizeof(int));
	for(i = 0; i < ntemp; i++)
		last[i] = to[i] = owner[i] = -1;
	for(i = 0; i < ncode; i++)
		for(j = 0; j < ops[code[i].op].nsrc; j++)
			if(code[i].s[j].file == Ftemp)
				last[code[i].s[j].reg] = i;
	n = 0;
	for(i = 0; i < ncode; i++){
		in = &code[i];
		for(j = 0; j < ops[in->op].nsrc; j++)
			if(in->s[j].file == Ftemp){
				r = in->s[j].reg;
				in->s[j].reg = to[r];
				if(last[r] == i)
					owner[to[r]] = -1;	/* free from here on */
			}
		if(in->file != Ftemp)
			continue;
		r = in->reg;
		if(to[r] < 0){
			for(k = 0; k < n && owner[k] >= 0; k++)
				;
			if(k == n)
				n++;
			to[r] = k;
			owner[k] = r;
		}
		in->reg = to[r];
	}
	free(last);
	free(to);
	free(owner);
}

/* a register for s's constants: one that has them, or has room */
static void
placeconst(Src *s, int reads)
{
	double v[4], x;
	int i, j, k, c, n, neg, room;

	n = neg = 0;
	for(i = 0; i <= nkonst; i++){
		if(i == nkonst){
			konst = more(konst, nkonst, sizeof *konst);
			kset = more(kset, nkonst, sizeof *kset);
			kset[nkonst++] = 0;
		}
		for(neg = 0; neg < 2; neg++){
			memmove(v, konst[i], sizeof v);
			n = kset[i];
			for(k = 0; k < 4; k++){
				if((reads & 1<<k) == 0)
					continue;
				x = neg ? -s->k[k] : s->k[k];
				room = -1;
				for(j = 0; j < 4; j++){
					c = (k+j)&3;	/* its own place if it can be */
					if(n & 1<<c){
						if(v[c] == x)
							break;
					}else if(room < 0)
						room = c;
				}
				if(j == 4){
					if(room < 0)
						break;
					c = room;
					v[c] = x;
					n |= 1<<c;
				}
				s->o[k] = c;
			}
			/* a sign is not worth a new number */
			if(k == 4 && (neg == 0 || n == kset[i]))
				break;
		}
		if(neg < 2)
			break;
	}
	memmove(konst[i], v, sizeof v);
	kset[i] = n;
	s->reg = i;
	s->neg = neg;
}

/*
 * The text.
 */

static void
printparts(int *o, int reads)
{
	char buf[5];
	int k, n, at;

	/* what isn't read is as it reads best */
	at = -1;
	for(k = 0; k < 4; k++)
		if((reads & 1<<k) && o[k] != k)
			at = k;
	if(at < 0)
		return;
	at = -1;
	n = 0;
	for(k = 0; k < 4; k++){
		if(reads & 1<<k)
			at = o[k];
		else if(at < 0){
			for(at = k; (reads & 1<<at) == 0; at++)
				;
			at = o[at];
		}
		buf[k] = swiz[at];
	}
	for(n = 4; n > 1 && buf[n-1] == buf[n-2]; n--)
		;
	buf[n] = 0;
	print(".%s", buf);
}

static void
printsrc(Src *s, int reads)
{
	Decl *a;
	int i;

	print("%s", s->neg ? "-" : "");
	switch(s->file){
	case Fconst:
		print("_c%d", s->reg);
		break;
	case Ftemp:
		print("_t%d", s->reg);
		break;
	case Fin:
		print("%s", fields[s->reg].s);
		break;
	case Farg:
		for(i = 0; i < narg; i++){
			a = &args[i];
			if(s->reg >= a->reg && s->reg < a->reg + (a->size ? a->size : 1))
				break;
		}
		print("%s", args[i].s);
		if(args[i].size == 0)
			break;
		i = s->reg - args[i].reg;
		if(s->rel == 0)
			print("[%d]", i);
		else if(i == 0)
			print("[addr.%c]", swiz[-s->rel-1]);
		else
			print("[addr.%c+%d]", swiz[-s->rel-1], i);
		break;
	}
	printparts(s->o, reads);
}

static void
printall(void)
{
	static char *ftypes[] = { "f32", "fix", "rgba" };
	Ins *in;
	char num[64];
	double x;
	int i, j, k;

	print("row %d\n", row);
	for(i = 0; i < nfield; i++){
		if(!fields[i].used)
			continue;
		print("field %s %d %s", fields[i].s, fields[i].off, ftypes[fields[i].type]);
		if(fields[i].type != 2)
			print(" %d", fields[i].n);
		print("\n");
	}
	for(i = 0; i < narg; i++)
		if(args[i].size)
			print("arg %s %d\n", args[i].s, args[i].size);
		else
			print("arg %s\n", args[i].s);
	for(i = 0; i < nkonst; i++){
		print("const _c%d", i);
		for(k = 0; k < 4; k++){
			x = kset[i] & 1<<k ? konst[i][k] : 0.0;
			/* as short as gives the same float */
			for(j = 6; j <= 9; j++){
				sprint(num, "%.*g", j, x);
				if((float)strtod(num, nil) == (float)x)
					break;
			}
			print(" %s", num);
		}
		print("\n");
	}
	print("\nvertex\n");
	for(i = 0; i < ncode; i++){
		in = &code[i];
		print("\t%s ", ops[in->op].name);
		switch(in->file){
		case Fpos:
			print("position");
			break;
		case Fout:
			print("out%d", in->reg);
			break;
		case Faddr:
			print("addr");
			break;
		case Ftemp:
			print("_t%d", in->reg);
			break;
		}
		if(in->mask != 0xF){
			print(".");
			for(k = 0; k < 4; k++)
				if(in->mask & 1<<k)
					print("%c", swiz[k]);
		}
		for(j = 0; j < ops[in->op].nsrc; j++){
			print(", ");
			printsrc(&in->s[j], reads(in));
		}
		print("\n");
	}
}

/*
 * The declarations.
 */

static int
constint(void)
{
	return evalint(expr());
}

static void
vertexstruct(void)
{
	Decl *d;
	Sym *s;
	int type, n;

	if(!gotword("vertex"))
		fatal("struct vertex is the only struct");
	if(row > 0)
		fatal("struct vertex twice");
	want('{');
	while(!got('}')){
		if(gotword("float"))
			type = 0;
		else if(gotword("fix"))
			type = 1;
		else if(gotword("rgba"))
			type = 2;
		else{
			fatal("%s: a field is float, fix or rgba", tokstr());
			return;
		}
		do{
			fields = more(fields, nfield, sizeof *fields);
			d = &fields[nfield];
			memset(d, 0, sizeof *d);
			d->s = newname();
			d->type = type;
			d->off = row;
			n = 0;
			if(got('[')){
				n = constint();
				want(']');
				if(n < 1 || n > 4)
					fatal("%s: 1 to 4 numbers", d->s);
			}
			if(type == 2){
				if(n != 0)
					fatal("%s: a color is one word", d->s);
				d->n = 4;
				row += 4;
			}else{
				d->n = n ? n : 1;
				row += 4*d->n;
			}
			s = addsym(d->s, 0);
			s->readonly = 1;
			s->v = regval(Fin, nfield, type != 2 && n == 0 ? Float : Vec);
			nfield++;
		}while(got(','));
		want(';');
	}
	want(';');
	if(row == 0)
		fatal("struct vertex is empty");
}

static void
argdecl(void)
{
	Decl *d;
	Sym *s;

	if(gettype() != Vec)
		fatal("an arg is a vec");
	do{
		args = more(args, narg, sizeof *args);
		d = &args[narg++];
		memset(d, 0, sizeof *d);
		d->s = newname();
		d->reg = argreg;
		if(got('[')){
			d->size = constint();
			want(']');
			if(d->size < 1 || d->size > Maxreg)
				fatal("%s: 1 to %d vecs", d->s, Maxreg);
		}
		argreg += d->size ? d->size : 1;
		if(argreg > Maxreg)
			fatal("more than %d vecs of args", Maxreg);
		s = addsym(d->s, 0);
		s->readonly = 1;
		s->v = regval(Farg, d->reg, Vec);
		if(d->size){
			s->v.type = Array;
			s->v.i = d->reg;
			s->v.n = d->size;
		}
	}while(got(','));
	want(';');
}

static void
constdecl(void)
{
	Sym *s;
	Val v, e;
	char *name;
	int k, type;

	type = gettype();
	if(type <= Void)
		fatal("const what?");
	do{
		name = newname();
		want('=');
		if(type == Vec && got('{')){
			memset(&v, 0, sizeof v);
			for(k = 0; k < 4; k++){
				e = conv(eval(expr()), Float);
				v.r[k] = e.r[0];
				if(k < 3)
					want(',');
			}
			got(',');
			want('}');
			v.type = Vec;
		}else
			v = conv(eval(expr()), type);
		if(!isconst(&v))
			fatal("%s: not a constant", name);
		v.n = 1;
		s = addsym(name, 0);
		s->readonly = 1;
		s->v = v;
	}while(got(','));
	want(';');
}

static void
enumdecl(void)
{
	Sym *s;
	char *name;
	int i;

	want('{');
	i = 0;
	while(!got('}')){
		name = newname();
		if(got('='))
			i = constint();
		s = addsym(name, 0);
		s->readonly = 1;
		s->v = ival(i++);
		s->v.n = 1;
		if(!got(',') && tok != '}')
			fatal("} expected, not %s", tokstr());
	}
	want(';');
}

static void
funcdecl(int type)
{
	Func *f, **e;
	Node *p, **pe, *q;

	f = grow(nil, sizeof *f);
	memset(f, 0, sizeof *f);
	f->s = newname();
	f->type = type;
	if(lookfunc(f->s) != nil)
		fatal("%s: declared twice", f->s);
	want('(');
	pe = &f->param;
	if(!got(')')){
		do{
			p = node(Ndecl, nil, nil);
			p->type = gettype();
			if(p->type == Void && f->param == nil && tok == ')')
				break;
			if(p->type <= Void)
				fatal("%s: an operand without a type", f->s);
			p->s = newname();
			for(q = f->param; q != nil; q = q->next)
				if(strcmp(q->s, p->s) == 0)
					fatal("%s: declared twice", p->s);
			if(got('[')){
				if(p->type != Vec)
					fatal("%s: only args are arrays", p->s);
				p->type = Array;
				if(tok != ']')
					p->i = constint();
				want(']');
			}
			*pe = p;
			pe = &p->next;
		}while(got(','));
		want(')');
	}
	want('{');
	f->body = block();
	for(e = &funcs; *e != nil; e = &(*e)->next)
		;
	*e = f;
}

static char*
readall(int fd)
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
	return s;
}

/* the results, which every function can set */
static void
results(char *text)
{
	Sym *s;
	char *p, *b;
	int i, n;

	s = addsym("position", 0);
	s->writeonly = 1;
	s->v.type = Vec;
	/* as many outN as are named */
	npass = 0;
	for(p = text; (p = strstr(p, "out")) != nil; p += 3){
		n = 0;
		for(i = 3; digit(p[i]) && n < Maxreg; i++)
			n = 10*n + p[i]-'0';
		if(i > 3 && n < 1000 && n >= npass)
			npass = n+1;
	}
	for(i = 0; i < npass; i++){
		b = grow(nil, 16);
		sprint(b, "out%d", i);
		s = addsym(b, 0);
		s->writeonly = 1;
		s->v.type = Vec;
	}
}

void
main(int argc, char **argv)
{
	Node *n;
	Ref *r;
	int fd, i, j, k, m, t;

	fd = 0;
	if(argc > 2 || argc == 2 && argv[1][0] == '-'){
		fprint(2, "usage: dc [file]\n");
		exits("usage");
	}
	if(argc == 2){
		fname = argv[1];
		fd = open(fname, OREAD);
		if(fd < 0)
			sysfatal("%s: %r", fname);
	}
	in = readall(fd);
	results(in);
	line = 1;
	next();
	while(tok != Teof){
		if(gotword("struct"))
			vertexstruct();
		else if(gotword("arg"))
			argdecl();
		else if(gotword("const"))
			constdecl();
		else if(gotword("enum"))
			enumdecl();
		else if((t = gettype()) >= 0)
			funcdecl(t);
		else
			fatal("%s: not understood here", tokstr());
	}
	line = 0;
	nglobal = frame = nsym;
	if(row == 0)
		fatal("no struct vertex");
	if(lookfunc("vertex") == nil)
		fatal("no function vertex");
	n = node(Ncall, nil, nil);
	n->s = "vertex";
	call(n);
	line = 0;

	/* the results, from where they are */
	for(i = 0; i <= npass; i++){
		r = syms[i].v.r;
		m = 0;
		for(k = 0; k < 4; k++)
			if(r[k].file != Fnone)
				m |= 1<<k;
		if(i == 0 && m != 0xF)
			fatal("position isn't set whole");
		movs(i == 0 ? Fpos : Fout, i == 0 ? 0 : i-1, m, r);
	}
	dropunread();
	joinmovs();
	dropunread();
	loadaddr();
	packtemps();
	for(i = 0; i < ncode; i++)
		for(j = 0; j < ops[code[i].op].nsrc; j++){
			if(code[i].s[j].file == Fconst)
				placeconst(&code[i].s[j], reads(&code[i]));
			if(code[i].s[j].file == Fin)
				fields[code[i].s[j].reg].used = 1;
		}
	printall();
	exits(nil);
}
