#include <u.h>
#include <libc.h>
#include <draw.h>
#include <thread.h>
#include <mouse.h>
#include <keyboard.h>
#include <control.h>

typedef struct Slider Slider;

enum
{
	Thumb	= 7,	/* the thumb's width along the track */
};

struct Slider
{
	Control;
	int		border;
	CImage	*image;
	CImage	*textcolor;
	CImage	*bordercolor;
	CImage	*indicatorcolor;
	int		absolute;
	int		max;
	int		vis;
	int		value;
	int		clamphigh;
	int		clamplow;
	int		horizontal;
	int		lastbut;
	int		hasfocus;
};

enum{
	EAbsolute,
	EBorder,
	EBordercolor,
	EClamp,
	EFocus,
	EFormat,
	EHide,
	EImage,
	EIndicatorcolor,
	EMax,
	EOrient,
	ERect,
	EReveal,
	EShow,
	ESize,
	EValue,
	EVis,
};

static char *cmds[] = {
	[EAbsolute] =		"absolute",
	[EBorder] =		"border",
	[EBordercolor] =	"bordercolor",
	[EClamp] =		"clamp",
	[EFocus] = 		"focus",
	[EFormat] = 		"format",
	[EHide] =			"hide",
	[EImage] =		"image",
	[EIndicatorcolor] =	"indicatorcolor",
	[EMax] =			"max",
	[EOrient] =		"orient",
	[ERect] =			"rect",
	[EReveal] =		"reveal",
	[EShow] =			"show",
	[ESize] =			"size",
	[EValue] =			"value",
	[EVis] =			"vis",
};

static void
sliderfree(Control *c)
{
	Slider *s;

	s = (Slider*)c;
	_putctlimage(s->image);
	_putctlimage(s->textcolor);
	_putctlimage(s->bordercolor);
	_putctlimage(s->indicatorcolor);
}

/* r's corners cut round to bg */
static void
roundoff(Image *b, Rectangle r, Image *bg)
{
	Point p;

	if(Dx(r) < 4 || Dy(r) < 4)
		return;
	p = bg->r.min;
	draw(b, Rect(r.min.x, r.min.y, r.min.x+1, r.min.y+1), bg, nil, p);
	draw(b, Rect(r.max.x-1, r.min.y, r.max.x, r.min.y+1), bg, nil, p);
	draw(b, Rect(r.min.x, r.max.y-1, r.min.x+1, r.max.y), bg, nil, p);
	draw(b, Rect(r.max.x-1, r.max.y-1, r.max.x, r.max.y), bg, nil, p);
}

static void
slidershow(Slider *s)
{
	Rectangle r, t, f;
	int l, h, d, m, v;

	if (s->hidden)
		return;
	r = s->rect;
	draw(s->screen, r, s->image->image, nil, s->image->image->r.min);
	if(s->border > 0){
		_ctlframe(s->screen, r, s->border, s->bordercolor, s->image->image, 0);
		r = insetrect(r, s->border);
	}
	if(s->max <= 0)
		return;
	if(s->horizontal)
		d = Dx(r);
	else
		d = Dy(r);
	l = muldiv(s->value, d, s->max);
	h = muldiv(s->value+s->vis, d, s->max);
	if(s->clamplow && s->clamphigh){
		l = 0;
		h = d;
	}else if(s->clamplow){
		h = l;
		l = 0;
	}else if(s->clamphigh)
		h = d;
	/*
	 * as a scroll bar: a rule along the middle, the part from a
	 * clamped end to the value a rounded bar in the indicator
	 * colour, and a thumb at the value, or over the part when it
	 * has a size, ringed in the focus colour while keys come to it
	 */
	t = r;
	if(s->horizontal){
		m = (r.min.y+r.max.y)/2;
		draw(s->screen, Rect(r.min.x, m, r.max.x, m+1), display->theme[DBorder], nil, ZP);
		f = Rect(r.min.x+l, m-2, r.min.x+h, m+3);
	}else{
		m = (r.min.x+r.max.x)/2;
		draw(s->screen, Rect(m, r.min.y, m+1, r.max.y), display->theme[DBorder], nil, ZP);
		f = Rect(m-2, r.min.y+l, m+3, r.min.y+h);
	}
	if(s->clamplow || s->clamphigh){
		if(rectclip(&f, t)){
			draw(s->screen, f, s->indicatorcolor->image, nil, s->indicatorcolor->image->r.min);
			roundoff(s->screen, f, s->image->image);
		}
		if(s->clamplow && s->clamphigh)
			goto Flush;
		v = s->clamplow? h : l;
		if(s->horizontal)
			f = Rect(r.min.x+v-Thumb/2, r.min.y+1, r.min.x+v-Thumb/2+Thumb, r.max.y-1);
		else
			f = Rect(r.min.x+1, r.min.y+v-Thumb/2, r.max.x-1, r.min.y+v-Thumb/2+Thumb);
	}else if(s->horizontal){
		f.min.y = r.min.y+1;
		f.max.y = r.max.y-1;
	}else{
		f.min.x = r.min.x+1;
		f.max.x = r.max.x-1;
	}
	if(rectclip(&f, t)){
		drawthumb(s->screen, f, s->image->image, Lit);
		if(s->hasfocus){
			f = insetrect(f, -1);
			rectclip(&f, t);
			border(s->screen, f, 1, display->theme[DFocus], ZP);
			roundoff(s->screen, f, s->image->image);
		}
	}
Flush:
	flushimage(display, 1);
}

static void
sliderctl(Control *c, CParse *cp)
{
	int cmd, prev;
	Rectangle r;
	Slider *s;

	s = (Slider*)c;
	cmd = _ctllookup(cp->args[0], cmds, nelem(cmds));
	switch(cmd){
	default:
		ctlerror("%q: unrecognized message '%s'", s->name, cp->str);
		break;
	case EAbsolute:
		_ctlargcount(s, cp, 2);
		s->absolute = cp->iargs[1];
		break;
	case EBorder:
		_ctlargcount(s, cp, 2);
		if(cp->iargs[1] < 0)
			ctlerror("%q: bad border: %c", s->name, cp->str);
		s->border = cp->iargs[1];
		break;
	case EBordercolor:
		_ctlargcount(s, cp, 2);
		_setctlimage(s, &s->bordercolor, cp->args[1]);
		break;
	case EClamp:
		_ctlargcount(s, cp, 3);
		if(strcmp(cp->args[1], "high") == 0)
			s->clamphigh = cp->iargs[2];
		else if(strcmp(cp->args[1], "low") == 0)
			s->clamplow = cp->iargs[2];
		else
			ctlerror("%q: unrecognized clamp: %s", s->name, cp->str);
		break;
	case EFocus:
		_ctlargcount(s, cp, 2);
		prev = s->hasfocus;
		s->hasfocus = cp->iargs[1];
		if(s->hasfocus != prev)
			slidershow(s);
		break;
	case EFormat:
		_ctlargcount(s, cp, 2);
		s->format = ctlstrdup(cp->args[1]);
		break;
	case EHide:
		_ctlargcount(s, cp, 1);
		s->hidden = 1;
		break;
	case EImage:
		_ctlargcount(s, cp, 2);
		_setctlimage(s, &s->image, cp->args[1]);
		break;
	case EIndicatorcolor:
		_ctlargcount(s, cp, 2);
		_setctlimage(s, &s->indicatorcolor, cp->args[1]);
		break;
	case EMax:
		_ctlargcount(s, cp, 2);
		if(cp->iargs[1] < 0)
			ctlerror("%q: negative max value: %s", s->name, cp->str);
		if(s->max != cp->iargs[1]){
			s->max = cp->iargs[1];
			slidershow(s);
		}
		break;
	case EOrient:
		_ctlargcount(s, cp, 2);
		prev = s->horizontal;
		if(strncmp(cp->args[1], "hor", 3) == 0)
			s->horizontal = 1;
		else if(strncmp(cp->args[1], "ver", 3) == 0)
			s->horizontal = 0;
		else
			ctlerror("%q: unrecognized orientation: %s", s->name, cp->str);
		if(s->horizontal != prev)
			slidershow(s);
		break;
	case ERect:
		_ctlargcount(s, cp, 5);
		r.min.x = cp->iargs[1];
		r.min.y = cp->iargs[2];
		r.max.x = cp->iargs[3];
		r.max.y = cp->iargs[4];
		if(Dx(r)<=0 || Dy(r)<=0)
			ctlerror("%q: bad rectangle: %s", s->name, cp->str);
		s->rect = r;
		break;
	case EReveal:
		_ctlargcount(s, cp, 1);
		s->hidden = 0;
		slidershow(s);
		break;
	case EShow:
		_ctlargcount(s, cp, 1);
		slidershow(s);
		break;
	case ESize:
		if (cp->nargs == 3)
			r.max = Pt(0x7fffffff, 0x7fffffff);
		else{
			_ctlargcount(s, cp, 5);
			r.max.x = cp->iargs[3];
			r.max.y = cp->iargs[4];
		}
		r.min.x = cp->iargs[1];
		r.min.y = cp->iargs[2];
		if(r.min.x<=0 || r.min.y<=0 || r.max.x<=0 || r.max.y<=0 || r.max.x < r.min.x || r.max.y < r.min.y)
			ctlerror("%q: bad sizes: %s", s->name, cp->str);
		s->size.min = r.min;
		s->size.max = r.max;
		break;
	case EValue:
		_ctlargcount(s, cp, 2);
		if(s->value != cp->iargs[1]){
			s->value = cp->iargs[1];
			slidershow(s);
		}
		break;
	case EVis:
		_ctlargcount(s, cp, 2);
		if(s->vis != cp->iargs[1]){
			s->vis = cp->iargs[1];
			slidershow(s);
		}
		break;
	}
}

static void
slidermouse(Control *c, Mouse *m)
{
	Rectangle r;
	int v, l, d, b;
	Slider *s;

	s =(Slider*)c;
	if(m->buttons == 0){
		/* buttons now up */
		s->lastbut = 0;
		return;
	}
	if(!s->absolute && s->lastbut==m->buttons && s->lastbut!=2){
		/* clicks only on buttons 1 & 3; continuous motion on 2 (or when absolute) */
		return;
	}
	if(s->lastbut!=0 && m->buttons!=s->lastbut){
		/* buttons down have changed; wait for button up */
		return;
	}
	s->lastbut = m->buttons;

	r = insetrect(s->rect, s->border);
	if(s->horizontal){
		v = m->xy.x - r.min.x;
		d = Dx(r);
	}else{
		v = m->xy.y - r.min.y;
		d = Dy(r);
	}
	if(s->absolute)
		b = 2;
	else
		b = m->buttons;
	switch(b){
	default:
		return;
	case 1:
		l = s->value - muldiv(v, s->vis, d);
		break;
	case 2:
		l = muldiv(v, s->max, d);
		break;
	case 4:
		l = s->value + muldiv(v, s->vis, d);
		break;
	}
	if(l < 0)
		l = 0;
	if(l > s->max)
		l = s->max;
	if(l != s->value){
		s->value = l;
		chanprint(s->event, s->format, s->name, s->value);
		slidershow(s);
	}
}

/*
 * with the focus, the arrow keys along it move the value a step
 * (vis, or a twentieth of max), Home and End to its ends
 */
static void
sliderkeys(Control *c, Rune *rp)
{
	Slider *s;
	int l, step;

	s = (Slider*)c;
	step = s->vis;
	if(step <= 0)
		step = (s->max+19)/20;
	l = s->value;
	for(; *rp != L'\0'; rp++)
		switch(*rp){
		case Kleft:
			if(s->horizontal)
				l -= step;
			break;
		case Kright:
			if(s->horizontal)
				l += step;
			break;
		case Kup:
			if(!s->horizontal)
				l -= step;
			break;
		case Kdown:
			if(!s->horizontal)
				l += step;
			break;
		case Khome:
			l = 0;
			break;
		case Kend:
			l = s->max;
			break;
		}
	if(l < 0)
		l = 0;
	if(l > s->max)
		l = s->max;
	if(l != s->value){
		s->value = l;
		chanprint(s->event, s->format, s->name, s->value);
		slidershow(s);
	}
}

Control*
createslider(Controlset *cs, char *name)
{
	Slider *s;

	s = (Slider*)_createctl(cs, "slider", sizeof(Slider), name);
	s->image = _getctlimage("back");
	s->textcolor = _getctlimage("text");
	s->bordercolor = _getctlimage("border");
	s->indicatorcolor = _getctlimage("select");
	s->format = ctlstrdup("%q: value %d");
	s->border = 0;
	s->mouse = slidermouse;
	s->key = sliderkeys;
	s->ctl = sliderctl;
	s->exit = sliderfree;
	return (Control*)s;
}
