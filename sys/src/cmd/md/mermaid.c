/*
 * Mermaid's flow charts and state diagrams, read into a Graph.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

enum
{
	Wrap = 28,	/* longer labels go on several lines */
};

static Graph	*g;
static Gnode	**vtail;
static Edge	**etail;
static Cluster	**ctail;
static Cluster	*cluster;	/* that we are in */
static char	*p;		/* what is left of the line */

static void
white(void)
{
	while(*p == ' ' || *p == '\t')
		p++;
}

static int
wordlen(char *s)
{
	return strcspn(s, " \t\n");
}

static int
isword(char *s, char *w)
{
	int n;

	n = strlen(w);
	return strncmp(s, w, n) == 0 && (s[n] == '\0' || isspace((uchar)s[n]));
}

/* a label without its quotes, with ends of line for <br> and wrapped */
char*
label(char *s)
{
	Str t;
	int n, w;

	while(isspace((uchar)*s))
		s++;
	n = strlen(s);
	while(n > 0 && isspace((uchar)s[n-1]))
		n--;
	if(n >= 2 && s[0] == '"' && s[n-1] == '"'){
		s++;
		n -= 2;
	}
	s = smprint("%.*s", n, s);
	memset(&t, 0, sizeof t);
	w = 0;
	while(*s != '\0'){
		if(cistrncmp(s, "<br", 3) == 0 && strchr(s, '>') != nil){
			s = strchr(s, '>') + 1;
			sputc(&t, '\n');
			w = 0;
			continue;
		}
		if(s[0] == '\\' && s[1] == 'n'){
			s += 2;
			sputc(&t, '\n');
			w = 0;
			continue;
		}
		if(strncmp(s, "#quot;", 6) == 0){
			s += 6;
			sputc(&t, '"');
			continue;
		}
		if(*s == '`'){
			s++;
			continue;
		}
		if(isspace((uchar)*s) && w + 1 + wordlen(s+1) > Wrap){
			sputc(&t, '\n');
			w = 0;
		}else{
			sputc(&t, *s);
			w++;
		}
		s++;
	}
	return sstr(&t);
}

static Gnode*
vertex(char *id)
{
	Gnode *v;

	for(v = g->vertex; v != nil; v = v->next)
		if(strcmp(v->id, id) == 0)
			return v;
	v = emalloc(sizeof *v);
	v->id = id;
	v->label = label(id);
	v->shape = Sbox;
	v->cluster = cluster;
	*vtail = v;
	vtail = &v->next;
	return v;
}

static Edge*
edge(Gnode *from, Gnode *to, Edge *kind)
{
	Edge *e;

	e = emalloc(sizeof *e);
	*e = *kind;
	e->from = from;
	e->to = to;
	e->next = nil;
	if(from == to){		/* there is no room for a loop: say so in the box */
		from->label = smprint("%s\n↺%s%s", from->label,
			e->label == nil ? "" : " ", e->label == nil ? "" : e->label);
		return e;
	}
	*etail = e;
	etail = &e->next;
	return e;
}

static void
opencluster(char *id, char *name)
{
	Cluster *c;

	c = emalloc(sizeof *c);
	c->id = id;
	c->label = name;
	c->parent = cluster;
	if(cluster != nil)
		c->depth = cluster->depth + 1;
	*ctail = c;
	ctail = &c->next;
	cluster = c;
}

static void
closecluster(void)
{
	if(cluster != nil)
		cluster = cluster->parent;
}

/* the first or last vertex of c */
static Gnode*
member(Cluster *c, int last)
{
	Gnode *v, *found;
	Cluster *t;

	found = nil;
	for(v = g->vertex; v != nil; v = v->next){
		for(t = v->cluster; t != nil && t != c; t = t->parent)
			;
		if(t != nil && (found == nil || last))
			found = v;
	}
	return found;
}

/* a subgraph may be named as a vertex: its edges go to one inside it */
static void
joinclusters(void)
{
	Cluster *c;
	Gnode *v, **l;
	Edge *e;

	for(c = g->cluster; c != nil; c = c->next){
		for(l = &g->vertex; (v = *l) != nil; l = &v->next)
			if(strcmp(v->id, c->id) == 0)
				break;
		if(v == nil || member(c, 0) == nil || member(c, 0) == v)
			continue;
		*l = v->next;
		for(e = g->edge; e != nil; e = e->next){
			if(e->to == v)
				e->to = member(c, 0);
			if(e->from == v)
				e->from = member(c, 1);
		}
	}
}

typedef struct Outline Outline;
struct Outline
{
	char	*open;
	char	*close;
	int	shape;
};

static Outline outlines[] = {	/* the longer ones first */
	"(((", ")))", Scircle,
	"((", "))", Scircle,
	"([", "])", Sround,
	"[(", ")]", Scylinder,
	"[[", "]]", Sbox,
	"{{", "}}", Sdiamond,
	"[/", "/]", Sbox,
	"[/", "\\]", Sbox,
	"[\\", "\\]", Sbox,
	"[\\", "/]", Sbox,
	"[", "]", Sbox,
	"(", ")", Sround,
	"{", "}", Sdiamond,
	">", "]", Sbox,
	nil,
};

static int
idlen(char *s)
{
	int n;

	for(n = 0; s[n] != '\0'; n++){
		if((uchar)s[n] >= Runeself || isalnum((uchar)s[n]) || s[n] == '_')
			continue;
		if((s[n] == '-' || s[n] == '.') && n > 0 && isalnum((uchar)s[n+1]) && s[n-1] != '-')
			continue;
		break;
	}
	return n;
}

/* id, id[label] and so on */
static Gnode*
node(void)
{
	Gnode *v;
	Outline *o;
	char *e, *q;
	int n;

	white();
	n = idlen(p);
	if(n == 0)
		return nil;
	v = vertex(smprint("%.*s", n, p));
	p += n;
	for(o = outlines; o->open != nil; o++){
		n = strlen(o->open);
		if(strncmp(p, o->open, n) != 0)
			continue;
		q = p+n;
		while(*q == ' ')
			q++;
		e = nil;
		if(*q == '"' && (q = strchr(q+1, '"')) != nil)
			e = strstr(q, o->close);
		else if(q != nil)
			e = strstr(q, o->close);
		if(e == nil)
			continue;
		v->label = label(smprint("%.*s", (int)(e-p)-n, p+n));
		v->shape = o->shape;
		p = e + strlen(o->close);
		break;
	}
	if(strncmp(p, ":::", 3) == 0){
		p += 3;
		p += idlen(p);
	}
	white();
	return v;
}

/* nodes joined by &; their number */
static int
nodes(Gnode **v, int max)
{
	int n;

	n = 0;
	for(;;){
		v[n] = node();
		if(v[n] == nil)
			return 0;
		if(n < max-1)
			n++;
		if(*p != '&')
			return n;
		p++;
	}
}

/* --> and its kin, with a label inside or behind */
static int
arrow(Edge *e)
{
	char *q, *end;
	int n;

	memset(e, 0, sizeof *e);
	white();
	if(*p == '<' || (*p == 'x' || *p == 'o') && strchr("-=", p[1]) != nil && p[1] != '\0'){
		if(*p == '<')
			e->arrow |= 2;
		p++;
	}
	n = strspn(p, "-=.~");
	if(n < 2)
		return 0;
	e->dash = memchr(p, '.', n) != nil;
	e->thick = *p == '=';
	e->hidden = *p == '~';
	end = *p == '=' ? "==" : e->dash ? ".-" : "--";
	p += n;
	if(n == 2 && *p != '>' && (q = strstr(p, end)) != nil){
		e->label = label(smprint("%.*s", (int)(q-p), p));
		p = q + strspn(q, "-=.");
	}
	if(*p == '>'){
		e->arrow |= 1;
		p++;
	}else if((*p == 'x' || *p == 'o') && isspace((uchar)p[1]))
		p++;
	white();
	if(*p == '|' && (q = strchr(p+1, '|')) != nil){
		e->label = label(smprint("%.*s", (int)(q-p)-1, p+1));
		p = q+1;
	}
	if(e->label != nil && e->label[0] == '\0')
		e->label = nil;
	return 1;
}

static void
direction(char *s)
{
	while(isspace((uchar)*s))
		s++;
	g->across = strncmp(s, "LR", 2) == 0 || strncmp(s, "RL", 2) == 0;
	g->flip = strncmp(s, "BT", 2) == 0 || strncmp(s, "RL", 2) == 0;
}

static void
subgraph(char *s)
{
	char *id, *name;
	int n;

	while(isspace((uchar)*s))
		s++;
	n = idlen(s);
	id = smprint("%.*s", n, s);
	name = s;
	while(s[n] == ' ')
		n++;
	if(s[n] == '['){
		s += n+1;
		name = smprint("%.*s", (int)strcspn(s, "]"), s);
	}else if(n == 0 || s[n] != '\0')
		id = s;
	opencluster(id, label(name));
}

static int
flowline(char *l)
{
	static char *ignored[] = {
		"classDef", "class", "style", "linkStyle", "click", "direction", "accTitle", "accDescr", nil,
	};
	Gnode *from[20], *to[20];
	Edge e;
	int i, j, nfrom, nto;

	for(i = 0; ignored[i] != nil; i++)
		if(isword(l, ignored[i]))
			return 1;
	if(isword(l, "subgraph")){
		subgraph(l+8);
		return 1;
	}
	if(isword(l, "end")){
		closecluster();
		return 1;
	}
	p = l;
	nfrom = nodes(from, nelem(from));
	if(nfrom == 0)
		return 0;
	while(*p != '\0'){
		if(!arrow(&e))
			return 0;
		nto = nodes(to, nelem(to));
		if(nto == 0)
			return 0;
		for(i = 0; i < nfrom; i++)
			for(j = 0; j < nto; j++)
				edge(from[i], to[j], &e);
		memmove(from, to, nto*sizeof to[0]);
		nfrom = nto;
	}
	return 1;
}

/* [*] is the start or the end of the state it is in */
static Gnode*
state(char *s, int start)
{
	Gnode *v;
	int n;

	while(isspace((uchar)*s))
		s++;
	n = strlen(s);
	while(n > 0 && isspace((uchar)s[n-1]))
		n--;
	s = smprint("%.*s", n, s);
	if(strcmp(s, "[*]") == 0){
		v = vertex(smprint("%s*%s", start ? "start" : "end", cluster == nil ? "" : cluster->id));
		v->label = start ? "" : "•";
		v->shape = Scircle;
		return v;
	}
	v = vertex(s);
	if(v->shape == Sbox)
		v->shape = Sround;
	return v;
}

static int
stateline(char *l)
{
	Edge e;
	Gnode *from, *to, *v;
	char *q, *r, *text;
	int choice;

	if(isword(l, "direction")){
		if(cluster == nil)
			direction(l+9);
		return 1;
	}
	if(isword(l, "classDef") || isword(l, "class") || isword(l, "note") || isword(l, "end"))
		return 1;
	if(strcmp(l, "}") == 0){
		closecluster();
		return 1;
	}
	if(strcmp(l, "--") == 0)
		return 1;
	if(isword(l, "state")){
		l += 6;
		q = strstr(l, " as ");
		if(*l == '"' && q != nil){
			text = label(smprint("%.*s", (int)(q-l), l));
			l = q+4;
			q = strchr(l, '{');
			if(q != nil){
				opencluster(smprint("%.*s", idlen(l), l), text);
				return 1;
			}
			state(l, 0)->label = text;
			return 1;
		}
		q = strchr(l, '{');
		if(q != nil){
			opencluster(smprint("%.*s", idlen(l), l), smprint("%.*s", idlen(l), l));
			return 1;
		}
		q = strstr(l, "<<");
		choice = q != nil && strstr(q, "choice") != nil;
		if(q != nil)
			*q = '\0';
		v = state(l, 0);
		if(choice){
			v->shape = Sdiamond;
			v->label = "";
		}
		return 1;
	}
	q = strstr(l, "-->");
	text = strchr(q != nil ? q : l, ':');
	if(text != nil)
		*text++ = '\0';
	if(q == nil){
		v = state(l, 0);
		if(text != nil)
			v->label = label(text);
		return 1;
	}
	r = q+3;
	*q = '\0';
	memset(&e, 0, sizeof e);
	e.arrow = 1;
	if(text != nil)
		e.label = label(text);
	from = state(l, 1);
	to = state(r, 0);
	edge(from, to, &e);
	return 1;
}

/* the lines of s, or statements ended by ;, less comments and white space */
static int
lines(char *s, char **line, int max)
{
	char *e, *q;
	int n, quote;

	n = 0;
	while(*s != '\0' && n < max){
		quote = 0;
		for(e = s; *e != '\0' && *e != '\n'; e++){
			if(*e == '"')
				quote = !quote;
			if(*e == ';' && !quote && strncmp(e-5 < s ? s : e-5, "#quot;", 6) != 0)
				break;
		}
		while(isspace((uchar)*s) && s < e)
			s++;
		q = e;
		while(q > s && isspace((uchar)q[-1]))
			q--;
		if(q > s && strncmp(s, "%%", 2) != 0)
			line[n++] = smprint("%.*s", (int)(q-s), s);
		s = *e == '\0' ? e : e+1;
	}
	return n;
}

static int
startswith(char *s, char *w)
{
	return strncmp(s, w, strlen(w)) == 0;
}

/* nil if the diagram is of a kind that isn't known, or has errors */
Diagram*
mermaid(char *s)
{
	static char *line[1000];
	int i, n, first;
	int (*parse)(char*);

	n = lines(s, line, nelem(line));
	first = 0;
	if(n > 0 && strcmp(line[0], "---") == 0){	/* its own front matter */
		for(first = 1; first < n && strcmp(line[first], "---") != 0; first++)
			;
		first++;
	}
	if(first >= n)
		return nil;
	g = emalloc(sizeof *g);
	vtail = &g->vertex;
	etail = &g->edge;
	ctail = &g->cluster;
	cluster = nil;
	if(startswith(line[first], "sequenceDiagram"))
		return sequence(line+first+1, n-first-1);
	if(isword(line[first], "graph") || isword(line[first], "flowchart")){
		parse = flowline;
		direction(line[first]+wordlen(line[first]));
	}else if(startswith(line[first], "stateDiagram"))
		parse = stateline;
	else{
		warn("don't know how to draw mermaid's %s", line[first]);
		return nil;
	}
	for(i = first+1; i < n; i++)
		if(!parse(line[i])){
			warn("mermaid: can't understand: %s", line[i]);
			return nil;
		}
	joinclusters();
	if(g->vertex == nil)
		return nil;
	return layout(g);
}
