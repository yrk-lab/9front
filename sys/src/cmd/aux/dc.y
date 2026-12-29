%{
#include <u.h>
#include <libc.h>

/*
 * dc: turns a program in a small language like C into the text that da
 * takes.
 *	dc [file] | da > out
 *
 * The text is read into a tree, and the tree is walked as it would run,
 * once for each part: calls are entered, loops of a known count gone
 * round, and both sides of an if. What is walked over becomes
 * instructions, each writing a register nothing else writes, so a value
 * is only where it is found: four numbers, each a Ref. Then the
 * instructions are joined, dropped where nothing reads them, and given
 * as few registers as will do.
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
	Nbreak,
	Ncontinue,
	Ncall,
	Nindex,
	Npart,
	Nneg,

	/* types */
	Void	= 0,
	Int,
	Float,
	Vec,
	Source,
	Array,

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
	Maxguess	= 256,	/* and round one that the running program may leave */
	Maxarray	= 4096,	/* a local one */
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
	int	of;	/* an array's */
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
	int	i;	/* an Int; a Source's number; an Array's first */
	int	n;	/* how many an Array has */
	int	of;	/* an Array's: a type, its things in syms[i..i+n); 0: args */
	Ref	r[4];
};

typedef struct Sym Sym;
struct Sym
{
	char	*s;
	int	writeonly;
	int	readonly;
	int	part;	/* of the program: 0 both, or 1 + the only one that has it */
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
	int	source;	/* Itex's and Itxl's */
	Src	s[Maxsrc];
	int	gone;
	int	next;	/* 1 + the one before it with the same hash */
};

enum
{
	Near	= 512,	/* instructions back that a result is taken from again */
};

enum
{
	Imov, Iadd, Imul, Imad, Idp3, Idp4, Imin, Imax, Icmp, Iflr, Ifrc,
	Ircp, Irsq, Ilg2, Iex2, Itex, Ikil, Iddx, Iddy, Itxl, Nop,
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
[Itex]	"tex", 1, 3,	/* and a source */
[Ikil]	"kil", 1, 15,
[Iddx]	"ddx", 1, 0,
[Iddy]	"ddy", 1, 0,
[Itxl]	"txl", 1, 7,	/* and a source */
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
static char **sources;
static int nsource;
static Func *funcs;

static Sym *syms;	/* the globals, then the locals of each call */
static int nsym, nglobal, frame;
static int npass;
static int deep;	/* calls being walked */

/* where the walk is, as conditions */
static Cond path;	/* that it comes here, below the ifs around it */
static Cond returned, broken, continued;	/* that it left, since the last if */

/* the part being made: 0 vertex, 1 pixel */
static int part;
static char *partname[] = { "vertex", "pixel" };
static Ins *code;
static int ncode;
static int made[4096];	/* 1 + the last one with each hash */
static int ntemp;
static Ref *indexes;
static int nindex;
static struct { Ref r[4]; int mask, reg; } *seen;	/* operands made */
static int nseen;
static double (*konst)[4];
static int (*kset);
static int nkonst;

static char *types[] = { "void", "int", "float", "vec", "source", "array" };
static char *swiz = "xyzw";

static Node*	node(int, Node*, Node*);
static Node*	append(Node*, Node*);
static Node*	setnode(Node*, int, Node*);
static Node*	local(char*, Node*);
static Node*	localarray(char*, Node*);
static void	globals(int, Node*);
static int	count(Node*, int);
static void	field(char*, int);
static void	arg(char*, int);
static void	constant(char*, Node*);
static void	enumname(char*, Node*);
static void	function(int, char*, Node*, Node*);
static Node*	param(int, char*);
static Node*	arrayparam(int, char*, Node*);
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
%token		Tif Telse Tfor Treturn Tbreak Tcontinue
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

%type	<n>	gnames gname params plist param stmts stmt locals dlist dname init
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
|	Ttype gnames ';'	{ globals($1, $2); }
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

gnames:
	gname
|	gnames ',' gname	{ $$ = append($1, $3); }

gname:
	Tname	{ $$ = param(Float, $1); }
|	Tname '[' expr ']'
	{
		$$ = param(Float, $1);
		$$->i = count($3, Maxarray);
	}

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
|	Ttype Tname '[' ']'	{ $$ = arrayparam($1, $2, nil); }
|	Ttype Tname '[' expr ']'	{ $$ = arrayparam($1, $2, $4); }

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
|	Tbreak ';'	{ $$ = node(Nbreak, nil, nil); }
|	Tcontinue ';'	{ $$ = node(Ncontinue, nil, nil); }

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
|	Tname '[' expr ']'	{ $$ = localarray($1, $3); }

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
static Cond	less(Val, Val);
static Val	choose(Cond, Val, Val);
static void	walk(Node*);
static void	walklist(Node*);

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
	"source", Ttype, Source,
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
	"break", Tbreak, 0,
	"continue", Tcontinue, 0,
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

/* where in made: alike for those that emit takes for the same */
static int*
hash(Ins *in)
{
	uint h;
	int i;

	h = in->op*31 + in->mask*7 + in->source;
	for(i = 0; i < Maxsrc; i++)
		if(in->s[i].file != Fconst)
			h = h*1000003 + in->s[i].file + in->s[i].reg*8;
	return &made[(h ^ h>>12) % nelem(made)];
}

static void
addins(Ins *in)
{
	int *h;

	if(ncode >= Maxins)
		fatal("more than %d instructions", Maxins);
	code = more(code, ncode, sizeof *code);
	h = hash(in);
	in->next = *h;
	code[ncode++] = *in;
	*h = ncode;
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
	case Iddx:
	case Iddy:	x = 0; break;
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

/* the value of op over a, b and c; of tex and txl, from source b->i */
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
	if(op == Itex || op == Itxl)
		in.source = b->i;
	for(i = 0; i < n; i++)
		operand(&in.s[i], x[i]->r, m);
	/* made before? If long ago, it would hold a register all the while */
	for(j = *hash(&in)-1; j >= 0; j = code[j].next-1){
		if(j < ncode-Near){
			j = -1;
			break;
		}
		o = &code[j];
		if(o->op != op || o->file != Ftemp || o->mask != mask || o->source != in.source)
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
	if(type != Float && type != Vec || v.type != Float && v.type != Int)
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

/* v as an int, if it is one or a constant equal to one: 0 if not */
static int
isint(Val *v)
{
	if(v->type == Int)
		return 1;
	if(v->type != Float || v->r[0].file != Fconst || v->r[0].k != floor(v->r[0].k)
	|| v->r[0].k > 1<<30 || v->r[0].k < -(1<<30))
		return 0;
	*v = ival(v->r[0].k);
	return 1;
}

static int
evalint(Node *n)
{
	Val v;

	v = eval(n);
	if(!isint(&v))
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
	if(isint(&a))
		return a.i;
	if(a.type != Float)
		fatal("%s as an index", types[a.type]);
	*run = a;
	return 0;
}

/* the i'th thing of array a */
static Val
element(Val *a, int i)
{
	if(a->of)
		return syms[a->i+i].v;
	return regval(Farg, a->i+i, Vec);
}

/* the arg i after the one that run picks */
static Val
pickarg(Val *a, int i, Val run)
{
	Val v;
	int k;

	if(run.r[0].rel)	/* picked by a number itself */
		run = emit(Imov, Float, &run, nil, nil);
	for(k = 0; k < nindex; k++)
		if(sameref(&indexes[k], &run.r[0]))
			break;
	if(k == nindex){
		indexes = more(indexes, nindex, sizeof *indexes);
		indexes[nindex++] = run.r[0];
	}
	v = regval(Farg, a->i+i, Vec);
	for(i = 0; i < 4; i++)
		v.r[i].rel = k+1;
	return v;
}

/* the i'th number of vec v */
static Val
number(Val v, int i)
{
	int k;

	v.type = Float;
	for(k = 0; k < 4; k++)
		v.r[k] = v.r[i];
	return v;
}

static Val
evalindex(Node *n)
{
	Val a, v, run;
	Cond c;
	int i, k, size;

	a = eval(n->l);
	if(a.type != Vec && a.type != Array)
		fatal("%s has no [index]", types[a.type]);
	size = a.type == Vec ? 4 : a.n;
	i = splitindex(n->r, &run);
	line = n->line;
	if(run.type == Void){
		if(i < 0 || i >= size)
			fatal("[%d]: there are 0 to %d", i, size-1);
		if(a.type == Vec)
			v = number(a, i < 0 ? 0 : i & 3);
		else
			v = element(&a, i);
		return v;
	}
	if(a.type == Array && a.of == 0 && part == 0){
		if(i < 0 || i >= size)
			fatal("[%d]: there are 0 to %d", i, size-1);
		return pickarg(&a, i, run);
	}
	/* one after the other, until the index is less */
	if(a.type == Array && a.of == Source)
		fatal("a source is picked by a number known beforehand");
	run = arith(Iadd, run, ival(i), run);
	v = a.type == Vec ? number(a, 0) : element(&a, 0);
	for(k = 1; k < size; k++){
		c = less(run, ival(k));
		v = choose(c, v, a.type == Vec ? number(a, k) : element(&a, k));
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
known(int yes)
{
	Cond c;

	memset(&c, 0, sizeof c);
	c.known = 1;
	c.yes = yes;
	return c;
}

static Cond
less(Val a, Val b)
{
	Cond c;

	if(a.type == Int && b.type == Int)
		return known(a.i < b.i);
	memset(&c, 0, sizeof c);
	if(a.type == Vec || b.type == Vec)
		fatal("a vec in a comparison");
	a = arith(Iadd, a, conv(negate(conv(b, Float)), Float), a);
	c.r = a.r[0];
	if(c.r.file == Fnone)
		fatal("read before it is set");
	if(c.r.file == Fconst)
		return known(c.r.k < 0);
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

	if(c.known)
		return c.yes ? a : b;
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

/* tex(at, source), or txl */
static Val
calltex(Node *n, int op)
{
	Val at, s;

	if(part == 0 && op == Itex)
		fatal("tex: only the pixel part has it");
	if(n->l == nil || n->l->next == nil || n->l->next->next != nil)
		fatal("%s takes 2 operands", n->s);
	at = eval(n->l);
	s = eval(n->l->next);
	line = n->line;
	if(at.type != Vec || s.type != Source)
		fatal("%s(%s, %s): takes a vec and a source", n->s, types[at.type], types[s.type]);
	return emit(op, Vec, &at, &s, nil);
}

/* kil(v), where the walk is under a condition only if that is true */
static void
callkil(Node *n)
{
	Val v;
	Ins in;

	if(part == 0)
		fatal("kil: only the pixel part has it");
	if(n->l == nil || n->l->next != nil)
		fatal("kil takes 1 operand");
	v = eval(n->l);
	line = n->line;
	if(v.type != Vec)
		v = conv(v, Float);
	if(!path.known){
		if(allk(v.r, 0xF, v.r[0].k) && v.r[0].k < 0){
			v.type = Float;
			v.r[0] = below(path);
			v = number(v, 0);
		}else
			v = choose(path, v, kval(0));
	}
	memset(&in, 0, sizeof in);
	in.op = Ikil;
	operand(&in.s[0], v.r, 0xF);
	addins(&in);
}

static Val
call(Node *n)
{
	Val v[4], r;
	Node *a, *p;
	Func *f;
	Cond oret, obrk, ocont;
	int i, k, op, oframe, osym, base, ret;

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
	if(strcmp(n->s, "tex") == 0)
		return calltex(n, Itex);
	if(strcmp(n->s, "txl") == 0)
		return calltex(n, Itxl);
	if(strcmp(n->s, "kil") == 0)
		fatal("kil gives nothing");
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
			if(part == 0 && (op == Iddx || op == Iddy))
				fatal("%s: only the pixel part has it", n->s);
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
				fatal("%s: not an array, or too short", p->s);
			if((r.of ? r.of : Vec) != p->of)
				fatal("%s: an array of another type", p->s);
		}else if(p->type == Source){
			if(r.type != Source)
				fatal("%s: not a source", p->s);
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
		syms[i].readonly = p->type == Array || p->type == Source;
		i++;
	}
	/* what it returns is set like a variable */
	ret = nsym;
	addsym("return", nsym)->v.type = f->type;
	oret = returned;
	obrk = broken;
	ocont = continued;
	returned = broken = continued = known(0);
	walklist(f->body);
	r = syms[ret].v;
	if(r.type == Float && r.r[0].file == Fnone || r.type == Int && r.n == 0)
		fatal("%s: returns nothing", f->s);
	returned = oret;
	broken = obrk;
	continued = ocont;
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
		if(s->part && s->part != 1+part)
			fatal("%s: only the %s part has it", n->s, partname[s->part-1]);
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

/* set the numbers in mask of s's vec, or all of what it is */
static void
set(Sym *s, int mask, Val v)
{
	int k;

	if(s->v.type != Vec){
		s->v = conv(v, s->v.type);
		s->v.n = 1;	/* an int is set */
		return;
	}
	v = conv(v, (mask & (mask-1)) == 0 ? Float : Vec);
	for(k = 0; k < 4; k++)
		if(mask & 1<<k)
			s->v.r[k] = v.r[k];
}

/* what is set of a vec: those named after a dot, or in brackets; 0 and *run if that runs */
static int
partsof(Node *l, Val *run)
{
	int k, n, m, o[4];

	if(l->op == Npart){
		n = order(l->s, o);
		m = 1<<o[0];
		for(k = 1; k < n; k++){
			if(o[k] <= o[k-1])
				fatal(".%s: what is set is in the order x, y, z and w", l->s);
			m |= 1<<o[k];
		}
		return m;
	}
	n = splitindex(l->r, run);
	if(run->type != Void){
		*run = arith(Iadd, *run, ival(n), *run);
		return 0;
	}
	if(n < 0 || n > 3)
		fatal("[%d]: a vec has 0 to 3", n);
	return 1<<n;
}

/* v to s, or to the numbers of it that l says */
static void
setparts(Sym *s, Node *l, Val v)
{
	Val run, was;
	Cond c;
	int m, k;

	if(l == nil){
		set(s, 0xF, v);
		return;
	}
	if(s->v.type != Vec)
		fatal("%s has no parts", types[s->v.type]);
	m = partsof(l, &run);
	if(m != 0){
		set(s, m, v);
		return;
	}
	for(k = 0; k < 4; k++){
		was = number(s->v, k);
		if(was.r[0].file == Fnone)
			continue;
		c = join(1, not(less(run, ival(k))), less(run, ival(k+1)));
		set(s, 1<<k, choose(c, v, was));
	}
}

static void
assign(Node *l, Val v)
{
	Node *n, *in, *sub;	/* n[in], or n; sub is the vec's numbers */
	Sym *s, *e;
	Val a, run, was, one;
	Cond c;
	int i, k;

	sub = nil;
	in = nil;
	n = l;
	if(n->op == Npart){
		sub = n;
		n = n->l;
	}
	if(n->op == Nindex){
		in = n;
		n = n->l;
		if(n->op == Nindex && sub == nil){
			sub = in;
			in = n;
			n = n->l;
		}
	}
	if(n->op != Tname)
		fatal("this can't be set");
	if((s = look(n->s)) == nil)
		fatal("%s: not declared", n->s);
	if(s->part && s->part != 1+part)
		fatal("%s: only the %s part has it", n->s, partname[s->part-1]);
	a = s->v;
	if(a.type != Array){
		if(s->readonly)
			fatal("%s: can't be set", n->s);
		if(in != nil && sub != nil)
			fatal("this can't be set");
		if(in != nil)
			sub = in;
		setparts(s, sub, v);
		return;
	}
	if(a.of == 0 || a.of == Source || in == nil)
		fatal("%s: can't be set", n->s);
	i = splitindex(in->r, &run);
	if(run.type == Void){
		if(i < 0 || i >= a.n)
			fatal("[%d]: there are 0 to %d", i, a.n-1);
		setparts(&syms[a.i+i], sub, v);
		return;
	}
	/* any of them may be the one */
	run = arith(Iadd, run, ival(i), run);
	for(i = 0; i < a.n; i++){
		e = &syms[a.i+i];
		was = e->v;
		setparts(e, sub, v);
		c = join(1, not(less(run, ival(i))), less(run, ival(i+1)));
		if(was.type == Float){
			if(was.r[0].file != Fnone)
				e->v = choose(c, e->v, was);
			continue;
		}
		for(k = 0; k < 4; k++){
			if(was.r[k].file == Fnone || sameref(&was.r[k], &e->v.r[k]))
				continue;
			one = choose(c, number(e->v, k), number(was, k));
			e->v.r[k] = one.r[0];
		}
	}
}

/* both sides ran: c chooses where they left something different */
static void
merge(Cond c, Val *yes, Val *no, int n)
{
	Val a, b, v;
	int i, k, m;

	for(i = 0; i < n; i++){
		syms[i].v = yes[i];
		if(yes[i].type != Int && yes[i].type != Float && yes[i].type != Vec)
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

static int from;	/* where the block's names begin */
static int inloop;

static Cond
left(void)
{
	return join(0, returned, join(0, broken, continued));
}

/* was, or what it was after a branch that c chose */
static Cond
after(Cond was, Cond c, Cond yes, Cond no)
{
	return join(0, was, join(0, join(1, c, yes), join(1, not(c), no)));
}

/* both, and what each leaves where c or not c is true */
static void
branch(Cond c, Node *yesside, Node *noside)
{
	Val *yes, *no;
	Cond opath, r, b, t, yr, yb, yt;
	int i, n, ofrom;

	n = nsym;
	yes = grow(nil, 2*(n+1)*sizeof(Val));
	no = yes + n+1;
	for(i = 0; i < n; i++)
		no[i] = syms[i].v;
	ofrom = from;
	from = n;
	opath = path;
	r = returned;
	b = broken;
	t = continued;

	path = join(1, opath, c);
	returned = broken = continued = known(0);
	walklist(yesside);
	nsym = n;
	for(i = 0; i < n; i++){
		yes[i] = syms[i].v;
		syms[i].v = no[i];
	}
	yr = returned;
	yb = broken;
	yt = continued;

	path = join(1, opath, not(c));
	returned = broken = continued = known(0);
	walklist(noside);
	nsym = n;
	for(i = 0; i < n; i++)
		no[i] = syms[i].v;

	path = opath;
	from = ofrom;
	merge(c, yes, no, n);
	free(yes);
	returned = after(r, c, yr, returned);
	broken = after(b, c, yb, broken);
	continued = after(t, c, yt, continued);
}

/* one after the other, as far as it isn't left */
static void
walklist(Node *s)
{
	Cond c;

	for(; s != nil; s = s->next){
		c = left();
		if(c.known && c.yes)
			break;
		if(!c.known){
			branch(not(c), s, nil);
			break;
		}
		walk(s);
	}
}

static void
walkfor(Node *n)
{
	Cond c, obrk, ocont;
	int i, guess, nsave, ofrom;

	nsave = nsym;
	ofrom = from;
	from = nsym;
	obrk = broken;
	ocont = continued;
	broken = continued = known(0);
	inloop++;
	if(n->l != nil)
		walk(n->l);
	guess = 0;
	for(i = 0;; i++){
		if(i > Maxturn)
			fatal("a loop of more than %d turns", Maxturn);
		if(n->r != nil){
			c = cond(n->r);
			line = n->line;
			if(!c.known && guess++ > Maxguess)
				fatal("a loop whose count isn't known beforehand");
			broken = join(0, broken, not(c));
		}
		c = left();
		if(c.known && c.yes)
			break;
		if(c.known)
			walk(n->y);
		else
			branch(not(c), n->y, nil);
		continued = known(0);
		if(broken.known && broken.yes || returned.known && returned.yes)
			break;
		if(n->x != nil)
			walk(n->x);
	}
	inloop--;
	broken = obrk;
	continued = ocont;
	from = ofrom;
	nsym = nsave;
}

static void
walk(Node *n)
{
	Node *s;
	Cond c;
	Val v;
	Sym *y;
	int i, nsave, ofrom;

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
		walklist(n->l);
		from = ofrom;
		nsym = nsave;
		break;
	case Ndecl:
		memset(&v, 0, sizeof v);
		v.type = n->type;
		if(n->type == Array){
			v.of = n->of;
			v.n = n->i;
			v.i = nsym+1;
		}
		if(n->l != nil){
			v = conv(eval(n->l), n->type);
			v.n = 1;
		}
		line = n->line;
		y = addsym(n->s, from > frame ? from : frame);
		y->v = v;
		if(n->type == Array)
			for(i = 0; i < n->i; i++)
				addsym("", nsym)->v.type = n->of;
		break;
	case Nset:
		v = eval(n->r);
		line = n->line;
		assign(n->l, v);
		break;
	case Ncall:
		if(strcmp(n->s, "kil") == 0)
			callkil(n);
		else
			call(n);
		break;
	case Nreturn:
		for(i = nsym-1; strcmp(syms[i].s, "return") != 0; i--)
			;
		if((n->l == nil) != (syms[i].v.type == Void))
			fatal("return: with a value in a void function, or without");
		if(n->l != nil){
			v = conv(eval(n->l), syms[i].v.type);
			v.n = 1;
			syms[i].v = v;
		}
		returned = known(1);
		break;
	case Nbreak:
	case Ncontinue:
		if(!inloop)
			fatal("break or continue outside a loop");
		if(n->op == Nbreak)
			broken = known(1);
		else
			continued = known(1);
		break;
	case Nif:
		c = cond(n->l);
		if(c.known){
			if(c.yes)
				walk(n->r);
			else if(n->x != nil)
				walk(n->x);
			break;
		}
		branch(c, n->r, n->x);
		break;
	case Nfor:
		walkfor(n);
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

/* a mov that puts each number where it was */
static int
straight(Ins *in)
{
	int k;

	for(k = 0; k < 4; k++)
		if((in->mask & 1<<k) && in->s[0].o[k] != k)
			return 0;
	return 1;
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
		k = code[def[t]].op;
		if((k == Itex || k == Itxl) && !straight(in))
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
		if(part == 0)
			print("%s", fields[s->reg].s);
		else
			print("in%d", s->reg);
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
printdecls(void)
{
	static char *ftypes[] = { "f32", "fix", "rgba" };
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
	for(i = 0; i < nsource; i++)
		print("source %s\n", sources[i]);
}

static void
printpart(int p, Ins *in, int n)
{
	int i, j, k;

	part = p;
	print("\n%s\n", partname[part]);
	for(i = 0; i < n; i++, in++){
		print("\t%s ", ops[in->op].name);
		if(in->op == Ikil){
			printsrc(&in->s[0], reads(in));
			print("\n");
			continue;
		}
		switch(in->file){
		case Fpos:
			print("position");
			break;
		case Fout:
			if(part == 0)
				print("out%d", in->reg);
			else
				print("out");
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
		if(in->op == Itex || in->op == Itxl)
			print(", %s", sources[in->source]);
		print("\n");
	}
}

/*
 * The declarations.
 */

/* the N of a name like outN, or -1 */
static int
numbered(char *s, char *name)
{
	int n;

	n = strlen(name);
	if(strncmp(s, name, n) != 0 || !digit(s[n]))
		return -1;
	s += n;
	for(n = 0; digit(*s); s++)
		if((n = 10*n + *s-'0') >= Maxreg)
			return -1;
	return alpha(*s) ? -1 : n;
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
	|| strcmp(s, "out") == 0 || strcmp(s, "return") == 0
	|| numbered(s, "out") >= 0 || numbered(s, "in") >= 0)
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

static char*
newsource(char *s)
{
	sources = more(sources, nsource, sizeof *sources);
	sources[nsource++] = s;
	return s;
}

/* source s, or s[n] */
static void
source(char *s, int n)
{
	Val v, a;
	char *b;
	int i;

	memset(&v, 0, sizeof v);
	v.type = Source;
	v.i = nsource;
	if(n == 0){
		global(newsource(s), v);
		return;
	}
	memset(&a, 0, sizeof a);
	a.type = Array;
	a.of = Source;
	a.n = n;
	a.i = nsym+1;
	global(s, a);
	for(i = 0; i < n; i++){
		b = grow(nil, strlen(s)+16);
		sprint(b, "%s_%d", s, i);
		v.i = nsource;
		addsym("", nsym)->v = v;
		newsource(b);
	}
}

/* sources, or variables that a part's functions share */
static void
globals(int type, Node *n)
{
	Val v;
	Sym *y;

	for(; n != nil; n = n->next){
		line = n->line;
		if(type == Source){
			source(n->s, n->i);
			continue;
		}
		if(type != Float && type != Vec)
			fatal("%s: %s outside a function", n->s, types[type]);
		y = addsym(n->s, 0);
		y->v.type = type;
		if(n->i == 0)
			continue;
		memset(&v, 0, sizeof v);
		v.type = Array;
		v.of = type;
		v.n = n->i;
		v.i = nsym;
		y->v = v;
		for(v.i = 0; v.i < v.n; v.i++)
			addsym("", nsym)->v.type = type;
	}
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

	if(dtype == Void || dtype == Source)
		fatal("%s: a %s variable", s, types[dtype]);
	n = node(Ndecl, v, nil);
	n->type = dtype;
	n->s = newname(s);
	return n;
}

/* s[n], in a function */
static Node*
localarray(char *s, Node *n)
{
	Node *d;

	if(dtype != Float && dtype != Vec)
		fatal("%s: an array of %s", s, types[dtype]);
	d = local(s, nil);
	d->of = dtype;
	d->type = Array;
	d->i = count(n, Maxarray);
	return d;
}

static Node*
param(int type, char *s)
{
	Node *n;

	if(type == Void)
		fatal("%s: a void variable", s);
	n = node(Ndecl, nil, nil);
	n->type = type;
	n->s = newname(s);
	return n;
}

/* s[], or s[n] if n isn't nil */
static Node*
arrayparam(int type, char *s, Node *n)
{
	Node *d;

	if(type == Int)
		fatal("%s: an array of int", s);
	d = param(type, s);
	d->of = type;
	d->type = Array;
	if(n != nil)
		d->i = count(n, Maxreg);
	return d;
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

/* what the parts give and take */
static Sym*
reserved(char *s, Val v, int part, int writeonly)
{
	Sym *y;

	y = addsym(s, 0);
	y->v = v;
	y->part = 1+part;
	y->writeonly = writeonly;
	y->readonly = !writeonly;
	return y;
}

static char*
withnum(char *s, int i)
{
	char *b;

	b = grow(nil, strlen(s)+16);
	sprint(b, "%s%d", s, i);
	return b;
}

/*
 * The results and what is passed on, which every function sees:
 * position, the outN, the pixel part's out, the inN
 */
static void
results(char *text)
{
	Val none;
	char *p;
	int i, n;

	/* as many as are named */
	npass = 0;
	for(p = text; *p != 0; p++){
		if(p > text && (alpha(p[-1]) || digit(p[-1])))
			continue;
		n = numbered(p, "out");
		if(n < 0)
			n = numbered(p, "in");
		if(n < 1000 && n >= npass)
			npass = n+1;
	}
	memset(&none, 0, sizeof none);
	none.type = Vec;
	reserved("position", none, 0, 1);
	for(i = 0; i < npass; i++)
		reserved(withnum("out", i), none, 0, 1);
	reserved("out", none, 1, 1);
	for(i = 0; i < npass; i++)
		reserved(withnum("in", i), regval(Fin, i, Vec), 1, 0);
}

/* the numbers of the i'th result, put where it belongs; all have to be if whole */
static void
result(int i, int file, int reg, int whole)
{
	Ref *r;
	int k, m;

	r = syms[i].v.r;
	m = 0;
	for(k = 0; k < 4; k++)
		if(r[k].file != Fnone)
			m |= 1<<k;
	if(whole && m != 0xF)
		fatal("%s isn't set whole", syms[i].s);
	movs(file, reg, m, r);
}

/* make part p of the program, by calling its function */
static void
makepart(int p)
{
	Node *n;
	int i, j;

	part = p;
	/* a part's variables begin unset */
	for(i = 0; i < nglobal; i++)
		if(!syms[i].readonly && syms[i].v.type != Array)
			for(j = 0; j < 4; j++)
				syms[i].v.r[j].file = Fnone;
	code = nil;
	ncode = ntemp = nindex = nseen = 0;
	memset(made, 0, sizeof made);
	path = known(1);
	returned = broken = continued = known(0);
	n = node(Ncall, nil, nil);
	n->s = partname[p];
	call(n);
	line = 0;
	if(p == 0){
		result(0, Fpos, 0, 1);
		for(i = 0; i < npass; i++)
			result(1+i, Fout, i, 0);
	}else
		result(1+npass, Fout, 0, 1);
	dropunread();
	joinmovs();
	dropunread();
	loadaddr();
	packtemps();
	for(i = 0; i < ncode; i++)
		for(j = 0; j < ops[code[i].op].nsrc; j++){
			if(code[i].s[j].file == Fconst)
				placeconst(&code[i].s[j], reads(&code[i]));
			if(p == 0 && code[i].s[j].file == Fin)
				fields[code[i].s[j].reg].used = 1;
		}
}

void
main(int argc, char **argv)
{
	Ins *vert;
	int fd, nvert, both;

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
	makepart(0);
	vert = code;
	nvert = ncode;
	both = lookfunc("pixel") != nil;
	if(both)
		makepart(1);
	else if(nsource > 0)
		fatal("sources without a function pixel");

	printdecls();
	printpart(0, vert, nvert);
	if(both)
		printpart(1, code, ncode);
	exits(nil);
}
