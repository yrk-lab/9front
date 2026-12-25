%{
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
	/* tree operations that no token names */
	Nblock	= 1,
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

	/* and a field's */
	Ffloat	= 0,
	Ffix,
	Frgba,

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
static int line;	/* for errors */
static char *in, *word;	/* the text left, and its last word */
static int inln;	/* the line in is on */
static int dtype;	/* of the names being declared */

static Decl *fields, *args;
static int nfield, narg, argreg, row;
static Func *funcs;

static Sym *syms;	/* the globals, then the locals of each call */
static int nsym, nglobal, frame;
static int npass;
static int deep;	/* calls being walked */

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

static Node*	node(int, Node*, Node*);
static Node*	append(Node*, Node*);
static Node*	setnode(Node*, int, Node*);
static Node*	local(char*, Node*);
static int	count(Node*, int);
static void	field(char*, int);
static void	arg(char*, int);
static void	constant(char*, Node*);
static void	enumname(char*, Node*);
static void	function(int, char*, Node*, Node*);
static Node*	param(int, char*);
static void	fatal(char*, ...);
int	yylex(void);
int	yyparse(void);
void	yyerror(char*);
%}

%union
{
	Node	*n;
	char	*s;
	double	f;
	int	i;
}

%token	<s>	Tname
%token	<i>	Tint Ttype
%token	<f>	Tfloat
%token		Tstruct Tenum Targ Tconst Tfix Trgba
%token		Tif Telse Tfor Treturn
%token		Taddeq Tsubeq Tmuleq Tdiveq Tinc Tdec

%right	'?' ':'
%left	Tor
%left	Tand
%left	Teq Tne
%left	'<' '>' Tle Tge
%left	'+' '-'
%left	'*' '/' '%'
%nonassoc	Tthen
%nonassoc	Telse

%type	<n>	params plist param stmts stmt locals dlist dname init
%type	<n>	simple osimple expr oexpr unary primary args elist
%%

prog:
|	prog decl

decl:
	Tstruct Tname '{' fields '}' ';'
	{
		if(strcmp($2, "vertex") != 0)
			fatal("struct vertex is the only struct");
	}
|	Targ Ttype anames ';'
	{
		if($2 != Vec)
			fatal("an arg is a vec");
	}
|	Tconst Ttype { dtype = $2; } knames ';'
|	Tenum '{' enames ocomma '}' ';'
|	Ttype Tname '(' params ')' '{' stmts '}'
	{
		function($1, $2, $4, $7);
	}

ocomma:
|	','

fields:
	ftype fnames ';'
|	fields ftype fnames ';'

ftype:
	Ttype
	{
		if($1 != Float)
			fatal("a field is float, fix or rgba");
		dtype = Ffloat;
	}
|	Tfix	{ dtype = Ffix; }
|	Trgba	{ dtype = Frgba; }

fnames:
	fname
|	fnames ',' fname

fname:
	Tname	{ field($1, 0); }
|	Tname '[' expr ']'	{ field($1, count($3, 4)); }

anames:
	aname
|	anames ',' aname

aname:
	Tname	{ arg($1, 0); }
|	Tname '[' expr ']'	{ arg($1, count($3, Maxreg)); }

knames:
	kname
|	knames ',' kname

kname:
	Tname '=' expr	{ constant($1, $3); }
|	Tname '=' '{' elist ocomma '}'
	{
		$4 = node(Ncall, $4, nil);
		$4->s = "vec";
		constant($1, $4);
	}

enames:
	ename
|	enames ',' ename

ename:
	Tname	{ enumname($1, nil); }
|	Tname '=' expr	{ enumname($1, $3); }

params:
	{ $$ = nil; }
|	Ttype
	{
		if($1 != Void)
			fatal("an operand without a name");
		$$ = nil;
	}
|	plist

plist:
	param
|	plist ',' param	{ $$ = append($1, $3); }

param:
	Ttype Tname	{ $$ = param($1, $2); }
|	Ttype Tname '[' ']'
	{
		if($1 != Vec)
			fatal("%s: only args are arrays", $2);
		$$ = param(Array, $2);
	}
|	Ttype Tname '[' expr ']'
	{
		if($1 != Vec)
			fatal("%s: only args are arrays", $2);
		$$ = param(Array, $2);
		$$->i = count($4, Maxreg);
	}

stmts:
	{ $$ = nil; }
|	stmts stmt	{ $$ = append($1, $2); }

stmt:
	';'	{ $$ = node(Nblock, nil, nil); }
|	'{' stmts '}'	{ $$ = node(Nblock, $2, nil); }
|	locals
|	simple ';'
|	Tif '(' expr ')' stmt %prec Tthen
	{
		$$ = node(Nif, $3, $5);
	}
|	Tif '(' expr ')' stmt Telse stmt
	{
		$$ = node(Nif, $3, $5);
		$$->x = $7;
	}
|	Tfor '(' init oexpr ';' osimple ')' stmt
	{
		$$ = node(Nfor, $3, $4);
		$$->x = $6;
		$$->y = $8;
	}
|	Treturn oexpr ';'	{ $$ = node(Nreturn, $2, nil); }

init:
	osimple ';'
|	locals

locals:
	Ttype { dtype = $1; } dlist ';'
	{
		$$ = node(Nblock, $3, nil);
		$$->i = 1;	/* no scope of its own */
	}

dlist:
	dname
|	dlist ',' dname	{ $$ = append($1, $3); }

dname:
	Tname	{ $$ = local($1, nil); }
|	Tname '=' expr	{ $$ = local($1, $3); }

osimple:
	{ $$ = nil; }
|	simple

simple:
	primary
	{
		if($1->op != Ncall)
			fatal("this does nothing");
	}
|	primary '=' expr	{ $$ = node(Nset, $1, $3); }
|	primary Taddeq expr	{ $$ = setnode($1, '+', $3); }
|	primary Tsubeq expr	{ $$ = setnode($1, '-', $3); }
|	primary Tmuleq expr	{ $$ = setnode($1, '*', $3); }
|	primary Tdiveq expr	{ $$ = setnode($1, '/', $3); }
|	primary Tinc	{ $$ = setnode($1, '+', nil); }
|	primary Tdec	{ $$ = setnode($1, '-', nil); }

oexpr:
	{ $$ = nil; }
|	expr

expr:
	unary
|	expr '*' expr	{ $$ = node('*', $1, $3); }
|	expr '/' expr	{ $$ = node('/', $1, $3); }
|	expr '%' expr	{ $$ = node('%', $1, $3); }
|	expr '+' expr	{ $$ = node('+', $1, $3); }
|	expr '-' expr	{ $$ = node('-', $1, $3); }
|	expr '<' expr	{ $$ = node('<', $1, $3); }
|	expr '>' expr	{ $$ = node('>', $1, $3); }
|	expr Tle expr	{ $$ = node(Tle, $1, $3); }
|	expr Tge expr	{ $$ = node(Tge, $1, $3); }
|	expr Teq expr	{ $$ = node(Teq, $1, $3); }
|	expr Tne expr	{ $$ = node(Tne, $1, $3); }
|	expr Tand expr	{ $$ = node(Tand, $1, $3); }
|	expr Tor expr	{ $$ = node(Tor, $1, $3); }
|	expr '?' expr ':' expr
	{
		$$ = node('?', $1, $3);
		$$->x = $5;
	}

unary:
	primary
|	'+' unary	{ $$ = $2; }
|	'-' unary	{ $$ = node(Nneg, $2, nil); }
|	'!' unary	{ $$ = node('!', $2, nil); }

primary:
	Tint
	{
		$$ = node(Tint, nil, nil);
		$$->i = $1;
	}
|	Tfloat
	{
		$$ = node(Tfloat, nil, nil);
		$$->f = $1;
	}
|	Tname
	{
		$$ = node(Tname, nil, nil);
		$$->s = $1;
	}
|	Tname '(' args ')'
	{
		$$ = node(Ncall, $3, nil);
		$$->s = $1;
	}
|	Ttype '(' args ')'
	{
		$$ = node(Ncall, $3, nil);
		$$->s = types[$1];
	}
|	'(' expr ')'	{ $$ = $2; }
|	primary '[' expr ']'	{ $$ = node(Nindex, $1, $3); }
|	primary '.' Tname
	{
		$$ = node(Npart, $1, nil);
		$$->s = $3;
	}

args:
	{ $$ = nil; }
|	elist

elist:
	expr
|	elist ',' expr	{ $$ = append($1, $3); }

%%

static Val	eval(Node*);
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

static struct
{
	char	*s;
	int	t;
	int	i;
} words[] =
{
	"void", Ttype, Void,
	"int", Ttype, Int,
	"float", Ttype, Float,
	"vec", Ttype, Vec,
	"fix", Tfix, 0,
	"rgba", Trgba, 0,
	"struct", Tstruct, 0,
	"enum", Tenum, 0,
	"arg", Targ, 0,
	"const", Tconst, 0,
	"if", Tif, 0,
	"else", Telse, 0,
	"for", Tfor, 0,
	"return", Treturn, 0,
	"==", Teq, 0,
	"!=", Tne, 0,
	"<=", Tle, 0,
	">=", Tge, 0,
	"&&", Tand, 0,
	"||", Tor, 0,
	"+=", Taddeq, 0,
	"-=", Tsubeq, 0,
	"*=", Tmuleq, 0,
	"/=", Tdiveq, 0,
	"++", Tinc, 0,
	"--", Tdec, 0,
};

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

/* past blanks and comments */
static void
skip(void)
{
	char *e;

	for(;; in++){
		if(in[0] == '/' && in[1] == '/'){
			while(in[1] != 0 && in[1] != '\n')
				in++;
		}else if(in[0] == '/' && in[1] == '*'){
			e = strstr(in+2, "*/");
			if(e == nil)
				fatal("a comment without an end");
			for(; in <= e; in++)
				if(*in == '\n')
					inln++;
		}else if(*in == '\n')
			inln++;
		else if(*in != ' ' && *in != '\t' && *in != '\r')
			break;
	}
}

int
yylex(void)
{
	char *e;
	int i, n;

	line = inln;
	skip();
	line = inln;
	word = in;
	if(*in == 0)
		return 0;
	if(digit(*in) || *in == '.' && digit(in[1])){
		yylval.i = strtol(in, &e, 0);
		i = Tint;
		if(*e == '.' || *e == 'e' || *e == 'E'){
			yylval.f = strtod(in, &e);
			i = Tfloat;
			if(*e == 'f')
				e++;
		}
		in = e;
		if(alpha(*in) || digit(*in) || *in == '.')
			fatal("a number not understood");
		return i;
	}
	for(n = 0; alpha(in[n]) || digit(in[n]); n++)
		;
	for(i = 0; i < nelem(words); i++)
		if(strlen(words[i].s) == (n ? n : 2) && strncmp(in, words[i].s, n ? n : 2) == 0){
			in += n ? n : 2;
			yylval.i = words[i].i;
			return words[i].t;
		}
	if(n == 0)
		return *in++ & 0xFF;
	yylval.s = grow(nil, n+1);
	memmove(yylval.s, in, n);
	yylval.s[n] = 0;
	in += n;
	return Tname;
}

void
yyerror(char*)
{
	if(*word == 0)
		fatal("the end comes too early");
	fatal("%.*s: not understood here", (int)(in-word), word);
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

static Node*
append(Node *l, Node *n)
{
	Node *e;

	if(l == nil)
		return n;
	for(e = l; e->next != nil; e = e->next)
		;
	e->next = n;
	return l;
}

/* n op= v, or by 1 if v is nil; p.yz starts from p, whose y goes to y */
static Node*
setnode(Node *n, int op, Node *v)
{
	Node *was;

	if(v == nil){
		v = node(Tint, nil, nil);
		v->i = 1;
	}
	was = n;
	if(n->op == Npart && n->s[1] != 0)
		was = n->l;
	return node(Nset, n, node(op, was, v));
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

	/* nothing to do, or less */
	if(op == Iadd && allk(b->r, m, 0) || op == Imul && allk(b->r, m, 1))
		return *a;
	if(op == Iadd && allk(a->r, m, 0) || op == Imul && allk(a->r, m, 1))
		return *b;
	if(op == Imad && allk(c->r, m, 0))
		return emit(Imul, type, a, b, nil);
	if(op == Imad && allk(a->r, m, 1))
		return emit(Iadd, type, b, c, nil);
	if(op == Imad && allk(b->r, m, 1))
		return emit(Iadd, type, a, c, nil);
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
	for(s = f->body; s != nil; s = s->next){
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

/* a product added to something is one instruction */
static Val
sum(Node *n)
{
	Node *p, *o;
	Val a, b, c;
	int sub;

	sub = n->op == '-';
	p = n->l;
	o = n->r;
	if(p->op != '*' && o->op == '*'){
		p = n->r;
		o = n->l;
	}
	if(p->op == '*'){
		a = eval(p->l);
		b = eval(p->r);
		c = eval(o);
		line = n->line;
		if(sub && p == n->r)
			a = negate(a);
		else if(sub)
			c = negate(c);
		if(a.type != Int || b.type != Int)
			return arith(Imad, a, b, c);
		a = ival(a.i*b.i);
	}else{
		a = eval(n->l);
		c = eval(n->r);
		line = n->line;
		if(sub)
			c = negate(c);
	}
	if(a.type == Int && c.type == Int)
		return ival(a.i+c.i);
	return arith(Iadd, a, c, c);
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
 * Where an index is needed and addr doesn't have it, put it there, in
 * place of the one not used for longest: an instruction has three at most.
 */
static void
loadaddr(void)
{
	Ins *old, in, *o;
	Src *s;
	Ref r[4];
	int has[4], used[4], nold, i, j, k;

	old = code;
	nold = ncode;
	code = nil;
	ncode = 0;
	memset(has, 0, sizeof has);
	memset(used, 0, sizeof used);
	for(i = 0; i < nold; i++){
		o = &old[i];
		for(j = 0; j < ops[o->op].nsrc; j++)
			for(k = 0; k < 4; k++)
				if(has[k] != 0 && has[k] == o->s[j].rel)
					used[k] = i+1;
		for(s = o->s; s < o->s + ops[o->op].nsrc; s++){
			if(s->rel == 0)
				continue;
			for(k = 0; k < 4 && has[k] != s->rel; k++)
				;
			if(k == 4){
				k = 0;
				for(j = 1; j < 4; j++)
					if(used[j] < used[k])
						k = j;
				has[k] = s->rel;
				used[k] = i+1;
				memset(&in, 0, sizeof in);
				in.op = Imov;
				in.file = Faddr;
				in.mask = 1<<k;
				for(j = 0; j < 4; j++)
					r[j] = indexes[s->rel-1];
				setsrc(&in.s[0], r, in.mask);
				addins(&in);
			}
			s->rel = -(k+1);
		}
		addins(o);
	}
	free(old);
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
	double v[4];
	int i, j, k, c, has;

	for(i = 0;; i++){
		if(i == nkonst){
			konst = more(konst, nkonst, sizeof *konst);
			kset = more(kset, nkonst, sizeof *kset);
			kset[nkonst++] = 0;
		}
		memmove(v, konst[i], sizeof v);
		has = kset[i];
		for(k = 0; k < 4; k++){
			if((reads & 1<<k) == 0)
				continue;
			for(c = 0; c < 4; c++)
				if((has & 1<<c) && v[c] == s->k[k])
					break;
			/* else its own place if it can be */
			for(j = 0; c == 4 && j < 4; j++)
				if((has & 1<<((k+j)&3)) == 0)
					c = (k+j)&3;
			if(c == 4)
				break;
			v[c] = s->k[k];
			has |= 1<<c;
			s->o[k] = c;
		}
		if(k == 4)
			break;
	}
	memmove(konst[i], v, sizeof v);
	kset[i] = has;
	s->reg = i;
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
			x = 0;
			if((kset[i] & 1<<k) && konst[i][k] != 0)	/* not -0 */
				x = konst[i][k];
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

/* s, if a program may use it */
static char*
newname(char *s)
{
	int i;

	for(i = 0; i < Nop; i++)
		if(strcmp(s, ops[i].name) == 0)
			fatal("%s: a function that is there already", s);
	if(s[0] == '_' || strcmp(s, "position") == 0 || strcmp(s, "addr") == 0
	|| strcmp(s, "out") == 0 || outnum(s) >= 0)
		fatal("%s: a name with a meaning of its own", s);
	return s;
}

/* a global that doesn't change */
static void
global(char *s, Val v)
{
	Sym *y;

	y = addsym(newname(s), 0);
	y->readonly = 1;
	y->v = v;
}

/* how many, in brackets */
static int
count(Node *n, int max)
{
	int i;

	i = evalint(n);
	if(i < 1 || i > max)
		fatal("[%d]: 1 to %d", i, max);
	return i;
}

static void
field(char *s, int n)
{
	Decl *d;

	if(dtype == Frgba && n != 0)
		fatal("%s: a color is one word", s);
	global(s, regval(Fin, nfield, dtype != Frgba && n == 0 ? Float : Vec));
	fields = more(fields, nfield, sizeof *fields);
	d = &fields[nfield++];
	memset(d, 0, sizeof *d);
	d->s = s;
	d->type = dtype;
	d->off = row;
	d->n = n ? n : 1;
	row += 4*d->n;
}

static void
arg(char *s, int n)
{
	Decl *d;
	Val v;

	v = regval(Farg, argreg, Vec);
	if(n){
		v.type = Array;
		v.i = argreg;
		v.n = n;
	}
	global(s, v);
	args = more(args, narg, sizeof *args);
	d = &args[narg++];
	memset(d, 0, sizeof *d);
	d->s = s;
	d->reg = argreg;
	d->size = n;
	argreg += n ? n : 1;
	if(argreg > Maxreg)
		fatal("more than %d vecs of args", Maxreg);
}

static void
constant(char *s, Node *n)
{
	Val v;
	int k;

	v = conv(eval(n), dtype);
	for(k = 0; k < 4; k++)
		if(v.type != Int && v.r[k].file != Fconst)
			fatal("%s: not a constant", s);
	v.n = 1;
	global(s, v);
}

static void
enumname(char *s, Node *n)
{
	static int i;
	Val v;

	if(n != nil)
		i = evalint(n);
	v = ival(i++);
	v.n = 1;
	global(s, v);
}

static Node*
local(char *s, Node *v)
{
	Node *n;

	if(dtype == Void)
		fatal("%s: a void variable", s);
	n = node(Ndecl, v, nil);
	n->type = dtype;
	n->s = newname(s);
	return n;
}

static Node*
param(int type, char *s)
{
	dtype = type;
	return local(s, nil);
}

static void
function(int type, char *s, Node *params, Node *body)
{
	Func *f;
	Node *p, *q;

	if(lookfunc(s) != nil)
		fatal("%s: declared twice", s);
	for(p = params; p != nil; p = p->next)
		for(q = p->next; q != nil; q = q->next)
			if(strcmp(p->s, q->s) == 0)
				fatal("%s: declared twice", p->s);
	f = grow(nil, sizeof *f);
	f->s = newname(s);
	f->type = type;
	f->param = params;
	f->body = body;
	f->next = funcs;
	funcs = f;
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
	int fd, i, j, k, m;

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
	inln = 1;
	yyparse();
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
