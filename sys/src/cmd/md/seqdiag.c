/*
 * Mermaid's sequence diagrams: who talks is a column, what is said a row.
 */
#include <u.h>
#include <libc.h>
#include <bio.h>
#include <ctype.h>
#include <draw.h>
#include "md.h"

typedef struct Party Party;
typedef struct Event Event;

enum
{
	Maxparty = 40,
	Maxdepth = 20,

	Message = 0,
	Remark,
	Open,		/* loop, alt, ... */
	Else,
	Close,
};

struct Party
{
	char	*id;
	char	*name;
	int	x;		/* its line */
	int	from;		/* row where the line isn't drawn yet */
};

struct Event
{
	int	type;
	int	a;		/* parties, the left one first in a remark */
	int	b;
	int	side;		/* of a remark: -1 left, 1 right, 0 over */
	char	*text;
	Edge	line;
};

static Party	party[Maxparty];
static int	nparty;
static Event	*event;
static int	nevent;
static int	number;		/* of the next message, or 0 */

static char*
trim(char *s)
{
	int n;

	while(isspace((uchar)*s))
		s++;
	n = strlen(s);
	while(n > 0 && isspace((uchar)s[n-1]))
		n--;
	return smprint("%.*s", n, s);
}

static int
findparty(char *id)
{
	int i;

	id = trim(id);
	for(i = 0; i < nparty; i++)
		if(strcmp(party[i].id, id) == 0)
			return i;
	if(nparty == Maxparty)
		return Maxparty-1;
	party[nparty].id = id;
	party[nparty].name = label(id);
	return nparty++;
}

static Event*
addevent(int type, char *text)
{
	Event *e;

	event = realloc(event, (nevent+1)*sizeof event[0]);
	if(event == nil)
		sysfatal("realloc: %r");
	e = &event[nevent++];
	memset(e, 0, sizeof *e);
	e->type = type;
	e->text = text == nil ? "" : label(text);
	return e;
}

static char*
after(char *s, char *word)
{
	int n;

	n = strlen(word);
	if(cistrncmp(s, word, n) != 0 || s[n] != '\0' && !isspace((uchar)s[n]))
		return nil;
	s += n;
	while(isspace((uchar)*s))
		s++;
	return s;
}

static int
participant(char *s)
{
	char *q;
	int i;

	q = strstr(s, " as ");
	if(q != nil)
		*q = '\0';
	i = findparty(s);
	if(q != nil)
		party[i].name = label(q+4);
	return 1;
}

static int
remark(char *s)
{
	Event *e;
	char *q, *text;
	int side, t;

	if((q = after(s, "left of")) != nil)
		side = -1;
	else if((q = after(s, "right of")) != nil)
		side = 1;
	else if((q = after(s, "over")) != nil)
		side = 0;
	else
		return 0;
	text = strchr(q, ':');
	if(text == nil)
		return 0;
	*text++ = '\0';
	e = addevent(Remark, text);
	e->side = side;
	s = strchr(q, ',');
	if(s != nil)
		*s++ = '\0';
	e->a = findparty(q);
	e->b = s != nil ? findparty(s) : e->a;
	if(e->a > e->b){
		t = e->a;
		e->a = e->b;
		e->b = t;
	}
	return 1;
}

static int
message(char *s)
{
	Event *e;
	char *q, *r, *text, *to;

	text = strchr(s, ':');
	if(text != nil)
		*text++ = '\0';
	q = strchr(s, '-');
	while(q != nil && strchr("->x)", q[1]) == nil)
		q = strchr(q+1, '-');
	if(q == nil || q[1] == '\0')
		return 0;
	r = q;
	while(*r == '-')
		r++;
	to = r;
	while(*to == '>')
		to++;
	if(to == r)
		to++;		/* x or ) */
	if(*to == '+' || *to == '-')
		to++;
	if(text != nil && number > 0)
		text = smprint("%d. %s", number++, trim(text));
	e = addevent(Message, text);
	e->line.dash = r-q > 1;
	e->line.arrow = *r == '>' && r[1] != '>' ? 0 : 1;
	if(q > s && q[-1] == '<')
		q--;
	*q = '\0';
	e->a = findparty(s);
	e->b = findparty(to);
	return 1;
}

static int
seqline(char *s)
{
	static char *blocks[] = {"loop", "alt", "opt", "par", "critical", "break", "rect", "box", nil};
	static char *ignored[] = {"activate", "deactivate", "title", "create", "destroy", "link", "links", nil};
	char *t;
	int i;

	if((t = after(s, "participant")) != nil || (t = after(s, "actor")) != nil)
		return participant(t);
	if((t = after(s, "note")) != nil)
		return remark(t);
	if(after(s, "autonumber") != nil){
		number = 1;
		return 1;
	}
	for(i = 0; blocks[i] != nil; i++)
		if((t = after(s, blocks[i])) != nil){
			addevent(Open, *t == '\0' ? blocks[i] : smprint("%s [%s]", blocks[i], t));
			return 1;
		}
	if((t = after(s, "else")) != nil || (t = after(s, "and")) != nil || (t = after(s, "option")) != nil){
		addevent(Else, *t == '\0' ? "" : smprint("[%s]", t));
		return 1;
	}
	if(after(s, "end") != nil){
		addevent(Close, nil);
		return 1;
	}
	for(i = 0; ignored[i] != nil; i++)
		if(after(s, ignored[i]) != nil)
			return 1;
	return message(s);
}

/* leave room of n cells between parties a and b */
static void
room(int a, int b, int n)
{
	int i, d;

	d = n - (party[b].x - party[a].x);
	for(i = b; i < nparty && d > 0; i++)
		party[i].x += d;
}

static int
depth(void)
{
	Event *e;
	int n, max;

	n = 0;
	max = 0;
	for(e = event; e < event+nevent; e++){
		if(e->type == Open && ++n > max)
			max = n;
		if(e->type == Close)
			n--;
	}
	return max;
}

/* columns wide enough for all that is said between them; the full width */
static int
columns(int pad)
{
	Event *e;
	int i, w, a, b, right;

	party[0].x = pad + textwidth(party[0].name)/2 + 2;
	for(i = 1; i < nparty; i++)
		party[i].x = party[i-1].x + (textwidth(party[i-1].name) + textwidth(party[i].name))/2 + 6;
	right = 0;
	for(e = event; e < event+nevent; e++)
		if(e->type == Remark && e->a == 0 && e->side < 0 && textwidth(e->text)+6+pad > party[0].x){
			w = textwidth(e->text)+6+pad - party[0].x;
			for(i = 0; i < nparty; i++)
				party[i].x += w;
		}
	for(e = event; e < event+nevent; e++){
		w = textwidth(e->text);
		a = e->a < e->b ? e->a : e->b;
		b = e->a < e->b ? e->b : e->a;
		if(e->type == Message && a != b)
			room(a, b, w+4);
		else if(e->type == Message && a+1 < nparty)
			room(a, a+1, w+8);
		else if(e->type == Remark && e->side > 0 && a+1 < nparty)
			room(a, a+1, w+8);
		else if(e->type == Remark && e->side < 0 && a > 0)
			room(a-1, a, w+8);
		else if(e->type == Remark && e->side == 0 && a != b)
			room(a, b, w);
	}
	for(e = event; e < event+nevent; e++){
		w = textwidth(e->text);
		if(e->type == Message && e->a == e->b && party[e->a].x+w+6 > right)
			right = party[e->a].x+w+6;
		if(e->type == Remark && e->side > 0 && party[e->a].x+w+6 > right)
			right = party[e->a].x+w+6;
		if(e->type == Remark && e->side == 0 && e->a == e->b && party[e->a].x+w/2+4 > right)
			right = party[e->a].x+w/2+4;
	}
	i = nparty-1;
	w = party[i].x + textwidth(party[i].name)/2 + 3;
	return (w > right ? w : right) + pad;
}

/* draw p's line as far as row y; it goes on from row to */
static void
lifeline(Diagram *d, Party *p, int y, int to)
{
	Point pt[2];
	Edge e;

	memset(&e, 0, sizeof e);
	e.dash = 1;
	pt[0] = Pt(p->x, p->from);
	pt[1] = Pt(p->x, y);
	if(y > p->from)
		addline(d, pt, 2, &e);
	p->from = to;
}

/* break the lines that would run through text from x0 to x1 */
static void
clear(Diagram *d, int x0, int x1, int y, int h)
{
	int i;

	for(i = 0; i < nparty; i++)
		if(party[i].x >= x0 && party[i].x <= x1)
			lifeline(d, &party[i], y-1, y+h);
}

static int
drawmessage(Diagram *d, Event *e, int y)
{
	Point p[4];
	int a, b, mid, w, h;

	a = party[e->a].x;
	b = party[e->b].x;
	w = textwidth(e->text);
	h = *e->text == '\0' ? 0 : textlines(e->text);
	if(a == b){
		p[0] = Pt(a, y);
		p[1] = Pt(a+3, y);
		p[2] = Pt(a+3, y+h+1);
		p[3] = Pt(a, y+h+1);
		addline(d, p, 4, &e->line);
		addtext(d, Sleft, a+5, y+1, e->text);
		return y+h+3;
	}
	mid = (a+b)/2;
	if(h > 0)
		clear(d, mid-w/2, mid+w/2, y, h);
	addtext(d, Stext, mid, y, e->text);
	y += h;
	p[0] = Pt(a, y);
	p[1] = Pt(b, y);
	addline(d, p, 2, &e->line);
	return y+2;
}

static int
drawremark(Diagram *d, Event *e, int y)
{
	int x, w, h;

	w = textwidth(e->text)+4;
	h = textlines(e->text)+2;
	if(e->side < 0)
		x = party[e->a].x - 1 - w;
	else if(e->side > 0)
		x = party[e->a].x + 2;
	else{
		if(party[e->b].x - party[e->a].x + 5 > w)
			w = party[e->b].x - party[e->a].x + 5;
		x = (party[e->a].x + party[e->b].x)/2 - w/2;
	}
	if(e->side == 0)
		clear(d, x, x+w-1, y+1, h-2);
	addshape(d, Sbox, x, y, w, h);
	addtext(d, Stext, x+w/2, y+1, e->text);
	return y+h+1;
}

static void
across(Diagram *d, int x0, int x1, int y)
{
	Point p[2];
	Edge e;

	memset(&e, 0, sizeof e);
	e.dash = 1;
	p[0] = Pt(x0, y);
	p[1] = Pt(x1, y);
	addline(d, p, 2, &e);
}

Diagram*
sequence(char **line, int n)
{
	int stack[Maxdepth];
	Diagram *d;
	Event *e;
	int i, y, w, h, level;

	nparty = 0;
	nevent = 0;
	number = 0;
	for(i = 0; i < n; i++)
		if(!seqline(line[i])){
			warn("mermaid: can't understand: %s", line[i]);
			return nil;
		}
	if(nparty == 0)
		return nil;
	d = emalloc(sizeof *d);
	d->tail = &d->shape;
	d->w = columns(3*depth());
	h = 0;
	for(i = 0; i < nparty; i++)
		if(textlines(party[i].name)+2 > h)
			h = textlines(party[i].name)+2;
	for(i = 0; i < nparty; i++){
		w = textwidth(party[i].name)+4 | 1;
		addshape(d, Sbox, party[i].x-w/2, 0, w, h);
		addtext(d, Stext, party[i].x, 1, party[i].name);
		party[i].from = h-1;
	}
	y = h+1;
	level = 0;
	for(e = event; e < event+nevent; e++)
		switch(e->type){
		case Message:
			y = drawmessage(d, e, y);
			break;
		case Remark:
			y = drawremark(d, e, y);
			break;
		case Open:
			if(level < Maxdepth)
				stack[level] = y;
			clear(d, 3*level+2, 3*level+2+textwidth(e->text), y+1, 1);
			addtext(d, Sleft, 3*level+2, y+1, e->text);
			level++;
			y += 3;
			break;
		case Else:
			if(level == 0)
				break;
			i = 3*(level-1);
			across(d, i, d->w-1-i, y);
			clear(d, i+2, i+2+textwidth(e->text), y+1, 1);
			addtext(d, Sleft, i+2, y+1, e->text);
			y += 3;
			break;
		case Close:
			if(level == 0)
				break;
			level--;
			if(level < Maxdepth)
				addshape(d, Sframe, 3*level, stack[level], d->w-6*level, y-stack[level]);
			y++;
			break;
		}
	for(i = 0; i < nparty; i++)
		lifeline(d, &party[i], y-1, y);
	d->h = y;
	return d;
}
