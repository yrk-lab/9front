#include <u.h>
#include <libc.h>
#include <bio.h>
#include <draw.h>
#include "md.h"

Biobuf	*bout;
char	*file = "<stdin>";
int	numbered;

void
usage(void)
{
	fprint(2, "usage: md [-ms | -man | -h | -b] [-n] [file]\n");
	exits("usage");
}

void*
emalloc(ulong n)
{
	void *p;

	p = mallocz(n, 1);
	if(p == nil)
		sysfatal("malloc: %r");
	return p;
}

char*
estrdup(char *s)
{
	s = strdup(s);
	if(s == nil)
		sysfatal("strdup: %r");
	return s;
}

void
warn(char *fmt, ...)
{
	va_list arg;
	char buf[ERRMAX];

	va_start(arg, fmt);
	vseprint(buf, buf+sizeof buf, fmt, arg);
	va_end(arg);
	fprint(2, "md: %s: %s\n", file, buf);
}

void
sputn(Str *s, char *p, int n)
{
	if(s->n+n+1 > s->max){
		s->max = 2*(s->n+n) + 32;
		s->s = realloc(s->s, s->max);
		if(s->s == nil)
			sysfatal("realloc: %r");
	}
	memmove(s->s+s->n, p, n);
	s->n += n;
	s->s[s->n] = '\0';
}

void
sputs(Str *s, char *p)
{
	sputn(s, p, strlen(p));
}

void
sputc(Str *s, int c)
{
	char b;

	b = c;
	sputn(s, &b, 1);
}

void
sprune(Str *s, Rune r)
{
	char buf[UTFmax];

	sputn(s, buf, runetochar(buf, &r));
}

char*
sstr(Str *s)
{
	if(s->s == nil)
		sputs(s, "");
	return s->s;
}

/* drop white space at both ends */
void
strim(Str *s)
{
	char *p;

	p = sstr(s);
	while(s->n > 0 && strchr(" \t\n", p[s->n-1]) != nil)
		s->n--;
	p[s->n] = '\0';
	while(*p == ' ' || *p == '\t' || *p == '\n')
		p++;
	s->n -= p - s->s;
	memmove(s->s, p, s->n+1);
}

static int
combining(Rune r)
{
	return r >= 0x300 && r < 0x370 || r >= 0x20D0 && r < 0x2100 || r == 0x200B || r == 0xFE0F;
}

/* columns that s takes in a terminal, near enough */
int
utfwidth(char *s)
{
	Rune r;
	int w;

	w = 0;
	while(*s != '\0'){
		s += chartorune(&r, s);
		if(!combining(r))
			w++;
	}
	return w;
}

Node*
mknode(int type)
{
	Node *n;

	n = emalloc(sizeof *n);
	n->type = type;
	n->open = 1;
	return n;
}

void
addnode(Node *p, Node *n)
{
	n->parent = p;
	n->next = nil;
	n->prev = p->last;
	if(p->last != nil)
		p->last->next = n;
	else
		p->child = n;
	p->last = n;
}

void
unlinknode(Node *n)
{
	if(n->prev != nil)
		n->prev->next = n->next;
	else
		n->parent->child = n->next;
	if(n->next != nil)
		n->next->prev = n->prev;
	else
		n->parent->last = n->prev;
	n->next = nil;
	n->prev = nil;
	n->parent = nil;
}

void
insertafter(Node *p, Node *n)
{
	n->parent = p->parent;
	n->prev = p;
	n->next = p->next;
	if(p->next != nil)
		p->next->prev = n;
	else
		p->parent->last = n;
	p->next = n;
}

static void
gather(Str *s, Node *n)
{
	switch(n->type){
	case Text:
	case Codespan:
	case Mathspan:
		sputs(s, sstr(&n->text));
		break;
	case Softbreak:
	case Hardbreak:
		sputc(s, ' ');
		break;
	}
	for(n = n->child; n != nil; n = n->next)
		gather(s, n);
}

/* the words of n without their markup */
char*
plaintext(Node *n)
{
	Str s;

	memset(&s, 0, sizeof s);
	gather(&s, n);
	return sstr(&s);
}

void
main(int argc, char *argv[])
{
	Biobuf *b;
	Node *doc;
	char *mac, *p;
	int fragment;

	mac = "s";
	fragment = 0;
	ARGBEGIN{
	case 'm':
		mac = EARGF(usage());
		if(strcmp(mac, "s") != 0 && strcmp(mac, "an") != 0)
			usage();
		break;
	case 'h':
		mac = "html";
		break;
	case 'b':
		mac = "html";
		fragment = 1;
		break;
	case 'n':
		numbered = 1;
		break;
	default:
		usage();
	}ARGEND
	if(argc > 1)
		usage();
	if(argc == 1){
		file = argv[0];
		b = Bopen(file, OREAD);
	}else
		b = Bfdopen(0, OREAD);
	if(b == nil)
		sysfatal("can't open %s: %r", file);
	bout = Bfdopen(1, OWRITE);
	doc = parse(b);

	/* pictures are named from where the document is */
	if(argc == 1 && (p = strrchr(file, '/')) != nil){
		p = smprint("%.*s", (int)(p-file)+1, file);
		if(chdir(p) < 0)
			warn("can't chdir to %s: %r", p);
	}
	if(strcmp(mac, "html") == 0)
		html(doc, fragment);
	else
		troff(doc, strcmp(mac, "an") == 0);
	if(Bflush(bout) < 0)
		sysfatal("write error: %r");
	exits(nil);
}
