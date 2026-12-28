/*
 * Inlines, by the method of the CommonMark spec: runs of * and _
 * and opening brackets are kept on stacks until what closes them
 * is found.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

typedef struct Delim Delim;
typedef struct Bracket Bracket;
typedef struct Ref Ref;

struct Delim		/* a run of * _ or ~ */
{
	Node	*text;
	int	c;
	int	n;
	int	orig;
	int	canopen;
	int	canclose;
	Delim	*prev;
	Delim	*next;
};

struct Bracket		/* [ or ![ */
{
	Node	*text;
	int	image;
	int	active;
	char	*after;
	Delim	*delim;
	Bracket	*prev;
};

struct Ref		/* a link's definition, or a note */
{
	char	*label;
	char	*url;
	char	*title;
	Node	*note;
	Ref	*next;
};

Node	**notes;
int	nnotes;

static Ref	*refs;
static Node	*parent;
static char	*beg;		/* of the text */
static char	*cp;		/* next byte of it */
static Delim	*delims;	/* the last one */
static Bracket	*brackets;	/* the last one */

static char punct[] = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";

typedef struct Entity Entity;
struct Entity
{
	char	*name;
	char	*s;
};

static Entity entities[] = {
	"quot", "\"",	"amp", "&",	"apos", "'",	"lt", "<",	"gt", ">",
	"nbsp", "\xC2\xA0",	"iexcl", "¡",	"cent", "¢",	"pound", "£",
	"curren", "¤",	"yen", "¥",	"brvbar", "¦",	"sect", "§",
	"uml", "¨",	"copy", "©",	"ordf", "ª",	"laquo", "«",
	"not", "¬",	"shy", "\xC2\xAD",	"reg", "®",	"macr", "¯",
	"deg", "°",	"plusmn", "±",	"sup2", "²",	"sup3", "³",
	"acute", "´",	"micro", "µ",	"para", "¶",	"middot", "·",
	"cedil", "¸",	"sup1", "¹",	"ordm", "º",	"raquo", "»",
	"frac14", "¼",	"frac12", "½",	"frac34", "¾",	"iquest", "¿",
	"Agrave", "À",	"Aacute", "Á",	"Acirc", "Â",	"Atilde", "Ã",
	"Auml", "Ä",	"Aring", "Å",	"AElig", "Æ",	"Ccedil", "Ç",
	"Egrave", "È",	"Eacute", "É",	"Ecirc", "Ê",	"Euml", "Ë",
	"Igrave", "Ì",	"Iacute", "Í",	"Icirc", "Î",	"Iuml", "Ï",
	"ETH", "Ð",	"Ntilde", "Ñ",	"Ograve", "Ò",	"Oacute", "Ó",
	"Ocirc", "Ô",	"Otilde", "Õ",	"Ouml", "Ö",	"times", "×",
	"Oslash", "Ø",	"Ugrave", "Ù",	"Uacute", "Ú",	"Ucirc", "Û",
	"Uuml", "Ü",	"Yacute", "Ý",	"THORN", "Þ",	"szlig", "ß",
	"agrave", "à",	"aacute", "á",	"acirc", "â",	"atilde", "ã",
	"auml", "ä",	"aring", "å",	"aelig", "æ",	"ccedil", "ç",
	"egrave", "è",	"eacute", "é",	"ecirc", "ê",	"euml", "ë",
	"igrave", "ì",	"iacute", "í",	"icirc", "î",	"iuml", "ï",
	"eth", "ð",	"ntilde", "ñ",	"ograve", "ò",	"oacute", "ó",
	"ocirc", "ô",	"otilde", "õ",	"ouml", "ö",	"divide", "÷",
	"oslash", "ø",	"ugrave", "ù",	"uacute", "ú",	"ucirc", "û",
	"uuml", "ü",	"yacute", "ý",	"thorn", "þ",	"yuml", "ÿ",
	"OElig", "Œ",	"oelig", "œ",	"Scaron", "Š",	"scaron", "š",
	"Yuml", "Ÿ",	"fnof", "ƒ",	"circ", "ˆ",
	"tilde", "˜",	"Alpha", "Α",	"Beta", "Β",	"Gamma", "Γ",
	"Delta", "Δ",	"Epsilon", "Ε",	"Zeta", "Ζ",	"Eta", "Η",
	"Theta", "Θ",	"Iota", "Ι",	"Kappa", "Κ",	"Lambda", "Λ",
	"Mu", "Μ",	"Nu", "Ν",	"Xi", "Ξ",	"Omicron", "Ο",
	"Pi", "Π",	"Rho", "Ρ",	"Sigma", "Σ",	"Tau", "Τ",
	"Upsilon", "Υ",	"Phi", "Φ",	"Chi", "Χ",	"Psi", "Ψ",
	"Omega", "Ω",	"alpha", "α",	"beta", "β",	"gamma", "γ",
	"delta", "δ",	"epsilon", "ε",	"zeta", "ζ",	"eta", "η",
	"theta", "θ",	"iota", "ι",	"kappa", "κ",	"lambda", "λ",
	"mu", "μ",	"nu", "ν",	"xi", "ξ",	"omicron", "ο",
	"pi", "π",	"rho", "ρ",	"sigmaf", "ς",	"sigma", "σ",
	"tau", "τ",	"upsilon", "υ",	"phi", "φ",	"chi", "χ",
	"psi", "ψ",	"omega", "ω",	"ensp", "\xE2\x80\x82",
	"emsp", "\xE2\x80\x83",	"thinsp", "\xE2\x80\x89",
	"zwnj", "\xE2\x80\x8C",	"zwj", "\xE2\x80\x8D",
	"ndash", "–",	"mdash", "—",	"lsquo", "‘",	"rsquo", "’",
	"sbquo", "‚",	"ldquo", "“",	"rdquo", "”",	"bdquo", "„",
	"dagger", "†",	"Dagger", "‡",	"bull", "•",	"hellip", "…",
	"permil", "‰",	"prime", "′",	"Prime", "″",	"lsaquo", "‹",
	"rsaquo", "›",	"euro", "€",	"trade", "™",	"larr", "←",
	"uarr", "↑",	"rarr", "→",	"darr", "↓",	"harr", "↔",
	"lArr", "⇐",	"rArr", "⇒",	"hArr", "⇔",	"forall", "∀",
	"part", "∂",	"exist", "∃",	"empty", "∅",	"nabla", "∇",
	"isin", "∈",	"notin", "∉",	"ni", "∋",	"prod", "∏",
	"sum", "∑",	"minus", "−",	"radic", "√",	"infin", "∞",
	"and", "∧",	"or", "∨",	"cap", "∩",	"cup", "∪",
	"int", "∫",	"sim", "∼",	"asymp", "≈",	"ne", "≠",
	"equiv", "≡",	"le", "≤",	"ge", "≥",	"sub", "⊂",
	"sup", "⊃",	"sube", "⊆",	"supe", "⊇",	"loz", "◊",
	nil, nil,
};

static Node*
addtype(int type)
{
	Node *n;

	n = mknode(type);
	addnode(parent, n);
	return n;
}

static Node*
addtextn(char *p, int len)
{
	Node *n;

	n = parent->last;
	if(n == nil || n->type != Text || n->open == 0)
		n = addtype(Text);
	sputn(&n->text, p, len);
	return n;
}

/* a Text that nothing is added to: it may turn into something else */
static Node*
fixedtext(char *p, int len)
{
	Node *n;

	n = addtype(Text);
	sputn(&n->text, p, len);
	n->open = 0;
	return n;
}

/* the character that &name; at p stands for goes to s; the length of it */
static int
entity(Str *s, char *p)
{
	Entity *e;
	char *q;
	ulong r;
	int n;

	if(p[1] == '#'){
		p += 2;
		if(*p == 'x' || *p == 'X'){
			p++;
			for(q = p; isxdigit((uchar)*q); q++)
				;
			n = 6;
			r = strtoul(p, nil, 16);
		}else{
			for(q = p; isdigit((uchar)*q); q++)
				;
			n = 7;
			r = strtoul(p, nil, 10);
		}
		if(q == p || q-p > n || *q != ';')
			return 0;
		if(r == 0 || r > Runemax || r >= 0xD800 && r < 0xE000)
			r = Runeerror;
		sprune(s, r);
		return q+1 - (p-2) + (p[-1] != '#');
	}
	p++;
	for(e = entities; e->name != nil; e++){
		n = strlen(e->name);
		if(strncmp(e->name, p, n) == 0 && p[n] == ';'){
			sputs(s, e->s);
			return n+2;
		}
	}
	return 0;
}

/* n bytes of p with backslashes and entities replaced */
char*
unescape(char *p, int n)
{
	Str s;
	char *e;
	int i;

	memset(&s, 0, sizeof s);
	e = p+n;
	while(p < e){
		if(*p == '\\' && p+1 < e && strchr(punct, p[1]) != nil)
			p++;
		else if(*p == '&' && (i = entity(&s, p)) > 0){
			p += i;
			continue;
		}
		sputc(&s, *p++);
	}
	return sstr(&s);
}

static char*
white(char *p)
{
	while(*p == ' ' || *p == '\t' || *p == '\n')
		p++;
	return p;
}

/* white space with at most one end of line */
static char*
white1(char *p)
{
	int nl;

	nl = 0;
	while(*p == ' ' || *p == '\t' || *p == '\n' && nl++ == 0)
		p++;
	return p;
}

/* labels match whatever their case and white space */
static char*
normal(char *p, int n)
{
	Str s;
	Rune r;
	char *e;

	memset(&s, 0, sizeof s);
	for(e = p+n; p < e; ){
		p += chartorune(&r, p);
		if(r == ' ' || r == '\t' || r == '\n'){
			if(s.n > 0 && s.s[s.n-1] != ' ')
				sputc(&s, ' ');
			continue;
		}
		if(r == 0x1E9E || r == 0xDF)
			sputs(&s, "ss");
		else
			sprune(&s, tolowerrune(toupperrune(r)));
	}
	strim(&s);
	return sstr(&s);
}

static Ref*
findref(char *label)
{
	Ref *r;

	for(r = refs; r != nil; r = r->next)
		if(strcmp(r->label, label) == 0)
			return r;
	return nil;
}

static void
addref(char *label, char *url, char *title, Node *note)
{
	Ref *r;

	if(findref(label) != nil)
		return;
	r = emalloc(sizeof *r);
	r->label = label;
	r->url = url;
	r->title = title;
	r->note = note;
	r->next = refs;
	refs = r;
}

static char*
notelabel(char *label)
{
	char *s;

	s = smprint("^%s", label);
	return normal(s, strlen(s));
}

void
addnote(char *label, Node *n)
{
	addref(notelabel(label), nil, nil, n);
}

/* the note of that label, numbered in the order of the references */
Node*
findnote(char *label)
{
	Ref *r;

	r = findref(notelabel(label));
	if(r == nil || r->note == nil)
		return nil;
	if(r->note->level == 0){
		notes = realloc(notes, (nnotes+1)*sizeof notes[0]);
		if(notes == nil)
			sysfatal("realloc: %r");
		notes[nnotes++] = r->note;
		r->note->level = nnotes;
	}
	return r->note;
}

/* past the ] of a label that begins at p, after its [ */
static char*
labelend(char *p)
{
	char *q;

	for(q = p; *q != ']'; q++){
		if(*q == '\0' || *q == '[' || q-p > 999)
			return nil;
		if(*q == '\\' && q[1] != '\0')
			q++;
	}
	return q+1;
}

static char*
destination(char *p, char **url)
{
	char *q;
	int depth;

	if(*p == '<'){
		for(q = p+1; *q != '>'; q++){
			if(*q == '\0' || *q == '\n' || *q == '<')
				return nil;
			if(*q == '\\' && strchr(punct, q[1]) != nil && q[1] != '\0')
				q++;
		}
		*url = unescape(p+1, q-p-1);
		return q+1;
	}
	depth = 0;
	for(q = p; (uchar)*q > ' ' && *q != 0x7F; q++){
		if(*q == '\\' && q[1] != '\0' && strchr(punct, q[1]) != nil)
			q++;
		else if(*q == '('){
			if(++depth > 32)
				return nil;
		}else if(*q == ')' && depth-- == 0)
			break;
	}
	if(depth > 0)
		return nil;
	*url = unescape(p, q-p);
	return q;
}

static char*
linktitle(char *p, char **title)
{
	int c;
	char *q;

	c = *p;
	if(c != '"' && c != '\'' && c != '(')
		return nil;
	if(c == '(')
		c = ')';
	for(q = p+1; *q != c; q++){
		if(*q == '\0' || c == ')' && *q == '(')
			return nil;
		if(*q == '\\' && q[1] != '\0')
			q++;
	}
	*title = unescape(p+1, q-p-1);
	return q+1;
}

static char*
lineend(char *p)
{
	while(*p == ' ' || *p == '\t')
		p++;
	if(*p == '\n')
		return p+1;
	return *p == '\0' ? p : nil;
}

/* take a definition of a link off the start of a paragraph */
int
refdef(Str *s)
{
	char *p, *q, *e, *t, *label, *url, *title;

	p = sstr(s);
	while(*p == ' ')
		p++;
	if(*p != '[')
		return 0;
	q = labelend(p+1);
	if(q == nil || *q != ':')
		return 0;
	label = normal(p+1, q-p-2);
	if(*label == '\0')
		return 0;
	p = white1(q+1);
	q = destination(p, &url);
	if(q == nil || q == p)
		return 0;
	title = nil;
	e = lineend(q);
	p = white1(q);
	if(p != q && (t = linktitle(p, &title)) != nil && (t = lineend(t)) != nil)
		e = t;
	else
		title = nil;
	if(e == nil)
		return 0;
	addref(label, url, title, nil);
	s->n -= e - s->s;
	memmove(s->s, e, s->n+1);
	return 1;
}

static int
isbreak(Rune r)
{
	return r == 0 || isspacerune(r) || r == 0xA0;
}

static int
ispunct1(Rune r)
{
	if(r < Runeself)
		return r != 0 && strchr(punct, r) != nil;
	return !isalpharune(r) && !isspacerune(r) && r != 0xA0 && !isdigitrune(r);
}

static Rune
runebefore(char *p)
{
	Rune r;

	if(p == beg)
		return 0;
	do
		p--;
	while(p > beg && (*p & 0xC0) == 0x80);
	chartorune(&r, p);
	return r;
}

static void
delimrun(void)
{
	Delim *d;
	Rune before, after;
	int c, n, left, right;

	c = *cp;
	for(n = 0; cp[n] == c; n++)
		;
	before = runebefore(cp);
	chartorune(&after, cp+n);
	left = !isbreak(after) && (!ispunct1(after) || isbreak(before) || ispunct1(before));
	right = !isbreak(before) && (!ispunct1(before) || isbreak(after) || ispunct1(after));

	d = emalloc(sizeof *d);
	d->text = fixedtext(cp, n);
	d->c = c;
	d->n = n;
	d->orig = n;
	d->canopen = left;
	d->canclose = right;
	if(c == '_'){
		d->canopen = left && (!right || ispunct1(before));
		d->canclose = right && (!left || ispunct1(after));
	}
	if(c == '~' && n > 2){
		d->canopen = 0;
		d->canclose = 0;
	}
	d->prev = delims;
	if(delims != nil)
		delims->next = d;
	delims = d;
	cp += n;
}

static void
dropdelim(Delim *d)
{
	if(d->prev != nil)
		d->prev->next = d->next;
	if(d->next != nil)
		d->next->prev = d->prev;
	else
		delims = d->prev;
}

static int
matches(Delim *o, Delim *c)
{
	if(o->c != c->c || !o->canopen)
		return 0;
	if(o->c == '~')
		return o->n == c->n;
	if((o->canclose || c->canopen) && (o->orig + c->orig)%3 == 0)
		return o->orig%3 == 0 && c->orig%3 == 0;
	return 1;
}

static void
shorten(Delim *d, int n)
{
	d->n -= n;
	d->text->text.n -= n;
	d->text->text.s[d->text->text.n] = '\0';
	if(d->n == 0){
		unlinknode(d->text);
		dropdelim(d);
	}
}

/* pair the runs above bottom, making Emph, Strong and Strike of them */
static void
emphasis(Delim *bottom)
{
	Delim *o, *c, *d;
	Node *n, *t, *next;
	int k;

	c = delims;
	while(c != nil && c->prev != bottom)
		c = c->prev;
	while(c != nil){
		if(!c->canclose){
			c = c->next;
			continue;
		}
		for(o = c->prev; o != nil && o != bottom; o = o->prev)
			if(matches(o, c))
				break;
		if(o == nil || o == bottom){
			d = c->next;
			if(!c->canopen)
				dropdelim(c);
			c = d;
			continue;
		}
		k = o->n >= 2 && c->n >= 2 ? 2 : 1;
		n = mknode(k == 2 ? Strong : Emph);
		if(c->c == '~'){
			n->type = Strike;
			k = c->n;
		}
		for(t = o->text->next; t != c->text; t = next){
			next = t->next;
			unlinknode(t);
			addnode(n, t);
		}
		insertafter(o->text, n);
		while(c->prev != o)
			dropdelim(c->prev);
		shorten(o, k);
		d = c->n == k ? c->next : c;
		shorten(c, k);
		c = d;
	}
	while(delims != nil && delims != bottom)
		dropdelim(delims);
}

static void
openbracket(int image)
{
	Bracket *b;

	b = emalloc(sizeof *b);
	b->text = fixedtext(cp, image+1);
	cp += image+1;
	b->image = image;
	b->active = 1;
	b->after = cp;
	b->delim = delims;
	b->prev = brackets;
	brackets = b;
}

/* (url "title") at p; past it, or nil */
static char*
inlinelink(char *p, char **url, char **title)
{
	char *q;

	if(*p != '(')
		return nil;
	p = white(p+1);
	q = destination(p, url);
	if(q == nil)
		return nil;
	p = white(q);
	if(p != q && (q = linktitle(p, title)) != nil)
		p = white(q);
	return *p == ')' ? p+1 : nil;
}

static char*
reflink(Bracket *b, char *p, char **url, char **title)
{
	char *e, *label;
	Ref *r;

	e = *p == '[' ? labelend(p+1) : nil;
	if(e != nil && e > p+2)
		label = normal(p+1, e-p-2);
	else{
		if(labelend(b->after) != p)
			return nil;
		label = normal(b->after, p-1-b->after);
		if(e == nil)
			e = p;
	}
	r = findref(label);
	if(r == nil || r->url == nil)
		return nil;
	*url = r->url;
	*title = r->title;
	return e;
}

static int
noteref(Bracket *b, char *p)
{
	Node *n;
	char *label;

	if(b->image || b->after[0] != '^' || p-1 == b->after+1)
		return 0;
	label = smprint("%.*s", (int)(p-1-b->after)-1, b->after+1);
	n = findnote(label);
	if(n == nil)
		return 0;
	while(b->text->next != nil)
		unlinknode(b->text->next);
	b->text->type = Noteref;
	b->text->level = n->level;
	delims = b->delim;
	if(delims != nil)
		delims->next = nil;
	return 1;
}

static void
closebracket(void)
{
	Bracket *b;
	Node *n, *t, *next;
	char *p, *url, *title;

	b = brackets;
	cp++;
	if(b == nil){
		addtextn("]", 1);
		return;
	}
	brackets = b->prev;
	if(!b->active){
		addtextn("]", 1);
		return;
	}
	if(noteref(b, cp))
		return;
	url = nil;
	title = nil;
	p = inlinelink(cp, &url, &title);
	if(p == nil){
		title = nil;
		p = reflink(b, cp, &url, &title);
	}
	if(p == nil){
		addtextn("]", 1);
		return;
	}
	cp = p;
	n = mknode(b->image ? Picture : Link);
	n->info = url;
	n->title = title;
	for(t = b->text->next; t != nil; t = next){
		next = t->next;
		unlinknode(t);
		addnode(n, t);
	}
	insertafter(b->text, n);
	unlinknode(b->text);
	emphasis(b->delim);
	if(!b->image)
		for(b = brackets; b != nil; b = b->prev)
			if(!b->image)
				b->active = 0;		/* no links in links */
}

static void
codespan(void)
{
	Node *n;
	char *p, *e;
	int len, i, all;

	for(len = 0; cp[len] == '`'; len++)
		;
	for(p = cp+len; ; p += i){
		p = strchr(p, '`');
		if(p == nil){
			addtextn(cp, len);
			cp += len;
			return;
		}
		for(i = 0; p[i] == '`'; i++)
			;
		if(i == len)
			break;
	}
	e = p;
	p = cp+len;
	cp = e+len;
	n = addtype(Codespan);
	all = 1;
	for(; p < e; p++){
		if(*p != ' ' && *p != '\n')
			all = 0;
		sputc(&n->text, *p == '\n' ? ' ' : *p);
	}
	p = n->text.s;
	if(!all && p[0] == ' ' && p[n->text.n-1] == ' '){
		n->text.n -= 2;
		memmove(p, p+1, n->text.n);
		p[n->text.n] = '\0';
	}
}

/*
 * $x$, $`x`$ or $$x$$.  As on GitHub, the first $ has no space
 * after it and the last none before, nor a digit after.
 */
static int
mathspan(void)
{
	Node *n;
	char *p, *e;
	int display;

	display = cp[1] == '$';
	p = cp+1+display;
	if(*p == '\0' || *p == '$')
		return 0;
	if(!display && *p == '`'){
		p++;
		e = strstr(p, "`$");
		if(e == nil)
			return 0;
		n = addtype(Mathspan);
		sputn(&n->text, p, e-p);
		cp = e+2;
		return 1;
	}
	if(!display && white(p) != p)
		return 0;
	if(isalnum((uchar)runebefore(cp)) && runebefore(cp) < Runeself)
		return 0;
	for(e = p; *e != '$'; e++){
		if(*e == '\0')
			return 0;
		if(*e == '\\' && e[1] != '\0')
			e++;
	}
	if(display && e[1] != '$')
		return 0;
	if(!display && (strchr(" \t\n", e[-1]) != nil || isdigit((uchar)e[1])))
		return 0;
	n = addtype(Mathspan);
	n->display = display;
	sputn(&n->text, p, e-p);
	cp = e+1+display;
	return 1;
}

static char*
attribute(char *p)
{
	char *q;

	q = white(p);
	if(q == p || !isalpha((uchar)*q) && *q != '_' && *q != ':')
		return nil;
	while(isalnum((uchar)*q) || *q != '\0' && strchr("_.:-", *q) != nil)
		q++;
	p = white(q);
	if(*p != '=')
		return q;
	p = white(p+1);
	if(*p == '"' || *p == '\''){
		q = strchr(p+1, *p);
		return q == nil ? nil : q+1;
	}
	for(q = p; *q != '\0' && strchr(" \t\n\"'=<>`", *q) == nil; q++)
		;
	return q == p ? nil : q;
}

/* past the tag, comment or declaration at p, or nil if it isn't one */
char*
htmltag(char *p)
{
	char *q, *e;

	if(strncmp(p, "<!-->", 5) == 0)
		return p+5;
	if(strncmp(p, "<!--->", 6) == 0)
		return p+6;
	if(strncmp(p, "<!--", 4) == 0){
		q = strstr(p+4, "-->");
		return q == nil ? nil : q+3;
	}
	if(strncmp(p, "<![CDATA[", 9) == 0){
		q = strstr(p, "]]>");
		return q == nil ? nil : q+3;
	}
	if(p[1] == '?'){
		q = strstr(p+2, "?>");
		return q == nil ? nil : q+2;
	}
	if(p[1] == '!' && isalpha((uchar)p[2])){
		q = strchr(p, '>');
		return q == nil ? nil : q+1;
	}
	e = p[1] == '/' ? p+2 : p+1;
	if(!isalpha((uchar)*e))
		return nil;
	while(isalnum((uchar)*e) || *e == '-')
		e++;
	if(p[1] != '/'){
		while((q = attribute(e)) != nil)
			e = q;
		e = white(e);
		if(*e == '/')
			e++;
	}else
		e = white(e);
	return *e == '>' ? e+1 : nil;
}

static void
addlink(char *pre, char *p, int n)
{
	Node *l, *t;

	l = addtype(Link);
	l->info = smprint("%s%.*s", pre, n, p);
	t = mknode(Text);
	sputn(&t->text, p, n);
	addnode(l, t);
}

/* length of an address like user@host.dom at p */
static int
mailaddr(char *p)
{
	char *q, *e;

	for(q = p; isalnum((uchar)*q) || *q != '\0' && strchr(".!#$%&'*+/=?^_`{|}~-", *q) != nil; q++)
		;
	if(q == p || *q != '@')
		return 0;
	do{
		e = q+1;
		if(!isalnum((uchar)*e))
			return 0;
		for(q = e; isalnum((uchar)*q) || *q == '-'; q++)
			;
		if(q[-1] == '-' || q-e > 63)
			return 0;
	}while(*q == '.');
	return q-p;
}

static void
lessthan(void)
{
	Node *n;
	char *p;
	int i;

	i = mailaddr(cp+1);
	if(i > 0 && cp[1+i] == '>'){
		addlink("mailto:", cp+1, i);
		cp += i+2;
		return;
	}
	p = cp+1;
	if(isalpha((uchar)*p))
		while(isalnum((uchar)*p) || *p == '+' || *p == '.' || *p == '-')
			p++;
	i = p-cp-1;
	if(*p == ':' && i >= 2 && i <= 32){
		while((uchar)*p > ' ' && *p != '<' && *p != '>')
			p++;
		if(*p == '>'){
			addlink("", cp+1, p-cp-1);
			cp = p+1;
			return;
		}
	}
	p = htmltag(cp);
	if(p == nil){
		addtextn(cp++, 1);
		return;
	}
	n = addtype(Rawhtml);
	sputn(&n->text, cp, p-cp);
	cp = p;
}

/* a bare http://... or www... in the text */
static int
barelink(void)
{
	char *p, *e;
	int c, depth;

	c = runebefore(cp);
	if(c != 0 && !isbreak(c) && strchr("*_~(", c) == nil)
		return 0;
	if(strncmp(cp, "http://", 7) == 0 || strncmp(cp, "https://", 8) == 0)
		p = strstr(cp, "://") + 3;
	else if(strncmp(cp, "www.", 4) == 0)
		p = cp+4;
	else
		return 0;
	if(!isalnum((uchar)*p))
		return 0;
	depth = 0;
	for(e = p; (uchar)*e > ' ' && *e != '<'; e++)
		if(*e == '(')
			depth++;
		else if(*e == ')')
			depth--;
	while(e > p && strchr("?!.,:*_~'\";)", e[-1]) != nil){
		if(e[-1] == ')' && depth++ >= 0)
			break;
		e--;
	}
	addlink(*cp == 'w' ? "http://" : "", cp, e-cp);
	cp = e;
	return 1;
}

static void
newline(void)
{
	Node *n;
	int i, hard;

	n = parent->last;
	hard = 0;
	if(n != nil && n->type == Text && n->open){
		for(i = 0; n->text.n > 0 && n->text.s[n->text.n-1] == ' '; i++)
			n->text.s[--n->text.n] = '\0';
		hard = i >= 2;
	}
	addtype(hard ? Hardbreak : Softbreak);
	cp++;
	while(*cp == ' ' || *cp == '\t')
		cp++;
}

static void
backslash(void)
{
	if(cp[1] == '\n'){
		cp++;
		newline();
		parent->last->type = Hardbreak;
		return;
	}
	if(cp[1] != '\0' && strchr(punct, cp[1]) != nil)
		cp++;
	addtextn(cp++, 1);
}

/* turn n's text into nodes under it */
void
inlines(Node *n)
{
	Str s;
	int i;

	parent = n;
	delims = nil;
	brackets = nil;
	beg = sstr(&n->text);
	cp = beg;
	while(*cp != '\0'){
		switch(*cp){
		case '\\':
			backslash();
			continue;
		case '\n':
			newline();
			continue;
		case '`':
			codespan();
			continue;
		case '*':
		case '_':
		case '~':
			delimrun();
			continue;
		case '[':
			openbracket(0);
			continue;
		case '!':
			if(cp[1] != '[')
				break;
			openbracket(1);
			continue;
		case ']':
			closebracket();
			continue;
		case '<':
			lessthan();
			continue;
		case '&':
			memset(&s, 0, sizeof s);
			i = entity(&s, cp);
			if(i == 0)
				break;
			addtextn(s.s, s.n);
			cp += i;
			continue;
		case '$':
			if(mathspan())
				continue;
			break;
		case 'h':
		case 'w':
			if(barelink())
				continue;
			break;
		}
		addtextn(cp++, 1);
	}
	emphasis(nil);
}
