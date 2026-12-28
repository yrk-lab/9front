/*
 * The HTML writer.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

static struct {
	char	*suffix;
	char	*type;
} pictures[] = {
	".png", "png",
	".jpg", "jpeg",
	".jpeg", "jpeg",
	".gif", "gif",
	".svg", "svg+xml",
	nil,
};
static int	fragment;	/* no head, no style: as the CommonMark tests have it */
static Str	out;

static char style[] =
	"body { max-width: 44em; margin: 2em auto; padding: 0 1em; line-height: 1.4; }\n"
	"pre { margin: 1em 0 1em 2em; line-height: 1.2; overflow-x: auto; }\n"
	"table { border-collapse: collapse; margin: 1em auto; border-bottom: 1px solid; }\n"
	"math[display] { margin: 1em 0; }\n"
	"th:not([align]) { text-align: left; }\n"
	"th { border-top: 1px solid; border-bottom: 1px solid; }\n"
	"th, td { padding: .2em .8em; }\n"
	"blockquote { margin: 1em 2em; }\n"
	"figure { text-align: center; }\n"
	"img { max-width: 100%; }\n"
	"header { text-align: center; }\n";

static void	block(Node*);
static void	kids(Node*);

/* s as text or in an attribute */
void
esc(Str *o, char *s)
{
	for(; *s != '\0'; s++)
		switch(*s){
		case '<':
			sputs(o, "&lt;");
			break;
		case '>':
			sputs(o, "&gt;");
			break;
		case '&':
			sputs(o, "&amp;");
			break;
		case '"':
			sputs(o, "&quot;");
			break;
		default:
			sputc(o, *s);
		}
}

static void
url(char *s)
{
	for(; *s != '\0'; s++)
		if(*s == '&')
			sputs(&out, "&amp;");
		else if(isalnum((uchar)*s) || strchr("-_.+!*'(),%#@?=;:/$~", *s) != nil)
			sputc(&out, *s);
		else
			sputs(&out, smprint("%%%02X", (uchar)*s));
}

static void
put(char *s)
{
	sputs(&out, s);
}

/* on a line of its own */
static void
newline(void)
{
	if(out.n > 0 && out.s[out.n-1] != '\n')
		put("\n");
}

static void
wrap(char *tag, Node *n)
{
	put("<");
	put(tag);
	put(">");
	kids(n);
	put("</");
	put(tag);
	put(">");
}

/* the name that a link to a heading goes by, as on GitHub */
static void
anchor(char *s)
{
	Rune r;

	while(*s != '\0'){
		s += chartorune(&r, s);
		if(r == ' ')
			r = '-';
		if(r == '-' || r == '_' || isalpharune(r) || isdigitrune(r))
			sprune(&out, tolowerrune(r));
	}
}

/* put the picture itself where its address goes, if the browser can show it */
static int
embed(char *file)
{
	uchar buf[3*1024];
	char text[4*1024+1], *s;
	long n;
	int fd, i;

	s = strrchr(file, '.');
	if(s == nil || strstr(file, "://") != nil)
		return 0;
	for(i = 0; pictures[i].suffix != nil; i++)
		if(cistrcmp(s, pictures[i].suffix) == 0)
			break;
	if(pictures[i].suffix == nil)
		return 0;
	fd = open(file, OREAD);
	if(fd < 0){
		warn("can't open picture %s: %r", file);
		return 0;
	}
	put(smprint("data:image/%s;base64,", pictures[i].type));
	while((n = readn(fd, buf, sizeof buf)) > 0){
		enc64(text, sizeof text, buf, n);
		put(text);
	}
	close(fd);
	return 1;
}

static void
attr(char *name, char *val)
{
	if(val == nil)
		return;
	put(" ");
	put(name);
	put("=\"");
	esc(&out, val);
	put("\"");
}

static void
equation(char *s, int display)
{
	mathml(&out, parsemath(s), display);
}

static void
code(Node *n)
{
	Diagram *d;

	if(!fragment && n->fence){
		if(strcmp(n->info, "mermaid") == 0 && (d = mermaid(sstr(&n->text))) != nil){
			put("<figure>\n");
			svg(&out, d);
			put("</figure>\n");
			return;
		}
		if(strcmp(n->info, "math") == 0){
			equation(sstr(&n->text), 1);
			put("\n");
			return;
		}
	}
	put("<pre><code");
	if(n->fence && n->info[0] != '\0'){
		put(" class=\"language-");
		esc(&out, smprint("%.*s", (int)strcspn(n->info, " \t"), n->info));
		put("\"");
	}
	put(">");
	esc(&out, sstr(&n->text));
	put("</code></pre>\n");
}

static void
list(Node *n)
{
	Node *i, *b;
	int ordered;

	ordered = n->marker == '.' || n->marker == ')';
	put(ordered ? "<ol" : "<ul");
	if(ordered && n->start != 1)
		put(smprint(" start=\"%d\"", n->start));
	put(">\n");
	for(i = n->child; i != nil; i = i->next){
		put("<li>");
		if(i->task)
			put(i->task == 'x' ? "<input type=\"checkbox\" checked disabled> " : "<input type=\"checkbox\" disabled> ");
		for(b = i->child; b != nil; b = b->next){
			if(b->type != Para || !n->tight){
				newline();
				block(b);
				continue;
			}
			kids(b);
			if(b->next != nil)
				put("\n");
		}
		put("</li>\n");
	}
	put(ordered ? "</ol>\n" : "</ul>\n");
}

static void
table(Node *n)
{
	static char *align[] = {nil, "left", "center", "right"};
	Node *r, *c;
	char *tag;

	put("<table>\n");
	for(r = n->child; r != nil; r = r->next){
		if(r->header)
			put("<thead>\n");
		else if(r->prev->header)
			put("<tbody>\n");
		put("<tr>\n");
		tag = r->header ? "th" : "td";
		for(c = r->child; c != nil; c = c->next){
			put("<");
			put(tag);
			attr("align", align[c->align]);
			put(">");
			kids(c);
			put("</");
			put(tag);
			put(">\n");
		}
		put("</tr>\n");
		if(r->header)
			put("</thead>\n");
		else if(r->next == nil)
			put("</tbody>\n");
	}
	put("</table>\n");
}

static void
block(Node *n)
{
	char *tag;

	switch(n->type){
	case Quote:
		put("<blockquote>\n");
		kids(n);
		put("</blockquote>\n");
		break;
	case List:
		list(n);
		break;
	case Code:
		code(n);
		break;
	case Mathblock:
		equation(sstr(&n->text), 1);
		put("\n");
		break;
	case Html:
		put(sstr(&n->text));
		break;
	case Para:
		wrap("p", n);
		put("\n");
		break;
	case Head:
		tag = smprint("h%d", n->level);
		if(fragment){
			wrap(tag, n);
			put("\n");
			break;
		}
		put(smprint("<%s id=\"", tag));
		anchor(plaintext(n));
		put("\">");
		kids(n);
		put(smprint("</%s>\n", tag));
		break;
	case Rule:
		put("<hr />\n");
		break;
	case Table:
		table(n);
		break;
	case Dlist:
		put("<dl>\n");
		kids(n);
		put("</dl>\n");
		break;
	case Dterm:
		wrap("dt", n);
		put("\n");
		break;
	case Ddef:
		put("<dd>\n");
		kids(n);
		put("</dd>\n");
		break;
	}
}

static void
inline1(Node *n)
{
	switch(n->type){
	case Text:
		esc(&out, sstr(&n->text));
		break;
	case Softbreak:
		put("\n");
		break;
	case Hardbreak:
		put("<br />\n");
		break;
	case Codespan:
		put("<code>");
		esc(&out, sstr(&n->text));
		put("</code>");
		break;
	case Emph:
		wrap("em", n);
		break;
	case Strong:
		wrap("strong", n);
		break;
	case Strike:
		wrap("del", n);
		break;
	case Link:
		put("<a href=\"");
		url(n->info);
		put("\"");
		attr("title", n->title);
		put(">");
		kids(n);
		put("</a>");
		break;
	case Picture:
		put("<img src=\"");
		if(fragment || !embed(n->info))
			url(n->info);
		put("\"");
		attr("alt", plaintext(n));
		attr("title", n->title);
		put(" />");
		break;
	case Rawhtml:
		put(sstr(&n->text));
		break;
	case Mathspan:
		equation(sstr(&n->text), n->display);
		break;
	case Noteref:
		put(smprint("<sup><a href=\"#note%d\">%d</a></sup>", n->level, n->level));
		break;
	}
}

static void
kids(Node *n)
{
	for(n = n->child; n != nil; n = n->next)
		if(n->type < Text)
			block(n);
		else
			inline1(n);
}

static void
begin(Node *doc)
{
	char *t;
	Node *n;

	t = meta.title;
	for(n = doc->child; n != nil && t == nil; n = n->next)
		if(n->type == Head)
			t = plaintext(n);
	put("<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n<title>");
	esc(&out, t == nil ? file : t);
	put("</title>\n<style>\n");
	put(style);
	put("</style>\n</head>\n<body>\n");
	if(meta.title == nil && meta.author == nil && meta.date == nil && meta.abstract == nil)
		return;
	put("<header>\n");
	if(meta.title != nil){
		put("<h1>");
		esc(&out, meta.title);
		put("</h1>\n");
	}
	if(meta.author != nil){
		put("<p><em>");
		esc(&out, meta.author);
		put("</em></p>\n");
	}
	if(meta.date != nil){
		put("<p>");
		esc(&out, meta.date);
		put("</p>\n");
	}
	put("</header>\n");
	if(meta.abstract != nil){
		put("<blockquote><p>");
		esc(&out, meta.abstract);
		put("</p></blockquote>\n");
	}
}

void
html(Node *doc, int frag)
{
	int i;

	fragment = frag;
	if(!fragment)
		begin(doc);
	kids(doc);
	if(nnotes > 0){
		put("<hr />\n<ol>\n");
		for(i = 0; i < nnotes; i++){
			put(smprint("<li id=\"note%d\">\n", i+1));
			kids(notes[i]);
			put("</li>\n");
		}
		put("</ol>\n");
	}
	if(!fragment)
		put("</body>\n</html>\n");
	Bwrite(bout, sstr(&out), out.n);
}
