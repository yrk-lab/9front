/*
 * Blocks, by the method of the CommonMark spec: each line is matched
 * against the open blocks, may start new ones, and what is left of it
 * is text of the innermost.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

Meta	meta;

static Node	*doc;
static Node	*tip;		/* innermost open block */
static int	lineno;

static char	*ln;		/* the line */
static int	off;		/* next byte of it */
static int	col;		/* and its column, tabs being 4 wide */
static int	parttab;	/* columns of the tab at off that are used */
static int	nsoff;		/* next byte that isn't white space */
static int	indent;		/* columns up to it */
static int	blank;

static char *blocktags[] = {
	"address", "article", "aside", "base", "basefont", "blockquote",
	"body", "caption", "center", "col", "colgroup", "dd", "details",
	"dialog", "dir", "div", "dl", "dt", "fieldset", "figcaption",
	"figure", "footer", "form", "frame", "frameset", "h1", "h2", "h3",
	"h4", "h5", "h6", "head", "header", "hr", "html", "iframe",
	"legend", "li", "link", "main", "menu", "menuitem", "nav",
	"noframes", "ol", "optgroup", "option", "p", "param", "search",
	"section", "summary", "table", "tbody", "td", "tfoot", "th",
	"thead", "title", "tr", "track", "ul", nil,
};

static char *rawtags[] = {
	"script", "pre", "style", "textarea", nil,
};

static void
findtext(void)
{
	int c;

	c = col;
	nsoff = off;
	for(;;){
		if(ln[nsoff] == ' ')
			c++;
		else if(ln[nsoff] == '\t')
			c += 4 - c%4;
		else
			break;
		nsoff++;
	}
	indent = c - col;
	blank = ln[nsoff] == '\0';
}

/* skip n bytes, or n columns */
static void
skip(int n, int columns)
{
	int w;

	while(n > 0 && ln[off] != '\0'){
		if(ln[off] != '\t'){
			off++;
			col++;
			n--;
			continue;
		}
		w = 4 - col%4;
		if(!columns){
			col += w;
			off++;
			n--;
			parttab = 0;
			continue;
		}
		if(w > n){
			parttab = 1;
			col += n;
			return;
		}
		parttab = 0;
		col += w;
		n -= w;
		off++;
	}
}

static int
isspacetab(int c)
{
	return c == ' ' || c == '\t';
}

/* the rest of the line goes to n's text */
static void
linetext(Node *n)
{
	int w;

	if(parttab){
		off++;
		for(w = 4 - col%4; w > 0; w--)
			sputc(&n->text, ' ');
		parttab = 0;
	}
	sputs(&n->text, ln+off);
	sputc(&n->text, '\n');
}

static int
cancontain(int p, int c)
{
	switch(p){
	case Doc:
	case Quote:
	case Item:
	case Ddef:
	case Note:
		return c != Item && c != Ddef;
	case List:
		return c == Item;
	case Dlist:
		return c == Ddef || c == Dterm;
	}
	return 0;
}

static int
endsblank(Node *n)
{
	while(n != nil){
		if(n->blank)
			return 1;
		if(n->type != List && n->type != Item)
			return 0;
		n = n->last;
	}
	return 0;
}

static int
istight(Node *list)
{
	Node *i, *b;

	for(i = list->child; i != nil; i = i->next){
		if(i->blank && i->next != nil)
			return 0;
		for(b = i->child; b != nil; b = b->next)
			if(endsblank(b) && (i->next != nil || b->next != nil))
				return 0;
	}
	return 1;
}

/* white lines at the end of indented code aren't part of it */
static void
chopblank(Str *s)
{
	int i, end;

	end = 0;
	for(i = 0; i < s->n; i++)
		if(strchr(" \t\n", s->s[i]) == nil)
			end = i+1;
	while(end < s->n && s->s[end] != '\n')
		end++;
	s->n = end;
	sputc(s, '\n');
}

static void
closeblock(Node *n)
{
	Node *p;

	n->open = 0;
	p = n->parent;
	switch(n->type){
	case Para:
		while(refdef(&n->text))
			;
		strim(&n->text);
		if(n->text.n == 0)
			unlinknode(n);
		break;
	case Code:
		if(!n->fence)
			chopblank(&n->text);
		break;
	case List:
		n->tight = istight(n);
		break;
	}
	tip = p;
}

/* a new open block in the innermost that can hold it */
static Node*
add(int type)
{
	Node *n;

	while(!cancontain(tip->type, type))
		closeblock(tip);
	n = mknode(type);
	n->line = lineno;
	addnode(tip, n);
	tip = n;
	return n;
}

static int
closesfence(Node *n, char *p)
{
	int i;

	for(i = 0; p[i] == n->fencec; i++)
		;
	if(i < n->fence)
		return 0;
	while(isspacetab(p[i]))
		i++;
	return p[i] == '\0';
}

/*
 * does the line go on with n, open since an earlier line?
 * -1 if it is the end of n and has nothing else.
 */
static int
continues(Node *n)
{
	int i;

	findtext();
	switch(n->type){
	case Quote:
		if(indent > 3 || ln[nsoff] != '>')
			return 0;
		skip(indent+1, 1);
		if(isspacetab(ln[off]))
			skip(1, 1);
		return 1;
	case Item:
	case Ddef:
	case Note:
		if(indent >= n->indent)
			skip(n->indent, 1);
		else if(blank && n->child != nil)
			skip(nsoff-off, 0);
		else
			return 0;
		return 1;
	case Code:
		if(!n->fence){
			if(indent >= 4)
				skip(4, 1);
			else if(blank)
				skip(nsoff-off, 0);
			else
				return 0;
			return 1;
		}
		if(indent <= 3 && closesfence(n, ln+nsoff)){
			closeblock(n);
			return -1;
		}
		for(i = n->indent; i > 0 && isspacetab(ln[off]); i--)
			skip(1, 1);
		return 1;
	case Mathblock:
		if(strncmp(ln+nsoff, "$$", 2) == 0){
			closeblock(n);
			return -1;
		}
		return 1;
	case Html:
		return n->htmltype < 6 || !blank;
	case Para:
	case Table:
		return !blank;
	case Head:
	case Rule:
		return 0;
	}
	return 1;
}

static int
atxlevel(char *p)
{
	int n;

	for(n = 0; p[n] == '#'; n++)
		;
	if(n < 1 || n > 6 || !isspacetab(p[n]) && p[n] != '\0')
		return 0;
	return n;
}

static void
heading(int level)
{
	Node *n;
	char *p, *e;

	n = add(Head);
	n->level = level;
	p = ln+nsoff+level;
	sputs(&n->text, p);
	strim(&n->text);
	p = n->text.s;
	e = p + n->text.n;
	while(e > p && e[-1] == '#')
		e--;
	if(e == p || isspacetab(e[-1])){
		*e = '\0';
		n->text.n = e - p;
		strim(&n->text);
	}
	closeblock(n);
}

static int
setext(char *p)
{
	int c;

	c = *p;
	if(c != '=' && c != '-')
		return 0;
	while(*p == c)
		p++;
	while(isspacetab(*p))
		p++;
	if(*p != '\0')
		return 0;
	return c == '=' ? 1 : 2;
}

static int
isrule(char *p)
{
	int c, n;

	c = *p;
	if(c != '*' && c != '-' && c != '_')
		return 0;
	n = 0;
	for(; *p != '\0'; p++){
		if(*p == c)
			n++;
		else if(!isspacetab(*p))
			return 0;
	}
	return n >= 3;
}

static int
fencelen(char *p)
{
	int c, n;

	c = *p;
	if(c != '`' && c != '~')
		return 0;
	for(n = 0; p[n] == c; n++)
		;
	if(n < 3 || c == '`' && strchr(p+n, '`') != nil)
		return 0;
	return n;
}

static void
fence(int n)
{
	Node *b;
	char *p, *e;

	b = add(Code);
	b->fence = n;
	b->fencec = ln[nsoff];
	b->indent = indent;
	p = ln+nsoff+n;
	while(isspacetab(*p))
		p++;
	e = p + strlen(p);
	while(e > p && isspacetab(e[-1]))
		e--;
	b->info = unescape(p, e-p);
}

/* length of a tag's name at p if it is in the list */
static int
tagin(char **list, char *p)
{
	int n;

	for(n = 0; isalnum((uchar)p[n]); n++)
		;
	for(; *list != nil; list++)
		if(strlen(*list) == n && cistrncmp(*list, p, n) == 0)
			return n;
	return 0;
}

static int
htmlstart(char *p, int para)
{
	int n;
	char *e;

	if(*p != '<')
		return 0;
	n = tagin(rawtags, p+1);
	if(n > 0 && strchr(" \t>", p[1+n]) != nil)
		return 1;
	if(strncmp(p, "<!--", 4) == 0)
		return 2;
	if(p[1] == '?')
		return 3;
	if(p[1] == '!' && isalpha((uchar)p[2]))
		return 4;
	if(strncmp(p, "<![CDATA[", 9) == 0)
		return 5;
	e = p[1] == '/' ? p+2 : p+1;
	n = tagin(blocktags, e);
	if(n > 0 && (strchr(" \t>", e[n]) != nil || strncmp(e+n, "/>", 2) == 0))
		return 6;
	if(para || !isalpha((uchar)*e))
		return 0;
	e = htmltag(p);
	if(e == nil)
		return 0;
	while(isspacetab(*e))
		e++;
	return *e == '\0' ? 7 : 0;
}

static int
htmlends(int type, char *p)
{
	switch(type){
	case 1:
		return cistrstr(p, "</script>") != nil || cistrstr(p, "</pre>") != nil
			|| cistrstr(p, "</style>") != nil || cistrstr(p, "</textarea>") != nil;
	case 2:
		return strstr(p, "-->") != nil;
	case 3:
		return strstr(p, "?>") != nil;
	case 4:
		return strchr(p, '>') != nil;
	case 5:
		return strstr(p, "]]>") != nil;
	}
	return 0;
}

/* length of the marker of a list item at p; its kind and number */
static int
listmarker(char *p, int para, int *marker, int *start)
{
	int n;
	char *q;

	*start = 1;
	n = 0;
	if(*p == '-' || *p == '+' || *p == '*')
		n = 1;
	else{
		while(isdigit((uchar)p[n]) && n < 10)
			n++;
		if(n == 0 || n == 10 || p[n] != '.' && p[n] != ')')
			return 0;
		*start = atoi(p);
		n++;
		if(para && *start != 1)
			return 0;
	}
	*marker = p[n-1];
	if(p[n] != '\0' && !isspacetab(p[n]))
		return 0;
	if(para){
		for(q = p+n; isspacetab(*q); q++)
			;
		if(*q == '\0')
			return 0;
	}
	return n;
}

static void
item(Node *in, int n, int marker, int start)
{
	Node *list, *i;
	int w, scol, soff, spart, before;

	before = indent;
	skip(nsoff+n-off, 0);
	scol = col;
	soff = off;
	spart = parttab;
	while(col-scol <= 5 && isspacetab(ln[off]))
		skip(1, 1);
	w = col - scol;
	if(w < 1 || w >= 5 || ln[off] == '\0'){
		col = scol;
		off = soff;
		parttab = spart;
		if(w > 0)
			skip(1, 1);
		w = 1;
	}
	list = in;
	if(list->type != List || list->marker != marker){
		list = add(List);
		list->marker = marker;
		list->start = start;
	}
	i = add(Item);
	i->marker = marker;
	i->indent = before + n + w;
}

/* split a line of a table into cells, at the | that aren't escaped */
static int
splitcells(char *p, char **cell, int max)
{
	int n;
	Str s;

	while(isspacetab(*p))
		p++;
	if(*p == '|')
		p++;
	n = 0;
	for(;;){
		while(isspacetab(*p))
			p++;
		if(*p == '\0')
			break;
		memset(&s, 0, sizeof s);
		while(*p != '\0' && *p != '|'){
			if(p[0] == '\\' && p[1] == '|')
				p++;
			else if(p[0] == '\\' && p[1] != '\0')
				sputc(&s, *p++);
			sputc(&s, *p++);
		}
		strim(&s);
		if(n < max)
			cell[n] = s.s;
		n++;
		if(*p == '\0')
			break;
		p++;
	}
	return n < max ? n : max;
}

enum { Maxcells = 64 };

/* the line of dashes under a table's header; the number of columns */
static int
delimiters(char *p, int *align)
{
	char *cell[Maxcells], *q;
	int i, n, left, right;

	if(strchr(p, '-') == nil || p[strspn(p, "|:- \t")] != '\0')
		return 0;
	n = splitcells(p, cell, Maxcells);
	if(n == 1 && strchr(p, '|') == nil)
		return 0;
	for(i = 0; i < n; i++){
		q = cell[i];
		left = *q == ':';
		q += left;
		if(*q != '-')
			return 0;
		while(*q == '-')
			q++;
		right = *q == ':';
		q += right;
		if(*q != '\0')
			return 0;
		align[i] = Anone;
		if(left && right)
			align[i] = Acenter;
		else if(left)
			align[i] = Aleft;
		else if(right)
			align[i] = Aright;
	}
	return n;
}

static void
addrow(Node *t, char *p, int header)
{
	char *cell[Maxcells];
	Node *row, *c, *h;
	int i, n;

	n = splitcells(p, cell, Maxcells);
	row = mknode(Row);
	row->header = header;
	row->open = 0;
	addnode(t, row);
	h = t->child->child;
	for(i = 0; i < t->level; i++){
		c = mknode(Cell);
		sputs(&c->text, i < n ? cell[i] : "");
		if(!header){
			c->align = h->align;
			h = h->next;
		}
		addnode(row, c);
	}
}

/* is the paragraph's last line the header of a table that begins here? */
static int
table(Node *para)
{
	int align[Maxcells], n, i;
	char *cell[Maxcells], *head;
	Node *t, *c;
	Str *s;

	n = delimiters(ln+nsoff, align);
	if(n == 0)
		return 0;
	s = &para->text;
	s->s[--s->n] = '\0';
	head = strrchr(s->s, '\n');
	head = head == nil ? s->s : head+1;
	if(splitcells(head, cell, Maxcells) != n){
		sputc(s, '\n');
		return 0;
	}
	head = estrdup(head);
	s->n -= strlen(head);
	s->s[s->n] = '\0';
	closeblock(para);
	t = add(Table);
	t->level = n;
	addrow(t, head, 1);
	i = 0;
	for(c = t->child->child; c != nil; c = c->next)
		c->align = align[i++];
	return 1;
}

/* a line after a paragraph that begins with : makes that the term it defines */
static int
definition(Node *in)
{
	Node *d, *t, *prev;
	char *p, *e;

	if(ln[nsoff] != ':' || !isspacetab(ln[nsoff+1]))
		return 0;
	if(in->type == Para){
		prev = in->prev;
		p = sstr(&in->text);
		closeblock(in);
		if(prev != nil && prev->type == Dlist)
			prev->open = 1;
		else{
			prev = mknode(Dlist);
			insertafter(in, prev);
		}
		unlinknode(in);
		tip = prev;
		for(; *p != '\0'; p = e){
			e = strchr(p, '\n');
			if(e == nil)
				e = p + strlen(p);
			else
				*e++ = '\0';
			t = mknode(Dterm);
			t->open = 0;
			sputs(&t->text, p);
			addnode(prev, t);
		}
	}else if(in->type != Dlist)
		return 0;
	d = add(Ddef);
	d->indent = indent;
	skip(nsoff+1-off, 0);
	findtext();
	d->indent += 1 + (indent > 0 && indent < 5 ? indent : 1);
	skip(indent < 5 ? indent : 1, 1);
	return 1;
}

static void
closeto(Node *n)
{
	while(tip != n)
		closeblock(tip);
}

static int
footnote(Node *in)
{
	Node *n;
	char *p, *e;

	p = ln+nsoff;
	if(strncmp(p, "[^", 2) != 0)
		return 0;
	e = strchr(p, ']');
	if(e == nil || e == p+2 || e[1] != ':' || memchr(p, ' ', e-p) != nil)
		return 0;
	closeto(in);
	n = add(Note);
	n->indent = 4;
	n->info = smprint("%.*s", (int)(e-p)-2, p+2);
	addnote(n->info, n);
	skip(e+2-ln-off, 0);
	return 1;
}

static int
mathstart(Node *in)
{
	Node *n;
	char *p, *e;

	p = ln+nsoff;
	if(strncmp(p, "$$", 2) != 0)
		return 0;
	p += 2;
	e = strstr(p, "$$");
	if(e != nil && e[2+strspn(e+2, " \t")] != '\0')
		return 0;
	closeto(in);
	n = add(Mathblock);
	if(e != nil)
		sputn(&n->text, p, e-p);
	else{
		sputs(&n->text, p);
		sputc(&n->text, '\n');
	}
	if(e != nil)
		closeblock(n);
	return 1;
}

static int
istext(int type)
{
	return type == Para || type == Code || type == Html || type == Mathblock || type == Table;
}

/*
 * start the blocks that the line begins inside n.  Returns the
 * innermost, or nil if nothing of the line is left.
 */
static Node*
newblocks(Node *n, int all)
{
	int c, i, lazy, marker, start;

	lazy = tip->type == Para;
	while(n->type != Code && n->type != Html && n->type != Mathblock){
		findtext();
		c = ln[nsoff];
		if(indent >= 4){
			if(lazy || blank || n->type == Table)
				break;
			closeto(n);
			skip(4, 1);
			return add(Code);
		}
		if(c == '>'){
			closeto(n);
			skip(nsoff+1-off, 0);
			if(isspacetab(ln[off]))
				skip(1, 1);
			add(Quote);
		}else if((i = atxlevel(ln+nsoff)) != 0){
			closeto(n);
			heading(i);
			return nil;
		}else if((i = fencelen(ln+nsoff)) != 0){
			closeto(n);
			fence(i);
			return nil;
		}else if((i = htmlstart(ln+nsoff, n->type == Para || lazy && !all)) != 0){
			closeto(n);
			n = add(Html);
			n->htmltype = i;
			return n;
		}else if(n->type == Para && (i = setext(ln+nsoff)) != 0){
			while(refdef(&n->text))
				;
			if(n->text.n > 0){
				n->type = Head;
				n->level = i;
				strim(&n->text);
				closeblock(n);
				return nil;
			}
			break;
		}else if(n->type == Para && all && table(n))
			return nil;
		else if((n->type != Para || all) && isrule(ln+nsoff)){
			closeto(n);
			add(Rule);
			closeblock(tip);
			return nil;
		}else if((i = listmarker(ln+nsoff, n->type == Para, &marker, &start)) != 0){
			closeto(n);
			item(n, i, marker, start);
		}else if(all && (n->type == Para || n->type == Dlist) && c == ':' && isspacetab(ln[nsoff+1])){
			definition(n);
		}else if(n->type != Para && c == '['){
			if(!footnote(n))
				break;
		}else if(c == '$' && n->type != Para){
			if(!mathstart(n))
				break;
			return nil;
		}else
			break;
		n = tip;
		lazy = 0;
		all = 1;
		if(istext(n->type))
			break;
	}
	return n;
}

static void
addlinetext(Node *n, Node *matched, Node *oldtip)
{
	Node *p;

	findtext();
	if(blank && n->last != nil)
		n->last->blank = 1;
	n->blank = blank && n->type != Quote && n->type != Head && n->type != Rule
		&& !(n->type == Code && n->fence)
		&& !(n->type == Item && n->child == nil && n->line == lineno);
	for(p = n->parent; p != nil; p = p->parent)
		p->blank = 0;

	if(tip == oldtip && n == matched && tip != n && !blank && tip->type == Para){
		linetext(tip);		/* lazy continuation */
		return;
	}
	closeto(n);
	switch(n->type){
	case Code:
	case Mathblock:
		linetext(n);
		return;
	case Html:
		linetext(n);
		if(htmlends(n->htmltype, ln+nsoff))
			closeblock(n);
		return;
	case Table:
		addrow(n, ln+nsoff, 0);
		return;
	}
	if(blank)
		return;
	skip(nsoff-off, 0);
	if(n->type != Para)
		n = add(Para);
	linetext(n);
}

static void
addline1(char *line)
{
	Node *n, *matched, *oldtip;
	int c;

	ln = line;
	lineno++;
	off = 0;
	col = 0;
	parttab = 0;
	n = doc;
	while(n->last != nil && n->last->open){
		c = continues(n->last);
		if(c < 0)
			return;
		if(c == 0)
			break;
		n = n->last;
	}
	matched = n;
	oldtip = tip;
	n = newblocks(n, n == tip);
	if(n != nil)
		addlinetext(n, matched, oldtip);
}

static char*
getline(Biobuf *b)
{
	char *p, *q, *s;
	int n;
	Str t;

	p = Brdstr(b, '\n', 1);
	if(p == nil)
		return nil;
	n = Blinelen(b);
	if(n > 0 && memchr(p, '\0', n-1) != nil){	/* no NUL in text */
		memset(&t, 0, sizeof t);
		for(q = p; q < p+n; q++)
			if(*q == '\0')
				sprune(&t, Runeerror);
			else if(*q != '\n')
				sputc(&t, *q);
		return sstr(&t);
	}
	s = p + strlen(p);
	if(s > p && s[-1] == '\r')
		s[-1] = '\0';
	return p;
}

static void
setmeta(char *key, char *val)
{
	int n;

	n = strlen(val);
	if(n >= 2 && (*val == '"' || *val == '\'') && val[n-1] == *val){
		val[n-1] = '\0';
		val++;
	}
	if(cistrcmp(key, "title") == 0)
		meta.title = val;
	else if(cistrcmp(key, "author") == 0)
		meta.author = val;
	else if(cistrcmp(key, "date") == 0)
		meta.date = val;
	else if(cistrcmp(key, "section") == 0)
		meta.section = val;
	else if(cistrcmp(key, "abstract") == 0)
		meta.abstract = val;
}

/*
 * key: value lines between two of --- at the very start.  Without
 * the second one they are text like any other.
 */
static void
frontmatter(char **line, int *np, Biobuf *b)
{
	enum { Max = 100 };
	char *l, *p;
	int i, n;

	n = 0;
	while(n < Max && (l = getline(b)) != nil){
		line[n++] = l;
		if(n == 1 && strcmp(l, "---") != 0)
			break;
		if(n > 1 && strcmp(l, "---") == 0)
			break;
		if(n > 1 && (*l == '\0' || strchr(l, ':') == nil))
			break;
	}
	*np = n;
	if(n < 3 || strcmp(line[0], "---") != 0 || strcmp(line[n-1], "---") != 0)
		return;
	for(i = 1; i < n-1; i++){
		p = strchr(line[i], ':');
		if(p == nil)
			continue;
		*p++ = '\0';
		while(isspacetab(*p))
			p++;
		setmeta(line[i], p);
	}
	*np = 0;
}

/* [ ] or [x] at the start of an item */
static void
task(Node *item)
{
	Str *s;
	char *p;

	if(item->child == nil || item->child->type != Para)
		return;
	s = &item->child->text;
	p = s->s;
	if(p[0] != '[' || p[1] != ' ' && tolower(p[1]) != 'x' || p[2] != ']' || !isspacetab(p[3]))
		return;
	item->task = tolower(p[1]);
	s->n -= 4;
	memmove(p, p+4, s->n+1);
}

/* read the inlines of all blocks, once the link definitions are known */
static void
allinlines(Node *n)
{
	Node *c;

	switch(n->type){
	case Para:
	case Head:
	case Cell:
	case Dterm:
		inlines(n);
		return;
	case Item:
		task(n);
		break;
	}
	for(c = n->child; c != nil; c = c->next)
		allinlines(c);
}

Node*
parse(Biobuf *b)
{
	char *l, *line[100];
	int i, n;

	doc = mknode(Doc);
	tip = doc;
	frontmatter(line, &n, b);
	for(i = 0; i < n; i++)
		addline1(line[i]);
	while((l = getline(b)) != nil)
		addline1(l);
	while(tip != nil)
		closeblock(tip);
	allinlines(doc);
	return doc;
}
