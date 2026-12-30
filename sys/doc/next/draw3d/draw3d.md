---
title: Triangles in the Draw Device
author: Yaroslav Kolomiiets
date: December 2026
abstract: The draw device of 9front draws triangles by one message, G. It holds only the names of images and the part that each is to play. This paper says what it carries, shows by examples what an image can be to it, and says why it was enough for games, video and web pages. Most of the code, and the first draft of this text, were written with Claude, an AI model.
---

## Introduction

Plan 9 draws by messages. A program writes them to `/dev/draw`, naming images
by number, and the device draws; neither knows where the other runs. For three
dimensions the usual course is a second interface beside that one, with
contexts, vertex arrays, textures and shaders of its own. The extension
described here, *draw3d*, has none of these. All it draws with are images,
allocated, loaded, named and freed as ever. New are images of plain bytes, and
one message that says what to make of them.

![25 pots from one loaded pot: for each, 109 bytes of arguments and a message of 38](pots.png)

The pot above was sent once: 4,719 vertices, 9,438 triangles and a small
program, 170,248 bytes in three images. To draw all 25 again, turned otherwise,
takes 3,675. All pictures but the last were drawn so, by the processor alone;
most are shown reduced.

## What the messages carry

A client uses five messages, the last three new; with their lengths in bytes:

- **`b`**, 51: allocate an image; one of `BUF8` holds plain bytes.
- **`y`**, 21 and the data: load a rectangle of an image.
- **`B`**, 5: the image named holds a program. Check it and compile it.
- **`U`**, 13 and 4 a number: set some of a program's arguments.
- **`G`**, 38 and 8 a source: draw.

The fields of `G` called *dst*, *depth*, *program*, *vertices*, *indices* and
*source* are the numbers of images. *Mode* has the depth test and which side of
a triangle to leave out. *Count* indices are read from number *first* on, and
*base* is added to each, so that many models can share one buffer. *How* says
if a source is read smoothly, repeated or held at its edges, and whether from
smaller copies of itself where it is drawn small.

This is all of `G`, with the bytes that drew one of the pots under its fields:

```pic
.ps 8
boxht = .24
define f { box wid $1 $2; $3 at last box + (0,-.22); move to last box.e }
B: f(.24,"\f(CWG\fP","\f(CW47\fP"); f(.5,"dst","\f(CW3d\fP"); f(.5,"depth","\f(CW3c\fP"); f(.56,"program","\f(CW3e\fP")
f(.5,"mode","\f(CW09\fP"); f(.56,"vertices","\f(CW38\fP"); f(.52,"indices","\f(CW39\fP"); f(.42,"base","\f(CW0\fP")
f(.42,"first","\f(CW0\fP"); f(.48,"count","\f(CW6e9a\fP"); f(.24,"\fIn\fP","\f(CW00\fP"); S: f(.5,"source",""); f(.42,"how","")
"\fIn\fP times" at S.s + (.21,-.1); "1" at B + (0,.2); "4 bytes each" at B.e + (2.2,.2); "1" at S.w + (-.12,.2)
"4 and 4" at S.e + (-.04,.2)
.ps 10
```

There is no vertex in it, no color, no matrix and no light, and its length is
the same for one triangle as for a million. The rest is up to the
images it names.

## The parts of an image

An image gets its part from the message that names it, and keeps none
afterward. In one drawing the parts are these:

```pic
.ps 8
boxht = .28; boxwid = .8; linewid = .19
V: box "vertices"
I: box "indices" at V + (0,-.42)
P: ellipse wid .95 ht .42 "\fIvertex\fP" "\fIpart\fP" at V.e + (.85,-.21)
arrow from V.e to P.nw; arrow from I.e to P.sw
arrow right from P.e; R: ellipse wid .8 ht .42 "triangle" "to pixels"
arrow right from R.e; Q: ellipse wid .8 ht .42 "\fIpixel\fP" "\fIpart\fP"
arrow right from Q.e; T: ellipse wid .85 ht .42 "depth test," "Drawop"
D: box "dst" at T + (.98,.21)
Z: box "depth" at T + (.98,-.21)
arrow from T.ne to D.w; arrow <-> from T.se to Z.w
A: box ht .36 "program and" "arguments" at (P.x,P.y+.68)
S: box "sources" at (Q.x,Q.y+.68)
arrow from A.s to P.n; arrow from A.e to Q.nw
arrow from S.s to Q.n; arrow from S.sw to P.ne
line from D.n to (D.x,S.y) dashed .05; arrow from (D.x,S.y) to S.e dashed .05
line from Z.e right .1 dashed .05; line up (S.y-Z.y) dashed .05; line to (D.x,S.y) dashed .05
"in a later message" at ((D.x+S.e.x)/2,S.y+.09)
.ps 10
```

- **Vertices.** A row is a vertex. What the bytes in it are is said by the
  program, not by the image or the message: a place and a color, a place
  alone, weights of bones. Since rows are vertices, a load four bytes wide
  changes one field of all of them.
- **Indices.** Two-byte numbers of rows, three to a triangle. A vertex that
  six triangles share is stored and worked once. Without indices the rows
  are taken in order.
- **Program.** A list of instructions in two parts, one run for each vertex
  and one for each pixel. It keeps its arguments, so what is the same for a
  whole drawing is sent apart from what is drawn.
- **Sources.** What either part can look up: pictures, but as well
  tables, heights or the depths of an earlier drawing. A program can name
  many.
- **Depth.** How near the nearest thing so far is, at each pixel. It is
  tested and changed, and may have a byte of stencil beside it.
- **Dst.** Any picture: a window, an image off the screen, or one of floating
  point numbers, for light brighter than white.

The dashed line matters most. What one message drew, the next can read, as a
picture or as numbers; the client just names the image in another field. The
parts in italics are the client's, written in a small language, *dc*(8), and
translated when the client is built. The rest is fixed, as in most hardware.

## Geometry that stays

The program for the pots first names the six numbers of a row, and its
arguments:

```
struct vertex {
	float	pos[3];
	float	normal[3];
};
arg vec	mvp[4], light, color;
```

Then it says where a vertex lands, by a matrix:

```
void
vertex(void)
{
	position = vec(dp4(mvp[0], pos), dp4(mvp[1], pos),
		dp4(mvp[2], pos), dp4(mvp[3], pos));
	out0 = normal;
}
```

What it passes on, the normal, is spread over the triangle, and the other part
makes a color of it at each pixel:

```
void
pixel(void)
{
	float l = dp3(in0, light)*rsq(dp3(in0, in0));

	out = color*(0.25 + 0.75*max(l, 0));
	out.w = 1;
}
```

With a highlight, as in the picture, that is 18 instructions, 364 bytes. The
client loads it and two buffers:

```
r = Rect(0, 0, 24, nvert);
vbuf = allocimage(display, r, BUF8, 0, DNofill);
loadimage(vbuf, r, vert, 24*nvert);
/* the same for ibuf */
prog = allocprog(display, code, ncode);
```

For each pot, in each frame, it sends a `U` and a `G`:

```
progargs(prog, 0, arg, 24);	/* mvp, light, color */
drawtris(dst, depth, prog, Zbuf, vbuf, ibuf, 0, 0, nindex,
	nil, 0, SoverD);
```

The last argument is the *Drawop* that `draw` always had, and does the
blending.

## A picture as geometry

A row need not hold a place. Here it is only a column and a row of a grid.
The vertex part looks up the height there in a picture, its source, and the
slope, for the light, in the points beside it:

```
p = vec(at.x, 40*txl(at, height).x, at.y, 1);
```

![An image of 128 by 128 grays as a source, and what was drawn](land.png)

To raise a hill, draw on the picture on the left, with a brush, by `draw` or by
another `G`. The grid stays as it was. The colors are the pixel part's, which
picks them by height.

## A depth buffer as a picture

A point is in shadow if something is nearer to the lamp. So draw the scene
twice: first as the lamp sees it, wanting only the depth, then as the eye does,
with that depth as a source.

```
drawtris(none, map, dprog, Zbuf, vbuf, ibuf, 0, 0, nindex,
	nil, 0, S);
s.i = map;
s.how = Gclampu|Gclampv;
drawtris(dst, depth, prog, Zbuf, vbuf, ibuf, 0, 0, nindex,
	&s, 1, SoverD);
```

![The depth as the lamp sees it, near is dark, and the scene that reads it](shadow.png)

*Map* is `depth` in the first message and a source in the second, and the pot's
two buffers serve both, with another program. The pixel part of the
second compares, nine times, and averages, for a softer edge:

```
if(tex(in0 + vec(i, j, 0, 0), map).x > in0.z - 0.008)
	lit += 1.0/9;
```

## Three planes, one picture

Video comes as three planes, brightness and two of color at half the size.
They are three gray images, so three sources. `Builtin/yuv`, a program that is
in the server from the start, turns them to red, green and blue, by a matrix
that is its arguments.

![The three planes, loaded for each frame, and a screen that shows them](video.png)

`Yuvdraw`, for players, sends the two triangles of an upright rectangle. Here
they lean, and that is all the difference between a player and a screen on
a wall in a game.

## No model at all

Two triangles that cover the picture turn the pixel part into a function of the
place. On the left its source is the earlier drawing of the pot: a lens where
the mouse might be, and a blur elsewhere, as a desktop or a photograph may
want. On the right it has no source; the picture is 60 rounds of `z*z + c`,
written out by the translator.

![A program over an earlier picture, and one over nothing](pixels.png)

## Why one is enough

There were plans for more messages: for geometry that stays, for programs, for
video. They turned out to differ only in what they named. What makes `G` fit
them all is what it does not know:

- **What a vertex is.** The program says, and the server need not care.
- **What a buffer is for.** One type of bytes serves vertices, indices and
  programs, and the field that names an image decides its part.
- **What the picture means.** Light, fog, shadows, bones and color
  conversion are arithmetic, and arithmetic is the client's.
- **What went before.** Everything a drawing depends on is in the message or
  in an image it names. Only the *Drawop* is set before it, as it always was.
  Two libraries in one program can't upset each other.

The old virtues hold. Everything is checked before anything is drawn. A program
has no jumps, so its length tells its cost, which matters when a web page wrote
it. And the client may be on another machine; what stays loaded crosses once.

WebGL was the hard test. A port of WebKit has it by a back end that writes
*dc*, and it needed no new message: only a few instructions, the stencil, and
images of floating point numbers. *Minigl*, a library of some OpenGL 1.1,
brings GLQuake, Colobot and Warzone 2100. Below are *teapot3d*, a page of
three.js in WebKit, and Warzone.

![Teapot3d; a page of three.js in a WebKit browser; Warzone 2100](uses.png)

*Memdraw* draws all that `G` can say, and hardware only makes it faster. There
are drivers for three generations of Intel's graphics, AMD's GCN 1, the
VideoCore IV of the Raspberry Pi 3 and virtio-gpu. A frame of *teapot3d* took
7.8 ms on an Intel HD 520 and 47 by its processor; on the Pi, 86 and 154.

A program can't write a buffer, only pictures; it has no loops but those that
can be written out; edges are not smoothed. And `G` is on 9front alone, not yet
in *drawterm*.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.

The games and *WebKit* are the work of their own authors.

## Further reading

*Draw*(2), *draw*(3), *dc*(8), *drawprog*(6), and the specification, with its
reasons, in the *draw3d* repository.
