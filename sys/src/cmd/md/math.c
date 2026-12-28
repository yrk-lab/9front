/*
 * Equations in LaTeX's notation, to eqn(1), to MathML and to lines
 * of plain characters for nroff.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

typedef struct Sym Sym;
struct Sym
{
	char	*name;
	int	type;
	char	*s;
	char	*eqn;	/* eqn's own name, if it has a better one */
};

static Sym syms[] = {
	"alpha", Mid, "α", nil,
	"beta", Mid, "β", nil,
	"gamma", Mid, "γ", nil,
	"delta", Mid, "δ", nil,
	"epsilon", Mid, "ε", nil,
	"varepsilon", Mid, "ε", nil,
	"zeta", Mid, "ζ", nil,
	"eta", Mid, "η", nil,
	"theta", Mid, "θ", nil,
	"vartheta", Mid, "θ", nil,
	"iota", Mid, "ι", nil,
	"kappa", Mid, "κ", nil,
	"lambda", Mid, "λ", nil,
	"mu", Mid, "μ", nil,
	"nu", Mid, "ν", nil,
	"xi", Mid, "ξ", nil,
	"pi", Mid, "π", nil,
	"rho", Mid, "ρ", nil,
	"sigma", Mid, "σ", nil,
	"varsigma", Mid, "ς", nil,
	"tau", Mid, "τ", nil,
	"upsilon", Mid, "υ", nil,
	"phi", Mid, "φ", nil,
	"varphi", Mid, "φ", nil,
	"chi", Mid, "χ", nil,
	"psi", Mid, "ψ", nil,
	"omega", Mid, "ω", nil,
	"Gamma", Msym, "Γ", nil,
	"Delta", Msym, "Δ", nil,
	"Theta", Msym, "Θ", nil,
	"Lambda", Msym, "Λ", nil,
	"Xi", Msym, "Ξ", nil,
	"Pi", Msym, "Π", nil,
	"Sigma", Msym, "Σ", nil,
	"Upsilon", Msym, "Υ", nil,
	"Phi", Msym, "Φ", nil,
	"Psi", Msym, "Ψ", nil,
	"Omega", Msym, "Ω", nil,

	"infty", Msym, "∞", "inf",
	"partial", Msym, "∂", "partial",
	"nabla", Msym, "∇", "del",
	"forall", Msym, "∀", nil,
	"exists", Msym, "∃", nil,
	"nexists", Msym, "∄", nil,
	"emptyset", Msym, "∅", nil,
	"varnothing", Msym, "∅", nil,
	"hbar", Msym, "ħ", nil,
	"ell", Msym, "ℓ", nil,
	"Re", Msym, "ℜ", "Re",
	"Im", Msym, "ℑ", "Im",
	"aleph", Msym, "ℵ", nil,
	"angle", Msym, "∠", nil,
	"degree", Msym, "°", nil,
	"circ", Mop, "∘", nil,
	"prime", Msym, "′", "prime",
	"neg", Msym, "¬", nil,
	"lnot", Msym, "¬", nil,
	"top", Msym, "⊤", nil,
	"bot", Msym, "⊥", nil,
	"ldots", Msym, "…", "...",
	"dots", Msym, "…", "...",
	"cdots", Msym, "⋯", "...",
	"vdots", Msym, "⋮", nil,
	"ddots", Msym, "⋱", nil,
	"%", Msym, "%", nil,
	"#", Msym, "#", nil,
	"&", Msym, "&", nil,
	"$", Msym, "$", "dollar",
	"_", Msym, "_", nil,
	"{", Msym, "{", "\"{\"",
	"}", Msym, "}", "\"}\"",
	"lbrace", Msym, "{", "\"{\"",
	"rbrace", Msym, "}", "\"}\"",
	"|", Msym, "‖", nil,
	"Vert", Msym, "‖", nil,
	"vert", Msym, "|", nil,
	"mid", Mop, "|", nil,
	"backslash", Msym, "\\", "\"\\e\"",
	"langle", Msym, "⟨", nil,
	"rangle", Msym, "⟩", nil,
	"lfloor", Msym, "⌊", nil,
	"rfloor", Msym, "⌋", nil,
	"lceil", Msym, "⌈", nil,
	"rceil", Msym, "⌉", nil,

	"cdot", Mop, "⋅", "cdot",
	"times", Mop, "×", "times",
	"div", Mop, "÷", nil,
	"pm", Mop, "±", "+-",
	"mp", Mop, "∓", nil,
	"ast", Mop, "∗", nil,
	"star", Mop, "⋆", nil,
	"bullet", Mop, "•", nil,
	"oplus", Mop, "⊕", nil,
	"otimes", Mop, "⊗", nil,
	"wedge", Mop, "∧", nil,
	"land", Mop, "∧", nil,
	"vee", Mop, "∨", nil,
	"lor", Mop, "∨", nil,
	"cap", Mop, "∩", nil,
	"cup", Mop, "∪", nil,
	"setminus", Mop, "∖", nil,
	"le", Mop, "≤", "<=",
	"leq", Mop, "≤", "<=",
	"ge", Mop, "≥", ">=",
	"geq", Mop, "≥", ">=",
	"ne", Mop, "≠", "!=",
	"neq", Mop, "≠", "!=",
	"lt", Mop, "<", "<",
	"gt", Mop, ">", ">",
	"ll", Mop, "≪", "<<",
	"gg", Mop, "≫", ">>",
	"equiv", Mop, "≡", "==",
	"approx", Mop, "≈", "approx",
	"sim", Mop, "∼", nil,
	"simeq", Mop, "≃", nil,
	"cong", Mop, "≅", nil,
	"propto", Mop, "∝", nil,
	"in", Mop, "∈", nil,
	"notin", Mop, "∉", nil,
	"ni", Mop, "∋", nil,
	"subset", Mop, "⊂", nil,
	"supset", Mop, "⊃", nil,
	"subseteq", Mop, "⊆", nil,
	"supseteq", Mop, "⊇", nil,
	"perp", Mop, "⊥", nil,
	"parallel", Mop, "∥", nil,
	"vdash", Mop, "⊢", nil,
	"models", Mop, "⊨", nil,
	"to", Mop, "→", "->",
	"rightarrow", Mop, "→", "->",
	"leftarrow", Mop, "←", "<-",
	"gets", Mop, "←", "<-",
	"longrightarrow", Mop, "→", "->",
	"mapsto", Mop, "↦", nil,
	"leftrightarrow", Mop, "↔", nil,
	"uparrow", Mop, "↑", nil,
	"downarrow", Mop, "↓", nil,
	"Rightarrow", Mop, "⇒", nil,
	"implies", Mop, "⇒", nil,
	"Leftarrow", Mop, "⇐", nil,
	"Leftrightarrow", Mop, "⇔", nil,
	"iff", Mop, "⇔", nil,

	"sum", Mbig, "∑", "sum",
	"prod", Mbig, "∏", "prod",
	"int", Mbig, "∫", "int",
	"iint", Mbig, "∬", "int int",
	"oint", Mbig, "∮", nil,
	"bigcup", Mbig, "⋃", "union",
	"bigcap", Mbig, "⋂", "inter",

	"arccos", Mfunc, "arccos", nil,
	"arcsin", Mfunc, "arcsin", nil,
	"arctan", Mfunc, "arctan", nil,
	"arg", Mfunc, "arg", nil,
	"cos", Mfunc, "cos", nil,
	"cosh", Mfunc, "cosh", nil,
	"cot", Mfunc, "cot", nil,
	"deg", Mfunc, "deg", nil,
	"det", Mfunc, "det", nil,
	"dim", Mfunc, "dim", nil,
	"exp", Mfunc, "exp", nil,
	"gcd", Mfunc, "gcd", nil,
	"inf", Mfunc, "inf", nil,
	"ker", Mfunc, "ker", nil,
	"lim", Mfunc, "lim", nil,
	"liminf", Mfunc, "lim inf", nil,
	"limsup", Mfunc, "lim sup", nil,
	"ln", Mfunc, "ln", nil,
	"log", Mfunc, "log", nil,
	"max", Mfunc, "max", nil,
	"min", Mfunc, "min", nil,
	"Pr", Mfunc, "Pr", nil,
	"sin", Mfunc, "sin", nil,
	"sinh", Mfunc, "sinh", nil,
	"sup", Mfunc, "sup", nil,
	"tan", Mfunc, "tan", nil,
	"tanh", Mfunc, "tanh", nil,
	"bmod", Mop, "mod", "roman \"mod\"",

	" ", Mspace, " ", "~",
	",", Mspace, " ", "^",
	":", Mspace, " ", "^",
	";", Mspace, " ", "~",
	">", Mspace, " ", "^",
	"!", Mspace, "", "",
	"quad", Mspace, "  ", "~~~",
	"qquad", Mspace, "    ", "~~~~~~",
	nil,
};

/* functions that take their limits above and below, as sums do */
static char *limited[] = {
	"det", "gcd", "inf", "lim", "liminf", "limsup", "max", "min", "Pr", "sup", nil,
};

typedef struct Accent Accent;
struct Accent
{
	char	*name;
	Rune	mark;		/* combining */
	char	*eqn;
	char	*mathml;
};

static Accent accents[] = {
	"hat", 0x302, "hat", "^",
	"widehat", 0x302, "hat", "^",
	"check", 0x30C, "\"\"", "ˇ",
	"bar", 0x304, "bar", "¯",
	"overline", 0x305, "bar", "¯",
	"underline", 0x332, "under", "_",
	"vec", 0x20D7, "vec", "→",
	"overrightarrow", 0x20D7, "vec", "→",
	"dot", 0x307, "dot", "˙",
	"ddot", 0x308, "dotdot", "¨",
	"tilde", 0x303, "tilde", "~",
	"widetilde", 0x303, "tilde", "~",
	nil,
};

typedef struct Env Env;
struct Env
{
	char	*name;
	char	*open;
	char	*close;
	char	*cols;
};

static Env envs[] = {
	"matrix", "", "", "c",
	"smallmatrix", "", "", "c",
	"pmatrix", "(", ")", "c",
	"bmatrix", "[", "]", "c",
	"Bmatrix", "{", "}", "c",
	"vmatrix", "|", "|", "c",
	"Vmatrix", "‖", "‖", "c",
	"cases", "{", "", "l",
	"array", "", "", "c",
	"align", "", "", "rl",
	"align*", "", "", "rl",
	"aligned", "", "", "rl",
	"split", "", "", "rl",
	"gather", "", "", "c",
	"gather*", "", "", "c",
	"gathered", "", "", "c",
	"equation", "", "", "c",
	"equation*", "", "", "c",
	nil,
};

static char	*p;		/* what is left of the source */

static Math	*row(void);
static Math	*atom(void);
static Math	*rows(void);

static Math*
mkmath(int type, char *s)
{
	Math *m;

	m = emalloc(sizeof *m);
	m->type = type;
	m->s = s;
	return m;
}

static void
white(void)
{
	while(isspace((uchar)*p))
		p++;
}

/* the name after the backslash that p is at, without passing it */
static char*
command(void)
{
	int n;

	n = 1;
	while(isalpha((uchar)p[n]))
		n++;
	if(n == 1 && p[1] != '\0')
		n = 2;
	return smprint("%.*s", n-1, p+1);
}

static int
iscommand(char *s)
{
	return *p == '\\' && strcmp(command(), s) == 0;
}

/* the text between { and } at p */
static char*
braced(void)
{
	char *b;
	int depth;

	white();
	if(*p != '{')
		return "";
	b = ++p;
	for(depth = 1; *p != '\0'; p++){
		if(*p == '\\' && p[1] != '\0')
			p++;
		else if(*p == '{')
			depth++;
		else if(*p == '}' && --depth == 0)
			return smprint("%.*s", (int)(p++ - b), b);
	}
	return b;
}

/* a delimiter after \left or \right */
static char*
delimiter(void)
{
	Rune r;
	char *s;
	Sym *y;
	int n;

	white();
	if(*p == '\\'){
		s = command();
		p += 1+strlen(s);
		for(y = syms; y->name != nil; y++)
			if(strcmp(y->name, s) == 0)
				return y->s;
		return "";
	}
	if(*p == '\0')
		return "";
	n = chartorune(&r, p);
	s = smprint("%.*s", n, p);
	p += n;
	return *s == '.' ? "" : s;
}

static Math*
fence(void)
{
	Math *m;

	m = mkmath(Mfence, delimiter());
	m->kid[0] = row();
	m->close = "";
	if(iscommand("right")){
		p += 6;
		m->close = delimiter();
	}
	return m;
}

static Math*
environment(void)
{
	Env *e;
	Math *m;
	char *name, *cols, *s;

	name = braced();
	for(e = envs; e->name != nil; e++)
		if(strcmp(e->name, name) == 0)
			break;
	if(e->name == nil){
		warn("unknown environment in an equation: %s", name);
		e = envs;
	}
	cols = e->cols;
	if(strcmp(name, "array") == 0){
		cols = braced();
		for(s = cols; *s != '\0'; )
			if(strchr("lcr", *s) == nil)
				memmove(s, s+1, strlen(s));
			else
				s++;
		if(*cols == '\0')
			cols = "c";
	}
	m = rows();
	m->type = Mmatrix;
	m->s = e->open;
	m->close = e->close;
	m->cols = cols;
	if(iscommand("end")){
		p += 4;
		braced();
	}
	return m;
}

static Math*
letterlike(char *s)
{
	static char *bb[] = {"Cℂ", "Hℍ", "Nℕ", "Pℙ", "Qℚ", "Rℝ", "Zℤ", nil};
	int i;

	for(i = 0; bb[i] != nil; i++)
		if(s[0] == bb[i][0] && s[1] == '\0')
			return mkmath(Msym, bb[i]+1);
	return nil;
}

static Math*
mathfont(char *s)
{
	Math *m;
	char *save;

	if(strcmp(s, "mathbb") == 0){
		save = p;
		m = letterlike(braced());
		if(m != nil)
			return m;
		p = save;
	}
	m = mkmath(Mfont, "roman");
	if(strcmp(s, "mathbf") == 0 || strcmp(s, "boldsymbol") == 0 || strcmp(s, "mathbb") == 0)
		m->s = "bold";
	else if(strcmp(s, "mathcal") == 0 || strcmp(s, "mathscr") == 0 || strcmp(s, "mathit") == 0)
		m->s = "italic";
	m->kid[0] = atom();
	return m;
}

static int
inlist(char **list, char *s)
{
	for(; *list != nil; list++)
		if(strcmp(*list, s) == 0)
			return 1;
	return 0;
}

static Math*
named(char *s)
{
	static char *fonts[] = {
		"mathbb", "mathbf", "boldsymbol", "mathcal", "mathscr", "mathit",
		"mathrm", "mathsf", "mathtt", nil,
	};
	static char *texts[] = {
		"text", "textrm", "textit", "textbf", "mbox", "operatorname", nil,
	};
	static char *ignored[] = {
		"displaystyle", "textstyle", "limits", "nolimits", "big", "Big",
		"bigg", "Bigg", "bigl", "bigr", "Bigl", "Bigr", "nonumber", "notag", nil,
	};
	Accent *a;
	Math *m;
	Sym *y;

	if(strcmp(s, "frac") == 0 || strcmp(s, "dfrac") == 0 || strcmp(s, "tfrac") == 0){
		m = mkmath(Mfrac, nil);
		m->kid[0] = atom();
		m->kid[1] = atom();
		return m;
	}
	if(strcmp(s, "sqrt") == 0){
		m = mkmath(Mroot, nil);
		white();
		if(*p == '['){
			p++;
			m->kid[1] = mkmath(Mrow, nil);
			m->kid[1]->list = mkmath(Mtext, smprint("%.*s", (int)strcspn(p, "]"), p));
			p += strcspn(p, "]");
			if(*p == ']')
				p++;
		}
		m->kid[0] = atom();
		return m;
	}
	if(strcmp(s, "left") == 0)
		return fence();
	if(strcmp(s, "begin") == 0)
		return environment();
	if(inlist(fonts, s))
		return mathfont(s);
	if(inlist(texts, s))
		return mkmath(strcmp(s, "operatorname") == 0 ? Mfunc : Mtext, braced());
	if(inlist(ignored, s))
		return mkmath(Mspace, "");
	for(a = accents; a->name != nil; a++)
		if(strcmp(a->name, s) == 0){
			m = mkmath(Maccent, a->name);
			m->mark = a->mark;
			m->kid[0] = atom();
			return m;
		}
	for(y = syms; y->name != nil; y++)
		if(strcmp(y->name, s) == 0){
			m = mkmath(y->type, y->s);
			m->close = y->eqn;
			if(y->type == Mbig && strstr(s, "int") == nil)
				m->limits = 1;
			if(y->type == Mfunc && inlist(limited, s))
				m->limits = 1;
			return m;
		}
	warn("unknown command in an equation: \\%s", s);
	return mkmath(Mtext, s);
}

/* what a script or a command applies to: one token or a group */
static Math*
atom(void)
{
	Rune r;
	Math *m;
	char *s;
	int n, type;

	white();
	if(*p == '\0' || *p == '}')
		return mkmath(Mrow, nil);
	if(*p == '{'){
		p++;
		m = row();
		if(*p == '}')
			p++;
		return m;
	}
	if(*p == '\\'){
		s = command();
		p += 1+strlen(s);
		return named(s);
	}
	if(isdigit((uchar)*p)){
		for(n = 0; isdigit((uchar)p[n]) || p[n] == '.' && isdigit((uchar)p[n+1]); n++)
			;
		type = Mnum;
	}else{
		n = chartorune(&r, p);
		type = Msym;
		if(isalpharune(r))
			type = Mid;
		else if(r < Runeself && strchr("+-=<>*", r) != nil)
			type = Mop;
	}
	s = smprint("%.*s", n, p);
	p += n;
	if(*s == '~')
		return mkmath(Mspace, " ");
	return mkmath(type, s);
}

static Math*
script(Math *base)
{
	Math *m;
	int i, n;

	m = mkmath(Mscript, nil);
	m->kid[0] = base;
	m->limits = base->limits;
	for(;;){
		white();
		if(*p == '\''){
			for(n = 0; *p == '\''; n++)
				p++;
			m->kid[2] = mkmath(Msym, n == 1 ? "′" : n == 2 ? "″" : "‴");
			m->kid[2]->close = n == 1 ? "prime" : n == 2 ? "{prime prime}" : "{prime prime prime}";
			continue;
		}
		if(*p != '_' && *p != '^')
			break;
		i = *p == '_' ? 1 : 2;
		p++;
		m->kid[i] = atom();
	}
	return m;
}

/* up to what ends a cell, a group or a fence */
static Math*
row(void)
{
	Math *r, *m, **tail;

	r = mkmath(Mrow, nil);
	tail = &r->list;
	for(;;){
		white();
		if(*p == '\0' || *p == '}' || *p == '&')
			break;
		if(iscommand("\\") || iscommand("right") || iscommand("end"))
			break;
		if(*p == '_' || *p == '^' || *p == '\'')
			m = mkmath(Mrow, nil);
		else
			m = atom();
		white();
		if(iscommand("limits"))
			p += 7;
		white();
		if(*p == '_' || *p == '^' || *p == '\'')
			m = script(m);
		*tail = m;
		tail = &m->next;
	}
	return r;
}

/* rows of cells: a & b \\ c & d */
static Math*
rows(void)
{
	Math *m, *r, *c, **rtail, **ctail;

	m = mkmath(Mmatrix, "");
	m->close = "";
	m->cols = "rl";
	rtail = &m->list;
	for(;;){
		r = mkmath(Mrow, nil);
		*rtail = r;
		rtail = &r->next;
		ctail = &r->list;
		for(;;){
			c = row();
			*ctail = c;
			ctail = &c->next;
			if(*p != '&')
				break;
			p++;
		}
		if(!iscommand("\\"))
			break;
		p += 2;
		white();
		if(*p == '\0' || iscommand("end"))
			break;
	}
	return m;
}

Math*
parsemath(char *s)
{
	Math *m;

	p = s;
	m = rows();
	if(*p != '\0')
		warn("equation not understood from: %.20s", p);
	if(m->list->next == nil && m->list->list->next == nil)
		return m->list->list;
	return m;
}

static int
ncols(Math *m)
{
	Math *r, *c;
	int n, max;

	max = 0;
	for(r = m->list; r != nil; r = r->next){
		n = 0;
		for(c = r->list; c != nil; c = c->next)
			n++;
		if(n > max)
			max = n;
	}
	return max;
}

static Math*
cell(Math *row, int i)
{
	Math *c;

	for(c = row->list; c != nil && i > 0; c = c->next)
		i--;
	return c;
}

static int
colstyle(Math *m, int i)
{
	int n;

	n = strlen(m->cols);
	if(strcmp(m->cols, "rl") == 0)
		return m->cols[i%2];
	return m->cols[i < n ? i : n-1];
}

/*
 * eqn
 */

static void
word(Str *o, char *s)
{
	sputc(o, ' ');
	sputs(o, s);
}

/* s as eqn takes it literally */
static void
quoted(Str *o, char *s)
{
	sputs(o, " \"");
	for(; *s != '\0'; s++)
		switch(*s){
		case '\\':
			sputs(o, "\\e");
			break;
		case '"':
			sputs(o, "''");
			break;
		case '$':
			sputs(o, "\\N'36'");
			break;
		default:
			sputc(o, *s);
		}
	sputc(o, '"');
}

static void
group(Str *o, Math *m, int display)
{
	word(o, "{");
	eqn(o, m, display);
	word(o, "}");
}

static void
eqnfence(Str *o, char *side, char *s)
{
	if(*s == '\0' && strcmp(side, "right") == 0)
		return;
	word(o, side);
	if(*s == '\0')
		word(o, "\"\"");
	else if(strcmp(s, "⌊") == 0 || strcmp(s, "⌋") == 0)
		word(o, "floor");
	else if(strcmp(s, "⌈") == 0 || strcmp(s, "⌉") == 0)
		word(o, "ceiling");
	else if(strcmp(s, "‖") == 0)
		word(o, "\"||\"");
	else
		word(o, s);
}

static void
eqnmatrix(Str *o, Math *m, int display)
{
	Math *r, *c;
	int i, n;

	if(*m->s != '\0')
		eqnfence(o, "left", m->s);
	word(o, "matrix {");
	n = ncols(m);
	for(i = 0; i < n; i++){
		word(o, smprint("%ccol {", colstyle(m, i)));
		for(r = m->list; r != nil; r = r->next){
			c = cell(r, i);
			if(c == nil || c->list == nil)
				word(o, "\"\"");
			else
				group(o, c, display);
			if(r->next != nil)
				word(o, "above");
		}
		word(o, "}");
	}
	word(o, "}");
	eqnfence(o, "right", m->close);
}

void
eqn(Str *o, Math *m, int display)
{
	Math *k;
	Accent *a;
	int limits;

	switch(m->type){
	case Mrow:
		if(m->list == nil)
			word(o, "\"\"");
		for(k = m->list; k != nil; k = k->next)
			eqn(o, k, display);
		break;
	case Mid:
	case Mnum:
	case Msym:
	case Mop:
		if(m->close != nil)
			word(o, m->close);
		else if(strcmp(m->s, "|") == 0)
			word(o, "\"\\(or\"");	/* in italics it leans */
		else if(strchr("\"$^~{}\\", *m->s) != nil)
			quoted(o, m->s);
		else if(m->type == Mop && (uchar)*m->s >= Runeself){
			word(o, "^");
			word(o, m->s);
			word(o, "^");
		}else
			word(o, m->s);
		break;
	case Mbig:
		if(m->close != nil)
			word(o, m->close);
		else{
			word(o, "size +4");
			word(o, m->s);
		}
		break;
	case Mfunc:
	case Mtext:
		word(o, "roman");
		quoted(o, m->s);
		if(m->type == Mfunc && m->next != nil && m->next->type != Msym)
			word(o, "^");
		break;
	case Mspace:
		word(o, m->close != nil ? m->close : *m->s == '\0' ? "" : "~");
		break;
	case Mfrac:
		word(o, "{");
		group(o, m->kid[0], display);
		word(o, "over");
		group(o, m->kid[1], display);
		word(o, "}");
		break;
	case Mroot:
		if(m->kid[1] != nil){
			word(o, "{ \"\" sup");
			group(o, m->kid[1], display);
			word(o, "}");
		}
		word(o, "sqrt");
		group(o, m->kid[0], display);
		break;
	case Mscript:
		limits = display && m->limits;
		word(o, "{");
		if(m->kid[0]->type == Mbig || m->kid[0]->type == Mid)
			eqn(o, m->kid[0], display);
		else
			group(o, m->kid[0], display);
		if(m->kid[1] != nil){
			word(o, limits ? "from" : "sub");
			group(o, m->kid[1], display);
		}
		if(m->kid[2] != nil){
			word(o, limits ? "to" : "sup");
			group(o, m->kid[2], display);
		}
		word(o, "}");
		break;
	case Maccent:
		word(o, "{");
		group(o, m->kid[0], display);
		for(a = accents; strcmp(a->name, m->s) != 0; a++)
			;
		word(o, a->eqn);
		word(o, "}");
		break;
	case Mfence:
		eqnfence(o, "left", m->s);
		group(o, m->kid[0], display);
		eqnfence(o, "right", m->close);
		break;
	case Mmatrix:
		eqnmatrix(o, m, display);
		break;
	case Mfont:
		word(o, m->s);
		group(o, m->kid[0], display);
		break;
	}
}

/*
 * plain characters: x² + √(a/b)
 */

static char *raised = "0⁰1¹2²3³4⁴5⁵6⁶7⁷8⁸9⁹+⁺−⁻=⁼(⁽)⁾nⁿiⁱ";
static char *lowered = "0₀1₁2₂3₃4₄5₅6₆7₇8₈9₉+₊−₋=₌(₍)₎aₐeₑoₒxₓiᵢjⱼrᵣuᵤvᵥnₙmₘkₖ";

/* s in small letters if there is one for each of it */
static int
small(Str *o, char *s, char *table)
{
	Str t;
	Rune r;
	char *q;

	memset(&t, 0, sizeof t);
	while(*s != '\0'){
		s += chartorune(&r, s);
		if(r == ' ')
			continue;
		q = utfrune(table, r);
		if(q == nil)
			return 0;
		q += runelen(r);
		chartorune(&r, q);
		sprune(&t, r);
	}
	sputs(o, sstr(&t));
	return 1;
}

static char*
plain(Math *m)
{
	Str s;

	memset(&s, 0, sizeof s);
	plainmath(&s, m);
	return sstr(&s);
}

/* does it need parentheses to be one operand? */
static int
compound(Math *m)
{
	if(m->type != Mrow)
		return m->type == Mfrac || m->type == Mop;
	if(m->list == nil)
		return 0;
	if(m->list->next == nil)
		return compound(m->list);
	for(m = m->list; m != nil; m = m->next)
		if(m->type != Mid && m->type != Mnum && m->type != Msym)
			return 1;
	return 0;
}

/* a product needs none above a fraction's line */
static int
issum(Math *m)
{
	int depth;

	if(m->type != Mrow)
		return m->type == Mfrac || m->type == Mop;
	depth = 0;
	for(m = m->list; m != nil; m = m->next){
		if(m->type == Msym && strcmp(m->s, "(") == 0)
			depth++;
		if(m->type == Msym && strcmp(m->s, ")") == 0)
			depth--;
		if(depth == 0 && issum(m))
			return 1;
	}
	return 0;
}

static void
operand(Str *o, Math *m, int c)
{
	if(c)
		sputc(o, '(');
	plainmath(o, m);
	if(c)
		sputc(o, ')');
}

static void
plainscript(Str *o, char *table, char *mark, Math *m)
{
	char *s;

	s = plain(m);
	if(small(o, s, table))
		return;
	if(strcmp(s, "′") == 0 || strcmp(s, "″") == 0 || strcmp(s, "‴") == 0)
		mark = "";
	sputs(o, mark);
	if(utflen(s) > 1)
		sputc(o, '(');
	sputs(o, s);
	if(utflen(s) > 1)
		sputc(o, ')');
}

static void
plainmatrix(Str *o, Math *m)
{
	Math *r, *c;
	int aligned, w, max;

	aligned = *m->s == '\0' && strcmp(m->cols, "rl") == 0;
	max = 0;
	if(aligned)
		for(r = m->list; r != nil; r = r->next)
			if(r->list != nil && (w = utflen(plain(r->list))) > max)
				max = w;
	sputs(o, m->s);
	if(strcmp(m->s, "{") == 0)
		sputc(o, ' ');
	for(r = m->list; r != nil; r = r->next){
		if(aligned && r->list != nil)
			for(w = utflen(plain(r->list)); w < max; w++)
				sputc(o, ' ');
		for(c = r->list; c != nil; c = c->next){
			plainmath(o, c);
			if(c->next != nil && !aligned)
				sputc(o, ' ');
		}
		if(r->next != nil)
			sputs(o, aligned ? "\n" : "; ");
	}
	sputs(o, m->close);
}

/* the minus sign is wider than the hyphen */
static char*
sign(char *s)
{
	return strcmp(s, "-") == 0 ? "−" : s;
}

void
plainmath(Str *o, Math *m)
{
	Math *k;
	Rune r;
	char *s;

	switch(m->type){
	case Mrow:
		for(k = m->list; k != nil; k = k->next){
			/* a sign isn't spaced as an operator is */
			if(k == m->list && k->type == Mop && strchr("+-", *k->s) != nil)
				sputs(o, sign(k->s));
			else
				plainmath(o, k);
		}
		break;
	case Mop:
		sputc(o, ' ');
		sputs(o, sign(m->s));
		sputc(o, ' ');
		break;
	case Mfunc:
		sputs(o, m->s);
		if(m->next != nil && (m->next->type == Mid || m->next->type == Mfrac))
			sputc(o, ' ');
		break;
	case Msym:
		sputs(o, m->s);
		if(strcmp(m->s, ",") == 0)
			sputc(o, ' ');
		break;
	case Mbig:
	case Mid:
	case Mnum:
	case Mtext:
	case Mspace:
		sputs(o, m->s);
		break;
	case Mfrac:
		operand(o, m->kid[0], issum(m->kid[0]));
		sputc(o, '/');
		operand(o, m->kid[1], compound(m->kid[1]));
		break;
	case Mroot:
		if(m->kid[1] != nil)
			plainscript(o, raised, "", m->kid[1]);
		sputs(o, "√");
		operand(o, m->kid[0], compound(m->kid[0]));
		break;
	case Mscript:
		plainmath(o, m->kid[0]);
		if(m->kid[1] != nil)
			plainscript(o, lowered, "_", m->kid[1]);
		if(m->kid[2] != nil)
			plainscript(o, raised, "^", m->kid[2]);
		if(m->kid[0]->type == Mbig || m->kid[0]->type == Mfunc)
			sputc(o, ' ');
		break;
	case Maccent:
		for(s = plain(m->kid[0]); *s != '\0'; ){
			s += chartorune(&r, s);
			sprune(o, r);
			sprune(o, m->mark);
		}
		break;
	case Mfence:
		sputs(o, m->s);
		plainmath(o, m->kid[0]);
		sputs(o, m->close);
		break;
	case Mmatrix:
		plainmatrix(o, m);
		break;
	case Mfont:
		plainmath(o, m->kid[0]);
		break;
	}
}

/*
 * MathML
 */

static void
element(Str *o, char *tag, char *s)
{
	sputs(o, smprint("<%s>", tag));
	esc(o, s);
	sputs(o, smprint("</%.*s>", (int)strcspn(tag, " "), tag));
}

static void
mfence(Str *o, char *s)
{
	if(*s != '\0')
		element(o, "mo stretchy=\"true\"", s);
}

static void
mmatrix(Str *o, Math *m)
{
	Math *r, *c;
	int i;

	mfence(o, m->s);
	sputs(o, "<mtable>");
	for(r = m->list; r != nil; r = r->next){
		sputs(o, "<mtr>");
		i = 0;
		for(c = r->list; c != nil; c = c->next){
			switch(colstyle(m, i++)){
			case 'l':
				sputs(o, "<mtd style=\"text-align: left\">");
				break;
			case 'r':
				sputs(o, "<mtd style=\"text-align: right\">");
				break;
			default:
				sputs(o, "<mtd>");
			}
			mathml(o, c, -1);
			sputs(o, "</mtd>");
		}
		sputs(o, "</mtr>");
	}
	sputs(o, "</mtable>");
	mfence(o, m->close);
}

/* display is -1 for what is inside another */
/* MathML drops spaces at the ends of a text */
static char*
unbroken(char *s)
{
	Str t;

	memset(&t, 0, sizeof t);
	for(; *s != '\0'; s++)
		if(*s == ' ')
			sprune(&t, 0xA0);
		else
			sputc(&t, *s);
	return sstr(&t);
}

void
mathml(Str *o, Math *m, int display)
{
	Math *k;
	Accent *a;
	char *tag;

	if(display >= 0){
		sputs(o, display ? "<math display=\"block\">" : "<math>");
		mathml(o, m, -1);
		sputs(o, "</math>");
		return;
	}
	switch(m->type){
	case Mrow:
		sputs(o, "<mrow>");
		for(k = m->list; k != nil; k = k->next)
			mathml(o, k, -1);
		sputs(o, "</mrow>");
		break;
	case Mid:
		element(o, "mi", m->s);
		break;
	case Mfunc:
		element(o, "mi", m->s);
		if(m->next != nil)
			sputs(o, "<mspace width=\".17em\" />");
		break;
	case Mnum:
		element(o, "mn", m->s);
		break;
	case Mop:
	case Mbig:
		element(o, "mo", sign(m->s));
		break;
	case Msym:
		if(strchr("()[]{},|/!:;", *m->s) != nil)
			element(o, "mo stretchy=\"false\"", m->s);
		else
			element(o, "mi mathvariant=\"normal\"", m->s);
		break;
	case Mtext:
		element(o, "mtext", unbroken(m->s));
		break;
	case Mspace:
		sputs(o, smprint("<mspace width=\"%dem\" />", (int)strlen(m->s)/2));
		break;
	case Mfrac:
		sputs(o, "<mfrac>");
		mathml(o, m->kid[0], -1);
		mathml(o, m->kid[1], -1);
		sputs(o, "</mfrac>");
		break;
	case Mroot:
		tag = m->kid[1] != nil ? "mroot" : "msqrt";
		sputs(o, smprint("<%s>", tag));
		mathml(o, m->kid[0], -1);
		if(m->kid[1] != nil)
			mathml(o, m->kid[1], -1);
		sputs(o, smprint("</%s>", tag));
		break;
	case Mscript:
		if(m->kid[1] != nil && m->kid[2] != nil)
			tag = m->limits ? "munderover" : "msubsup";
		else if(m->kid[1] != nil)
			tag = m->limits ? "munder" : "msub";
		else
			tag = m->limits ? "mover" : "msup";
		sputs(o, smprint("<%s>", tag));
		mathml(o, m->kid[0], -1);
		if(m->kid[1] != nil)
			mathml(o, m->kid[1], -1);
		if(m->kid[2] != nil)
			mathml(o, m->kid[2], -1);
		sputs(o, smprint("</%s>", tag));
		break;
	case Maccent:
		for(a = accents; strcmp(a->name, m->s) != 0; a++)
			;
		tag = strcmp(a->eqn, "under") == 0 ? "munder" : "mover";
		sputs(o, smprint("<%s accent=\"true\">", tag));
		mathml(o, m->kid[0], -1);
		element(o, "mo", a->mathml);
		sputs(o, smprint("</%s>", tag));
		break;
	case Mfence:
		sputs(o, "<mrow>");
		mfence(o, m->s);
		mathml(o, m->kid[0], -1);
		mfence(o, m->close);
		sputs(o, "</mrow>");
		break;
	case Mmatrix:
		mmatrix(o, m);
		break;
	case Mfont:
		sputs(o, strcmp(m->s, "bold") == 0 ? "<mrow style=\"font-weight: bold\">" : "<mrow>");
		mathml(o, m->kid[0], -1);
		sputs(o, "</mrow>");
		break;
	}
}
