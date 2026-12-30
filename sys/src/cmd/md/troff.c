/*
 * The troff writer, for -ms and for -man.
 *
 * One file serves troff and nroff.  What nroff can't draw, that is
 * equations, diagrams and pictures, is there twice, once for each,
 * under .ie n and .el.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

enum
{
	Bold = 1,
	Italic = 2,
	Literal = 4,

	Textwidth = 72,		/* columns a table may take before its cells are folded */
};

static Str	out;
static int	man;
int	hasmath;	/* $ is eqn's delimiter */
static int	want;		/* the font for what comes */
static int	curfont;	/* set last */
static int	basefont;	/* of the text around */
static int	oneline;	/* in an argument or on the line after .TP */
static int	intable;	/* where there is no room for addresses */
static int	quoting;	/* in quotes */
static int	skipspace;	/* the end of line did for it */
static int	depth;		/* of lists */
static int	indented;	/* in a list, a quote or a definition */
static int	nprinted;		/* notes printed */
static int	noting;
static int	toplevel;	/* level of the headings that become .SH */
static int	seen;		/* the note referred to last */

static void	blocks(Node*);
static void	block(Node*);
static void	inlines1(Node*);

static void
put(char *s)
{
	sputs(&out, s);
}

static int
atbol(void)
{
	return out.n == 0 || out.s[out.n-1] == '\n';
}

static void
newline(void)
{
	if(!atbol())
		put("\n");
}

/* a request or macro, on a line of its own */
static void
req(char *fmt, ...)
{
	va_list arg;
	char *s;

	newline();
	va_start(arg, fmt);
	s = vsmprint(fmt, arg);
	va_end(arg);
	put(s);
	put("\n");
	free(s);
}

static void
setfont(void)
{
	static char *ms[] = {"1", "3", "2", "4"};
	int f;

	f = want;
	if(f == curfont)
		return;
	curfont = f;
	if(f & Literal)
		put(man ? "\\f5" : "\\*(Cw");
	else{
		put("\\f");
		put(ms[f]);
	}
}

/* text that troff takes literally */
static void
literal(char *s)
{
	Rune r;
	int n;

	for(; *s != '\0'; s += n){
		n = chartorune(&r, s);
		if(atbol() && (r == '.' || r == '\''))
			put("\\&");
		switch(r){
		case '\\':
			put("\\e");
			break;
		case '$':
			put(hasmath ? "\\*(Do" : "$");
			break;
		case '"':
			put(quoting ? "\"\"" : "\"");
			break;
		case 0xA0:
			put("\\ ");
			break;
		case 0xAD:
			put("\\%");
			break;
		case '\n':
			put(oneline ? " " : "\n");
			break;
		default:
			sputn(&out, s, n);
		}
	}
}

static void
text(char *s)
{
	if(skipspace && *s == ' ')
		s++;
	skipspace = 0;
	if(*s == '\0')
		return;
	if(atbol() && *s == ' ')
		s++;
	if(atbol() && (*s == '.' || *s == '\''))	/* one after \f is a request, too */
		put("\\&");
	setfont();
	literal(s);
}

static void
resetfont(void)
{
	want = basefont;
	setfont();
}

static void
styled(Node *n, int style)
{
	int old;

	old = want;
	want |= style;
	inlines1(n);
	want = old;
}

/* does what comes after n start with a space, or a new line? */
static int
spacefollows(Node *n)
{
	Node *t;

	for(; n != nil; n = n->parent){
		if(n->type < Text)
			return 1;
		if(n->next != nil)
			break;
	}
	if(n == nil)
		return 1;
	t = n->next;
	return t->type == Softbreak || t->type == Hardbreak || t->type == Text && *sstr(&t->text) == ' ';
}

/*
 * end the line, for requests between two words, or in the middle of
 * one: \c then has the next line go on where this one stops
 */
static void
breakline(void)
{
	if(atbol())
		return;
	if(out.s[out.n-1] == ' '){
		out.s[out.n-1] = '\n';
		return;
	}
	put("\\c\n");
}

static void
blockmath(char *s)
{
	Math *m;
	Str t;
	char *l, *e;

	resetfont();
	m = parsemath(s);
	memset(&t, 0, sizeof t);
	plainmath(&t, m);
	req(".ie n \\{\\");
	if(man)
		req(".PP");
	else
		req(".sp");
	req(".in +4n\n.nf");
	for(l = sstr(&t); l != nil; l = e){
		e = strchr(l, '\n');
		if(e != nil)
			*e++ = '\0';
		literal(l);
		put("\n");
	}
	req(".fi\n.in -4n");
	req(man ? ".PP\n.\\}" : ".sp\n.\\}");
	memset(&t, 0, sizeof t);
	eqn(&t, m, 1);
	req(".el \\{\\");
	if(man)
		req(".PP\n.ce");
	req(".EQ\n%s\n.EN", sstr(&t));
	if(man)
		req(".PP");
	req(".\\}");
}

static void
mathspan(Node *n)
{
	Math *m;
	Str t;
	char *go;

	if(n->display && !oneline){
		newline();
		blockmath(sstr(&n->text));
		skipspace = 1;
		return;
	}
	m = parsemath(sstr(&n->text));
	memset(&t, 0, sizeof t);
	plainmath(&t, m);
	if(oneline){
		text(sstr(&t));
		return;
	}
	breakline();
	go = spacefollows(n) ? "" : "\\c";
	put(".ie n \\&");
	literal(sstr(&t));
	put(go);
	memset(&t, 0, sizeof t);
	eqn(&t, m, 0);
	req(".el \\{\\");
	req("$%s $%s", sstr(&t), go);
	req(".\\}");
	skipspace = 1;
}

/* the diagram drawn for troff and in characters for nroff */
static void
diagram(Diagram *d)
{
	Str t;
	char *l, *e;
	double ht;

	memset(&t, 0, sizeof t);
	boxchars(&t, d);
	resetfont();
	req(".ie n \\{\\");
	req(man ? ".IP\n.nf" : ".LP\n.nf");
	if(d->h < 50)
		req(".ne %d", d->h);
	req(".ft 5");
	for(l = sstr(&t); *l != '\0'; l = e){
		e = strchr(l, '\n');
		*e++ = '\0';
		literal(l);
		put("\n");
	}
	req(".ft 1\n.fi\n.\\}");
	memset(&t, 0, sizeof t);
	ht = pic(&t, d);
	req(".el \\{\\");
	if(man)
		req(".IP\n.ne %.2fi", ht);
	else
		req(".KS");
	put(sstr(&t));
	if(!man)
		req(".KE");
	req(".\\}");
}

/* the picture and the inches it takes on the page */
static Pict*
pictsize(Node *n, double *w, double *h)
{
	Pict *p;
	double max;

	if(n->pict == nil)
		n->pict = picture(n->info);
	p = n->pict;
	if(p == nil)
		return nil;
	*w = p->wid/72.;
	*h = p->ht/72.;
	max = indented ? 5 : 6;
	if(*w > max){
		*h *= max / *w;
		*w = max;
	}
	if(*h > 7.5){
		*w *= 7.5 / *h;
		*h = 7.5;
	}
	return p;
}

/*
 * A picture goes in as PostScript, by transparent lines that end up
 * in troff's output as they are, and is then placed as .BP does.
 */
static void
image(Node *n)
{
	Pict *p;
	char *alt, *s, *e;
	double w, h;

	alt = plaintext(n);
	p = oneline ? nil : pictsize(n, &w, &h);
	if(p == nil){
		text(smprint("[%s]", *alt == '\0' ? n->info : alt));
		if(*alt != '\0' && !intable && !(oneline && man)){
			text(" ");
			put("\\%");	/* in one piece, to be plumbed */
			text(n->info);
		}
		return;
	}
	resetfont();
	newline();
	put(".ie n \\&[");
	literal(*alt == '\0' ? n->info : alt);
	put("]");
	if(*alt != '\0'){
		put(" \\%");
		literal(n->info);
	}
	put("\n");
	req(".el \\{\\\n.br");
	req("\\!x X InlinePicture %s %d", p->name, p->eps.n);
	for(s = sstr(&p->eps); *s != '\0'; s = e){
		e = strchr(s, '\n');
		*e++ = '\0';
		put("\\!");
		for(; *s != '\0'; s++)
			if(*s == '\\')
				put("\\\\");
			else
				sputc(&out, *s);
		put("\n");
	}
	req(".sp .5\n.ne %.3fi", h);
	req(".nr Px (\\n(.lu-\\n(.iu-%.3fi)/2u", w);
	req("\\X'PI:\\n(.o:\\n(.i:\\n(.l:\\n(.t:%s:%.3fi,%.3fi,0,\\n(Pxu:'\\c", p->name, h, w);
	req(".sp %.3fi\n.sp .5", h);
	req(".\\}");
	skipspace = 1;
}

static void
linked(Node *n)
{
	inlines1(n);
	if(strstr(n->info, "://") == nil || intable || oneline && man)
		return;
	if(strcmp(plaintext(n), n->info) == 0 || strstr(n->info, plaintext(n)) != nil)
		return;
	want = basefont;
	text(smprint(" (%s)", n->info));
}

static void
inline1(Node *n)
{
	int old;

	switch(n->type){
	case Text:
		text(sstr(&n->text));
		break;
	case Softbreak:
		if(oneline)
			text(" ");
		else
			newline();
		skipspace = 0;
		break;
	case Hardbreak:
		if(oneline)
			text(" ");
		else
			req(".br");
		skipspace = 0;
		break;
	case Codespan:
		old = want;
		want = Literal;
		text(sstr(&n->text));
		want = old;
		break;
	case Emph:
		styled(n, Italic);
		break;
	case Strong:
		styled(n, Bold);
		break;
	case Strike:
		text("~~");
		inlines1(n);
		text("~~");
		break;
	case Link:
		old = want;
		linked(n);
		want = old;
		break;
	case Picture:
		image(n);
		break;
	case Rawhtml:
		if(cistrncmp(sstr(&n->text), "<br", 3) == 0 && !oneline)
			req(".br");
		break;
	case Mathspan:
		mathspan(n);
		break;
	case Noteref:
		setfont();
		put(smprint("\\*(n[%d\\*(n]", n->level));
		if(n->level > seen)
			seen = n->level;
		break;
	}
}

static void
inlines1(Node *n)
{
	for(n = n->child; n != nil; n = n->next)
		inline1(n);
}

static void
textline(Node *n)
{
	skipspace = 0;
	want = basefont;
	inlines1(n);
	resetfont();
	newline();
	skipspace = 0;
}

/* n on one line, and in a form that fits into quotes if it goes there */
static char*
argument(Node *n, int quoted)
{
	Str save;
	char *s;

	save = out;
	memset(&out, 0, sizeof out);
	put("x");		/* not at the beginning of a line */
	oneline = 1;
	quoting = quoted;
	skipspace = 0;
	want = basefont;
	inlines1(n);
	resetfont();
	oneline = 0;
	quoting = 0;
	s = sstr(&out)+1;
	out = save;
	return s;
}

/* the notes that the last block referred to */
static void
footnotes(void)
{
	Node *n;

	if(man || noting)
		return;
	noting = 1;
	while(nprinted < seen && nprinted < nnotes){
		n = notes[nprinted++];
		req(".FS");
		put(smprint("\\*(n[%d\\*(n]\\ ", nprinted));
		for(n = n->child; n != nil; n = n->next)
			if(n->type == Para){
				textline(n);
				if(n->next != nil)
					req(".br");
			}else
				block(n);
		req(".FE");
	}
	noting = 0;
}

static Diagram*
asdiagram(Node *n)
{
	if(n->diagram == nil && n->fence && strcmp(n->info, "mermaid") == 0){
		n->diagram = mermaid(sstr(&n->text));
		if(n->diagram == nil)
			n->fence = 0;	/* it is shown as it is */
	}
	return n->diagram;
}

/* inches that n takes, if it can't be split between pages */
static double
unsplit(Node *n)
{
	Str t;
	Diagram *d;
	Node *r;
	double w, h;

	h = 0;
	if(n->type == Code && (d = asdiagram(n)) != nil){
		memset(&t, 0, sizeof t);
		h = pic(&t, d);
	}else if(n->type == Code)
		h = textlines(sstr(&n->text))/6.;
	else if(n->type == Para && n->child != nil && n->child->type == Picture)
		pictsize(n->child, &w, &h);
	else if(n->type == Table){	/* a long one may be split */
		for(r = n->child; r != nil; r = r->next)
			h += 1/6.;
		h += .2;
		if(h > 4)
			h = 0;
	}
	return h;
}

/* keep a heading on the page of what it is above */
static void
keep(Node *n)
{
	double h;

	if(n->next == nil)
		return;
	h = unsplit(n->next);
	if(h > 0 && h < 8)
		req(".if t .ne %.2fi", h+.7);
}

static void
heading(Node *n)
{
	int l;
	char *s, *q;

	keep(n);

	l = n->level - toplevel;
	if(l < 0)
		l = 0;
	if(man){
		if(l > 1){
			req(".PP");
			basefont = Bold;
			textline(n);
			basefont = 0;
			resetfont();
			newline();
			req(".PP");
			return;
		}
		s = argument(n, 1);
		if(l == 0)
			for(q = s; *q != '\0'; q++){
				if(*q == '\\')
					break;
				*q = toupper(*q);
			}
		req(l == 0 ? ".SH \"%s\"" : ".SS \"%s\"", s);
		return;
	}
	if(numbered)
		req(".NH %d", l+1);
	else
		req(".SH");
	basefont = l < 3 ? Bold : Bold|Italic;
	curfont = Bold;
	if(l < 2)
		put(l == 0 ? "\\s+2" : "\\s+1");
	textline(n);
	if(l < 2){
		out.n--;
		put("\\s0\n");
	}
	basefont = 0;
	curfont = 0;
	req(".if n .ul 0\n.ft 1");	/* .ul 0 brings the old font back */
}

static void
lines(char *s)
{
	char *e;

	for(; *s != '\0'; s = e){
		e = strchr(s, '\n');
		if(e == nil)
			e = s + strlen(s);
		else
			*e++ = '\0';
		literal(s);
		put("\n");
	}
}

/* lines as they are, in the font for examples */
static void
example(char *s)
{
	if(man){
		req(".IP\n.EX");
		lines(s);
		req(".EE");
		return;
	}
	if(indented)
		req(".RS");
	req(".P1");
	lines(s);
	req(".P2");
	if(indented)
		req(".RE");
}

static void
code(Node *n)
{
	static struct {
		char	*lang;
		char	*start;
		char	*end;
	} raw[] = {
		"eqn", ".EQ", ".EN",
		"pic", ".PS", ".PE",
		"grap", ".G1", ".G2",
		"tbl", ".TS", ".TE",
		nil,
	};
	Diagram *d;
	char *s, *i;
	int k;

	s = sstr(&n->text);
	i = n->fence ? n->info : "";
	d = asdiagram(n);
	if(d != nil){
		diagram(d);
		return;
	}
	if(strcmp(i, "math") == 0){
		blockmath(s);
		return;
	}
	for(k = 0; raw[k].lang != nil; k++)
		if(strcmp(i, raw[k].lang) == 0){
			/* nroff has only tables: it shows the others' source */
			i = estrdup(s);
			if(strcmp(raw[k].lang, "tbl") != 0){
				req(".ie n \\{\\");
				example(i);
				req(".\\}\n.el \\{\\");
			}
			req("%s", raw[k].start);
			put(s);
			req("%s", raw[k].end);
			if(strcmp(raw[k].lang, "tbl") != 0)
				req(".\\}");
			free(i);
			return;
		}
	example(s);
}

/*
 * .IP leaves space above; in a tight list only the first item has it.
 * The register Pn keeps the distance for the list at depth n.
 */
static void
list(Node *n)
{
	Node *i, *b;
	char *mark;
	int k, width;

	if(depth > 0)
		req(".RS");
	depth++;
	indented++;
	k = n->start;
	width = n->marker == '.' || n->marker == ')' ? 4 : 3;
	if(width == 4)
		for(i = n->child; i != nil; i = i->next)
			k++;
	if(k > 10 && width == 4)
		width = 5;
	k = n->start;
	for(i = n->child; i != nil; i = i->next){
		if(width == 3)
			mark = depth%2 ? "•" : "–";
		else
			mark = smprint("%d%c", k++, n->marker);
		if(i->task)
			mark = i->task == 'x' ? "[x]" : "[\\ ]";
		req(".IP %s %d", mark, i->task ? 4 : width);
		if(n->tight && i == n->child){
			if(man)
				req(".PD 0");
			else
				req(".nr P%d \\n(PD\n.nr PD 0", depth%10);
		}
		if(i->child == nil)
			req("\\&");
		for(b = i->child; b != nil; b = b->next)
			if(b->type == Para){
				if(b != i->child)
					req(n->tight ? ".br" : ".IP \"\" %d", width);
				textline(b);
			}else
				block(b);
		footnotes();
	}
	if(n->tight){
		if(man)
			req(".PD");
		else
			req(".nr PD \\n(P%du", depth%10);
	}
	indented--;
	depth--;
	if(depth > 0)
		req(".RE");
}

static void
definitions(Node *n)
{
	Node *i, *b;
	char *term;

	if(depth > 0)
		req(".RS");
	depth++;
	indented++;
	for(i = n->child; i != nil; i = i->next){
		if(i->type == Dterm){
			term = argument(i, !man);
			if(man){
				req(".TP");
				put("\\&");
				put(term);
				put("\n");
			}else{
				req(".IP \"%s\" 10", term);
				if(utfwidth(plaintext(i)) > 8)
					req(".br");
			}
			if(i->next != nil && i->next->type == Dterm)
				req(".br");
			continue;
		}
		if(i->prev != nil && i->prev->type == Ddef)
			req(man ? ".IP" : ".IP \"\" 10");
		for(b = i->child; b != nil; b = b->next)
			if(b->type == Para){
				if(b != i->child)
					req(man ? ".IP" : ".IP \"\" 10");
				textline(b);
			}else
				block(b);
		footnotes();
	}
	indented--;
	depth--;
	if(depth > 0)
		req(".RE");
}

static void
quote(Node *n)
{
	Node *b;

	for(b = n->child; b != nil; b = b->next)
		if(b->type != Para)
			break;
	if(b == nil && !man && depth == 0){
		for(b = n->child; b != nil; b = b->next){
			req(".QP");
			textline(b);
		}
		return;
	}
	req(".RS");
	indented++;
	blocks(n);
	indented--;
	req(".RE");
}

static int
hastype(Node *n, int type)
{
	if(n->type == type)
		return 1;
	for(n = n->child; n != nil; n = n->next)
		if(hastype(n, type))
			return 1;
	return 0;
}

/*
 * widths in columns of a table's columns: what the longest cell takes,
 * or for those that would make it too wide a share of the page
 */
static void
colwidths(Node *t, int *width, int *folded)
{
	Node *r, *c;
	int i, w, sum, left, n, share, more;

	for(i = 0; i < t->level; i++){
		width[i] = 1;
		folded[i] = 0;
	}
	for(r = t->child; r != nil; r = r->next){
		i = 0;
		for(c = r->child; c != nil; c = c->next){
			w = utfwidth(plaintext(c));
			if(w > width[i])
				width[i] = w;
			i++;
		}
	}
	sum = 3*(t->level-1);
	for(i = 0; i < t->level; i++)
		sum += width[i];
	if(sum <= Textwidth)
		return;
	left = Textwidth - 3*(t->level-1);
	n = t->level;
	share = left/n;
	do{		/* narrow ones keep their width, the rest share what is left */
		more = 0;
		for(i = 0; i < t->level; i++)
			if(!folded[i] && width[i] <= share){
				folded[i] = -1;
				left -= width[i];
				n--;
				more = 1;
			}
		if(n > 0)
			share = left/n;
	}while(more && n > 0);
	for(i = 0; i < t->level; i++)
		if(folded[i] < 0)
			folded[i] = 0;
		else{
			folded[i] = 1;
			width[i] = share < 8 ? 8 : share;
		}
}

static void
table(Node *n)
{
	static char *align = "llcr";
	Node *r, *c;
	int *width, *folded, i;
	double h;
	char *s;

	width = emalloc(n->level*sizeof width[0]);
	folded = emalloc(n->level*sizeof folded[0]);
	colwidths(n, width, folded);
	if(man)
		req(".PP");
	h = unsplit(n);
	if(h > 0)
		req(".if t .ne %.2fi", h);
	if(!man)
		req(".nr mJ \\n(.j");	/* cells change it */
	req(".TS");
	if(!man && !indented)
		req("center;");
	i = 0;
	for(c = n->child->child; c != nil; c = c->next){
		put(smprint("%cf3", align[c->align]));
		if(folded[i])
			put(smprint("w(%.2fi)", width[i]*6./Textwidth));
		i++;
		put(c->next != nil ? " " : "\n");
	}
	i = 0;
	for(c = n->child->child; c != nil; c = c->next){
		put(smprint("%c", align[c->align]));
		if(folded[i])
			put(smprint("w(%.2fi)", width[i]*6./Textwidth));
		i++;
		put(c->next != nil ? " " : ".\n");
	}
	intable = 1;
	for(r = n->child; r != nil; r = r->next){
		if(r->header)
			put("_\n");
		i = 0;
		basefont = r->header ? Bold : 0;
		curfont = basefont;
		for(c = r->child; c != nil; c = c->next){
			if(folded[i] && utfwidth(plaintext(c)) > width[i] || hastype(c, Mathspan) || hastype(c, Picture)){
				put("T{\n.na\n");
				textline(c);
				put("T}");
			}else{
				s = argument(c, 0);
				if(*s == '.' || strcmp(s, "_") == 0 || strcmp(s, "=") == 0 || strncmp(s, "T{", 2) == 0)
					put("\\&");
				put(s);
			}
			i++;
			put(c->next != nil ? "\t" : "\n");
		}
		basefont = 0;
		curfont = 0;
		if(r->header)
			put("_\n");
	}
	intable = 0;
	put("_\n.TE\n");
	if(!man)
		req(".ad \\n(mJ");
}

static void
block(Node *n)
{
	switch(n->type){
	case Quote:
		quote(n);
		break;
	case List:
		list(n);
		break;
	case Code:
		code(n);
		break;
	case Mathblock:
		blockmath(sstr(&n->text));
		break;
	case Html:
		if(strncmp(sstr(&n->text), "<!--", 4) != 0)
			warn("HTML left out: %.*s", (int)strcspn(n->text.s, "\n"), n->text.s);
		break;
	case Para:
		if(utflen(plaintext(n)) < 200)
			keep(n);
		req(indented ? ".LP" : ".PP");
		textline(n);
		break;
	case Head:
		heading(n);
		break;
	case Rule:
		if(man)
			req(".PP");
		else
			req(".LP");
		req("\\l'\\n(.lu-\\n(.iu'\n.br");
		break;
	case Table:
		table(n);
		break;
	case Dlist:
		definitions(n);
		break;
	}
	if(!indented)
		footnotes();
}

static void
blocks(Node *n)
{
	for(n = n->child; n != nil; n = n->next)
		block(n);
}

/* name(section) or name section in s */
static int
manname(char *s, char **name, char **section)
{
	char *p, *e;

	while(*s == ' ')
		s++;
	p = s + strcspn(s, " (");
	if(p == s || *p == '\0')
		return 0;
	e = p + strspn(p, " (");
	if(!isdigit((uchar)*e))
		return 0;
	*name = smprint("%.*s", (int)(p-s), s);
	*section = smprint("%.*s", (int)strcspn(e, " )"), e);
	return 1;
}

static void
upper(char *s)
{
	for(; *s != '\0'; s++)
		*s = toupper(*s);
}

static void
manheader(Node *doc)
{
	char *name, *section, *s;
	Node *h;

	name = nil;
	section = meta.section;
	h = doc->child;
	if(h != nil && h->type == Head && h->level == 1 && manname(plaintext(h), &name, &s)){
		unlinknode(h);
		section = s;
	}
	if(meta.title != nil && !manname(meta.title, &name, &section))
		name = meta.title;
	if(name == nil){	/* like name.1.md */
		s = strrchr(file, '/');
		name = estrdup(s == nil ? file : s+1);
		s = strchr(name, '.');
		if(s != nil){
			*s++ = '\0';
			if(isdigit((uchar)*s) && section == nil)
				section = smprint("%.*s", (int)strcspn(s, "."), s);
		}
	}
	name = estrdup(name);
	upper(name);
	req(".TH %s %s", name, section == nil ? "1" : section);
}

static void
msheader(Node *doc)
{
	Node *h;
	char *a, *e;

	h = doc->child;
	if(meta.title == nil && h != nil && h->type == Head && h->level == 1)
		unlinknode(h);
	else
		h = nil;
	if(meta.date != nil)
		req(".DA %s", meta.date);
	else
		req(".ND");
	if(meta.title != nil || h != nil){
		req(".TL");
		basefont = Bold;
		curfont = Bold;
		if(h != nil)
			textline(h);
		else
			literal(meta.title);
		newline();
		basefont = 0;
		curfont = 0;
	}
	for(a = meta.author; a != nil; a = e){
		e = strchr(a, ',');
		if(e != nil)
			*e++ = '\0';
		while(*a == ' ')
			a++;
		req(".AU");
		literal(a);
		newline();
	}
	if(meta.abstract != nil){
		req(".AB");
		literal(meta.abstract);
		req(".AE");
	}
}

static int
minlevel(Node *doc)
{
	Node *n;
	int l;

	l = 6;
	for(n = doc->child; n != nil; n = n->next)
		if(n->type == Head && n->level < l)
			l = n->level;
	return l;
}

void
troff(Node *doc, int isman)
{
	int i;

	man = isman;
	hasmath = hastype(doc, Mathspan);
	if(hasmath)
		req(".ds Do $\n.if t \\{\\\n.EQ\ndelim $$\n.EN\n.\\}");
	if(nnotes > 0){
		req(".ie n \\{\\\n.ds n[ [\n.ds n] ]\n.\\}");
		req(".el \\{\\\n.ds n[ \\v'-.35m'\\s-3\n.ds n] \\s+3\\v'.35m'\n.\\}");
	}
	if(man)
		manheader(doc);
	else{
		req(".ie n .ds Cw \\f5\n.el .ds Cw \\f(CW");
		msheader(doc);
	}
	toplevel = minlevel(doc);
	if(!man && doc->child != nil && doc->child->type != Head && doc->child->type != Para)
		req(".LP");
	blocks(doc);
	if(man && nnotes > 0){
		req(".SH NOTES");
		for(i = 0; i < nnotes; i++){
			req(".IP %d. 4", i+1);
			indented = 1;
			textline(notes[i]->child);
			for(doc = notes[i]->child->next; doc != nil; doc = doc->next)
				block(doc);
			indented = 0;
		}
	}
	if(!man && doc->child == nil)
		req(".LP");	/* or ms never prints a title alone */
	newline();
	Bwrite(bout, sstr(&out), out.n);
}
