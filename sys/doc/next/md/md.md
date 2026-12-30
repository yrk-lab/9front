---
title: Writing Plan 9 Documents in Markdown
author: Yaroslav Kolomiiets
date: December 2026
abstract: Md translates Markdown for the formatting programs of Plan 9. Tables go through tbl, equations through eqn and diagrams through pic, and one file is good for paper, for the screen and for a terminal. This paper describes it by example. It is itself written in Markdown. Most of the code, and the first draft of this text, were written with Claude, an AI model.
---

## Introduction

The documents of Plan 9 are written for *troff*, with the *ms* or *man*
macros, and pass through *pic*, *tbl* and *eqn* on their way. Those programs
do their work well, and all else in the system knows them: `proof` shows
their output, `page` and `lp` turn it into PostScript, and `man` sets a
manual page on demand. Their input is another matter. Few people who
write a document today know it, and most know Markdown.

*Md* adds a step in front and leaves the rest as it is. It reads Markdown and
writes what a person would have typed for *troff*:

```
md paper.md | pic | tbl | eqn | troff -ms | page
```

The aim is that new documents can be written in Markdown while old ones, and
the tools for both, stay as they are.

## Getting started

Put this into a file `hello.md`:

```
# Hello

This is *Markdown*. It has

- **bold** and *italic* words,
- `literal` ones,
- and lists.
```

Then look at it in any of these ways:

```
md hello.md | troff -ms -Tutf | proof
md hello.md | troff -ms | page
md hello.md | nroff -ms
md -h hello.md >hello.html
```

`Proof` shows the page in a window at once, `page` by way of PostScript, as a
printer would have it. `Nroff` writes text for a terminal. The last line makes
a page for a web browser.

A document with tables, equations or diagrams needs the preprocessors, in
this order; for *nroff*, *tbl* alone is enough:

```
md paper.md | pic | tbl | eqn | troff -ms -Tutf | proof
md paper.md | tbl | nroff -ms | col
```

## The way through

Each kind of thing in a document has a program that knows how to set it.
*Md* only sorts them out:

```mermaid
flowchart TD
    md[paper.md] --> M((md))
    M -- "-ms, -man" --> pre[pic, tbl, eqn]
    M -- "-h" --> html[HTML]
    pre --> T[troff]
    M --> N[tbl, nroff]
    T --> proof & page
    N --> term[terminal]
```

This diagram was drawn from the following lines, by the path that it shows:

````
```mermaid
flowchart TD
    md[paper.md] --> M((md))
    M -- "-ms, -man" --> pre[pic, tbl, eqn]
    M -- "-h" --> html[HTML]
    pre --> T[troff]
    M --> N[tbl, nroff]
    T --> proof & page
    N --> term[terminal]
```
````

*Troff* and *nroff* get the same input. What *nroff* can't draw is there
twice, once for each of them, and they choose with `.ie n` and `.el`. There
is no need to say in advance where a document will be read.

## Text

The syntax is that of CommonMark[^1], with what GitHub adds to it: tables,
task lists, struck out text, footnotes and bare web addresses. A document may
begin with a few lines about itself:

```
---
title: Writing Plan 9 Documents in Markdown
date: December 2026
abstract: Md translates Markdown for ...
---
```

There can be an `author`, too, or several with commas between them. Without
these lines the first heading is the title.

Lists nest, and may be numbered or have boxes to tick. This

```
1. Write it.
2. Look at it:
   - with `proof`, while you write;
   - with `page`, before you print.

- [x] spelling
- [ ] references

-m *mag*
: Magnify by *mag*.
```

becomes this:

1. Write it.
2. Look at it:
   - with `proof`, while you write;
   - with `page`, before you print.

- [x] spelling
- [ ] references

-m *mag*
: Magnify by *mag*.

The last form, a term and a line that begins with a colon, is for the options
of a command. In a manual page it is what `.TP` makes.

A footnote is a mark in the text, `[^1]`, and a line anywhere that begins
with `[^1]:`. *Ms* puts it at the foot of the page.

[^1]: The specification is at https://spec.commonmark.org. Of its 652
    examples *md* agrees with 649.

## Tables

A table is typed so that it can be read as it is:

```
| Program | Reads      | Lines |
|:--------|:----------:|------:|
| `tbl`   | tables     |    12 |
| `eqn`   | equations  |     7 |
| `pic`   | *diagrams* |   105 |
```

The colons set a column to the left, the middle or the right:

| Program | Reads      | Lines |
|:--------|:----------:|------:|
| `tbl`   | tables     |    12 |
| `eqn`   | equations  |     7 |
| `pic`   | *diagrams* |   105 |

If the cells are too long for the page, *md* gives the wide columns a share of
it and has *tbl* fold their text.

## Equations

Equations are in the notation of LaTeX, between dollar signs. The line

```
The roots of $ax^2 + bx + c = 0$ are real if $b^2 \ge 4ac$.
```

is set like this: The roots of $ax^2 + bx + c = 0$ are real if $b^2 \ge 4ac$.
Two dollar signs put an equation on a line of its own:

```
$$
x = \frac{-b \pm \sqrt{b^2 - 4ac}}{2a}
$$
```

$$
x = \frac{-b \pm \sqrt{b^2 - 4ac}}{2a}
$$

Sums, integrals, matrices and cases work as well:

```
$$
\sum_{i=1}^{n} i = \frac{n(n+1)}{2}, \qquad
\int_0^\infty e^{-x^2}\,dx = \frac{\sqrt{\pi}}{2}
$$

$$
R = \begin{pmatrix} \cos\theta & -\sin\theta \\
    \sin\theta & \cos\theta \end{pmatrix}, \quad
|x| = \begin{cases} x & \text{if } x \ge 0 \\
    -x & \text{otherwise} \end{cases}
$$
```

$$
\sum_{i=1}^{n} i = \frac{n(n+1)}{2}, \qquad
\int_0^\infty e^{-x^2}\,dx = \frac{\sqrt{\pi}}{2}
$$

$$
R = \begin{pmatrix} \cos\theta & -\sin\theta \\
    \sin\theta & \cos\theta \end{pmatrix}, \quad
|x| = \begin{cases} x & \text{if } x \ge 0 \\
    -x & \text{otherwise} \end{cases}
$$

*Eqn* sets them on paper. A terminal has a single line for each, in the
characters that Unicode has for it: roots, signs and small raised figures.

## Diagrams

Diagrams are in the notation of Mermaid. *Md* knows three kinds of it:
flowcharts, as above, state diagrams and sequence diagrams. It finds the
places of the boxes and lines itself and hands the drawing to *pic*.

````
```mermaid
stateDiagram-v2
    [*] --> Ready
    Ready --> Running : schedule
    Running --> Ready : preempt
    Running --> [*] : exit
```
````

```mermaid
stateDiagram-v2
    [*] --> Ready
    Ready --> Running : schedule
    Running --> Ready : preempt
    Running --> [*] : exit
```

A sequence diagram shows who says what to whom:

````
```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    C->>S: Tversion
    S-->>C: Rversion
    C->>S: Tattach
    S-->>C: Rattach
    Note over C,S: the root is known
```
````

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    C->>S: Tversion
    S-->>C: Rversion
    C->>S: Tattach
    S-->>C: Rattach
    Note over C,S: the root is known
```

On a terminal the lines are box drawing characters, as the picture in the next
section shows.

Who prefers to draw by hand still can. A block marked `pic`, `grap`, `tbl` or
`eqn` goes to that program unchanged:

````
```pic
box "disk"; arrow; ellipse "cache"; arrow; box "process"
```
````

```pic
box "disk"; arrow; ellipse "cache"; arrow; box "process"
```

## Pictures

A picture is named as anywhere in Markdown, relative to the document:

```
![This paper in proof and in nroff](fig1.png)
```

![This paper in proof and in nroff](fig1.png)

It may be PNG, JPEG, GIF, BMP, TIFF or encapsulated PostScript, and has to be a
local file. *Md* turns it into PostScript and puts it into its output, between
the lines for *troff*, which passes it on. So the output needs no other
file, and can be sent to a printer or another machine. *Proof* and *page* both
show the picture; *nroff* has the words between the brackets instead.

## Manual pages

With the option `-man`, *md* writes a manual page. The headings are the usual
ones, and the title has the section in it:

```
# greet(1)

## NAME

greet - say hello

## SYNOPSIS

**greet** [ **-l** ] [ *name* ]

## DESCRIPTION

*Greet* says hello to *name*, or to the world.

-l
: Say it loudly.
```

Installed with

```
md -man greet.md >/sys/man/1/greet
```

it is a page like the others for `man`, `man -p` and `man -P`. *Man* shows

```
GREET(1)                                       GREET(1)

NAME
     greet - say hello

SYNOPSIS
     greet [ -l ] [ name ]

DESCRIPTION
     Greet says hello to name, or to the world.

     -l   Say it loudly.
```

## The Web

`md -h` writes a page of HTML. Tables are HTML's own, equations become MathML
and diagrams SVG, and pictures are inside the page. Browsers show all of
these without a script. The option `-b` leaves out the head, for a
page that has one already.

## Papers in this directory

The *mkfile* in `/sys/doc` makes a document from `paper.md` as it does from
`paper.ms`. Add `paper` to the list `ALL` there, and type one of

```
mk paper.ps
mk paper.pdf
mk paper.page
```

This paper, which has a picture, is in a directory of its own.

## What had to change

Three programs did less than the documents asked of them.

*Tr2post*, which writes PostScript for `page` and `lp`, refused pictures in
its input as not implemented, although its description had them. It takes them
now.

*Proof* left pictures out. It now has *gs* draw them.

*Col*, which puts the lines of *nroff* into order, lost most of the box
drawing characters, because it looked at one byte of each. It keeps whole
characters now.

## Limits

- Mermaid's other diagrams, such as pie charts, are shown as text. Colors and
  styles are ignored.
- Text in a diagram is taken to have letters of one width, so boxes may be
  wider than need be.
- In print, code can have only the characters of the font for it, which has
  none for drawing boxes.
- HTML in a document is left out, except in HTML.
- The address of a link follows it in parentheses, but not in a table, where
  it would have no room.

The manual page *md*(1) has the rest.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.
