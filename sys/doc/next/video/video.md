---
title: Films in the Draw Device
author: Yaroslav Kolomiiets
date: December 2026
abstract: 9front now plays films in its windows, on old laptops and on a Raspberry Pi 3, and up to 1920 by 1080 where there is hardware to decode them. Three things carry them: one drawing call, a file that tells when the screen is between two pictures, and a file that decodes. No pixel passes through the player. This paper describes the three, why they fit every machine, and what they cost. Most of the code, and the first draft of this text, were written with Claude, an AI model.
---

## Introduction

A film is the plainest thing to draw: a rectangle, 25 times a second. Plan 9
could always do it, slowly. A player such as *treason* decodes a frame, turns
it into red, green and blue, and loads the result like any other image, and
the draw device scales it. On a Sandy Bridge laptop a small film of 640 by
360, smoothly scaled to twice its size, took 109 ms a frame. There are 40.

The design here has three rules:

- The player says *what* to show and *when*, and touches no pixels.
- Any machine can play films. Graphics hardware only makes it cheaper.
- The kernel knows nothing of film files, sound or players.

![A desktop with two films, and a third on a wall behind a teapot](fig1.png)

Above, two copies of the player run beside *teapot3d*, which has a third film
on the wall behind its pot. The machine is a virtual one with no graphics
processor, so all of it is decoded and drawn in software; `engine` in the
terminal window says just that. (The bird is from *Big Buck Bunny*, © Blender
Foundation, CC BY 3.0. The calendar is *Mobcal*, a common test clip, used for
most of the measurements here.)

## Where the time goes

A decoder does not produce colors. It produces three pictures: the brightness
*Y* at full size, and two color differences, *Cb* and *Cr*, usually at half
the width and height, since the eye sees color less sharply. So a pixel takes
1.5 bytes and not four.

In the old way, the small film on the Sandy Bridge laptop takes 1.4 ms to
convert, 1.0 to load, 4.1 to show, and 105 to scale. On a Raspberry Pi 3 it is
236 ms in all. At its own size the film is fine, but nobody watches a film at
its own size.

So the server converts and scales in one step, as late as possible. The planes
are small, and a full screen costs no more to send than a window. The work is
also just what graphics processors are built for, and the server is where they
are.

## One call

The planes are ordinary images, of the grey kind the draw device has always
had. They are allocated once, and loaded for each frame:

```
y = allocimage(display, Rect(0,0,w,h), GREY8, 0, DBlack);
u = allocimage(display, Rect(0,0,w/2,h/2), GREY8, 0, DBlack);
v = allocimage(display, Rect(0,0,w/2,h/2), GREY8, 0, DBlack);
...
yuvdraw(screen, r, y, u, v, Rect(0,0,w<<16,h<<16),
	Ysmooth|Ybt709);
```

This draws the whole picture into the rectangle *r* of the window. The last
rectangle is the part of the picture to show, in fractions of a pixel, so a
player can crop, pan and zoom without a copy. The flags choose the filter and
which of the two usual color matrices the film was made with.

![The planes Y, Cb and Cr; the picture; a part of it, enlarged](fig2.png)

From the left: *Y*; *Cb* above *Cr*; and what two calls of `yuvdraw` make of
them, one with the whole picture and one with 94 by 90 pixels around the head.

The call says little, and that is why it fits everywhere:

- **Every source gives planes.** Software decoders, hardware decoders, JPEG
  files and cameras all do, or nearly. The sizes of the planes tell the
  layout. If *Cb* is as high as *Y*, as from many cameras, that works too,
  with no flag for it.
- **Any image can be the target.** A window half covered by another is the
  ordinary case. *Teapot3d* draws the film into a texture, and then draws the
  wall with it.
- **It says what, not how.** *Memdraw* does it in a loop, a graphics processor
  by a short program, and a display that can mix in a film by itself could do
  it with neither.

`Yuvdraw` has no message of its own. It is a case of `G`, which draws
triangles with small programs: two triangles, three source images, and a
program, `builtin/yuv`, whose arguments are the color matrix. That is about
300 bytes a frame. The server sees that the triangles make a plain rectangle
and takes the fast path. This matters. By *memdraw*, a picture of 1280 by 720
takes 13 ms that way, and 375 in the general way.

These are the milliseconds a frame for the film of 640 by 360, scaled smoothly
to about 1280 by 720, on the Pi to 999 by 562. For each machine, from the top:
the old way, `yuvdraw` by *memdraw*, and by the graphics processor.

```pic
.ps 8
k = .014
define bar {
	box wid $2*k ht .1 with .nw at (0,$1) $3
	sprintf("%g",$2) ljust at ($2*k+.05,$1-.05)
}
define mach {
	$2 rjust at (-.08,$1-.19)
	bar($1,$3,)
	bar($1-.14,$4,fill .7)
	bar($1-.28,$5,fill 0)
}
box invis wid .3 ht .1 with .nw at (-2,0)
mach(0,"Intel HD 3000 (Sandy Bridge)",109,10.3,4.5)
mach(-.48,"Intel GMA 950 (945GM)",147,18.9,11.2)
mach(-.96,"Raspberry Pi 3 (VideoCore IV)",236,24.7,17.8)
.ps 10
```

Most of the gain needs no hardware. The loop in *memdraw* stretches each row
once and keeps it for the lines below, and never stores the picture in a form
it does not need. All of the graphics drivers in 9front that draw triangles
draw films too.

## When to show it

A monitor reads the screen's memory from top to bottom, 60 times a second. If
the picture changes under way, the top is old and the bottom new, and the film
shows a tear. There is a short pause between two readings, the *vertical
blank*, and a player should change the picture then. Nothing in Plan 9 told it
when.

Now each connection to the draw device has a file for it. A read waits for the
next blank and returns a line:

```
% cat /dev/draw/3/vblank
msc 123456 ust 9876543210 shown 4711 held 1
```

`Msc` counts blanks, `ust` is the time this one began, and `shown` tells how
many of the client's flushes are on the screen. A driver only has to say in
how many lines the next blank comes; one that can't gets a timer of 60 Hz.
`Waitvblank` reads the file.

To wait and then draw is not enough. Three more things keep the picture whole:

- The file follows the monitor that the window is on. A laptop's panel and the
  monitor beside it run at 59.97 and 60.00 Hz, and drift apart.
- Most drivers draw in memory and copy to the screen at a flush. Drawn after
  the blank, a film would come 4 ms into the picture. `Held` tells the player
  that this is so, and it draws before the blank and only flushes in it.
- Under the window system *riva* the kernel composes the windows, and does so
  while the player waits.

```pic
.ps 8
define tick { line from ($1,-.12) to ($1,.42) dashed .04; $2 at ($1,.52) }
line from (0,0) to (5.6,0)
tick(.9,"blank"); tick(2.9,"blank"); tick(4.9,"blank")
define ev { box ht .2 wid $2 with .sw at ($1,.04) $3 $4 }
ev(.05,.7,"\f(CWyuvdraw\fP",)
ev(.9,.14,,fill 0)
ev(1.08,.8,"decode next",fill .9)
ev(1.95,.7,"\f(CWyuvdraw\fP",)
ev(2.9,.14,,fill 0)
ev(3.08,.8,"decode next",fill .9)
ev(3.95,.7,"\f(CWyuvdraw\fP",)
ev(4.9,.14,,fill 0)
"\f(CWflush\fP" at (.97,-.2); "\f(CWflush\fP" at (2.97,-.2); "\f(CWflush\fP" at (4.97,-.2)
"time" at (5.45,-.12)
.ps 10
```

At 1920 by 1080 this leaves 2.1 ms of work for the blank, not 7.7, and no
tear.

Sound needs nothing new. The length of `/dev/audio` is the number of bytes not
yet played, so a player knows what is being heard. It shows each picture at
the blank nearest its time in the sound. On the laptop the two stay 2 to 3 ms
apart on average, and 30 at most. A picture that comes too late is dropped.

## Who decodes

What remains is decoding: in software 32 ms for a frame of 1280 by 720 on the
Sandy Bridge laptop, and 94 on the Pi. Both have hardware for H.264. They
could hardly be less alike. The laptop's *engine* must be told everything
about a frame: its references, its weights, where each slice begins. The Pi's
belongs to its firmware, which takes the film as it comes and gives back
pictures.

One file serves both. `/dev/draw/n/video` takes three messages:

- `O` starts a stream: its size, and how many frames to keep.
- `D` decodes a frame. It has the frame's *parameters*, in a fixed form, and
  after them the coded frame, whole, as it stands in the film.
- `S` shows: it waits for a frame, and puts it into three images, named by
  their ids. They are the ones that `yuvdraw` takes.

The trick is that `D` has the headers twice: as they came, in the coded frame,
and worked out by the client, in the parameters. An engine goes by the
parameters, and firmware ignores them. The client can't tell which it has.

```pic
.ps 8
boxht = .28; boxwid = .85
P: box wid .8 "player"
F: box ht .28 wid .6 "film" at P + (-1.05,0)
arrow from F.e to P.w
V: box wid .95 "\f(CWvideo\fP file" at P + (1.35,.45)
D: box wid .95 "\f(CWdata\fP file" at P + (1.35,-.45)
arrow from P.e to V.w; arrow from P.e to D.w
"\f(CWO D S\fP" at P + (.5,.34)
"\f(CWyuvdraw\fP" at P + (.5,-.4)
E: box wid 1.3 "engine, firmware" "or \fIvideofs\fP" ht .34 at V + (1.55,0)
I: box wid .9 "Y, Cb, Cr" at (E.x, P.y)
W: box wid 1.3 "processor or" "graphics processor" ht .34 at D + (1.55,0)
arrow from V.e to E.w; arrow from D.e to W.w
arrow from E.s to I.n; arrow from I.s to W.n
S: box wid .6 "screen" at W + (1.3,0)
arrow from W.e to S.w
.ps 10
```

The work is split so that the kernel stays small and safe. Reading headers and
keeping track of references, some 1,300 lines, is in the player, where a
mistake costs a process. The kernel checks the parameters and builds the
engine's commands itself. No client ever hands it any, so it needs no code to
inspect them. The driver for the laptops is 1,000 lines, and the one for the
Pi 1,700.

`S` makes a copy, from the engine's own layout to plain planes. Decoding and
copying take 2.7 ms together on the laptop, and drawing knows only one kind of
picture.

## Machines without a decoder

The 945GM laptop has none. The usual answer is a library that decodes in the
player when the hardware can't. Plan 9 has a better one. *Videofs* is a file
server that serves `/dev/video`, with the same three messages, and decodes in
software. It puts the planes into the player's images by writing to the
player's own connection, which a process of the same user may open. The player
opens the one file or else the other.

Milliseconds a frame, in software (white) and by the hardware (black):

```pic
.ps 8
k = .03; box invis wid .3 ht .1 with .nw at (-2.4,0)
define bar { box wid $2*k ht .1 with .nw at (0,$1) $3; sprintf("%g",$2) ljust at ($2*k+.05,$1-.05) }
define both { $2 rjust at (-.08,$1-.12); bar($1,$3,); bar($1-.14,$4,fill 0) }
both(0,"Intel HD 3000, 1280 by 720",31.7,2.7); both(-.32,"Raspberry Pi 3, 1280 by 720",94,16.1); both(-.64,"Intel HD 520, 1920 by 1080",9,5.4)
"Intel GMA 950, 1280 by 720" rjust at (-.08,-1.01); bar(-.96,20.1,)
.ps 10
```

The first two software figures are of an older decoder, *h264bsd*, without the
copy. At 25 frames a second, 1280 by 720 plays with no late frame on the first
and the last machine, and one of 250 on the Pi. At 1920 by 1080 it is one of
270 there.

The decoder in *videofs* was written for the purpose. In C alone it takes 35 ms for a frame
of 1280 by 720 on the 945GM laptop, and with vector instructions, in assembly, 20.

## Who uses it

*Video* plays MP4 files with H.264 and AAC sound. For each frame, in short:

```
viddecode(&a, p, k);	/* next frame to the decoder */
yuvdraw(screen, where, plane[0], plane[1], plane[2], sr, flags);
flushimage(display, 0);
waitvblank(display, &b);
flushimage(display, 1);
vidshow(&a, a.show[i], plane);	/* next picture to the planes */
```

The next frame goes to the decoder before this one is drawn, so the two work
at once. In the other order the 945GM laptop would reach 18 frames a second,
and not 24.

The *WebKit* browser plays films in its pages by the same call and files, with
`yuvdraw` among the layers of a page. *Camv* shows a camera. The driver for
USB cameras turns what they send into planes, 30 a second at 1280 by 720.
Nothing in the draw device knows that it is a camera.

## What was learned

- **A stand-in finds most mistakes, and not the last.** Intel's own driver was
  run on Linux against a false graphics device that wrote down its commands,
  and ours were compared to them for 62 clips. The first clip on the real
  engine was right at once. In the next size, five frames of 250 had wrong
  blocks: the engine keeps data in groups of four rows of blocks, 720 lines
  make 45 rows, and it wrote past the end of a buffer.
- **Firmware has habits.** The Pi's held back the last frames for good. The
  driver now edits the film's headers on their way, to say that no frame is
  out of order.
- **Compare bits.** H.264 defines each pixel, so a decoder is right or wrong.
  *Videofs* agrees with *ffmpeg* on 78 of 81 clips. The others lack frames,
  change size, or have too many slices.

## What is left out

An image type made of planes would be more general, but every part of
*memdraw* that reads an image would have to learn it.


Displays can mix a film into the picture on its way to the monitor, for no
work at all. The call allows it, but the server would have to move such a film
with its window. VP9 and AV1 have no hardware in these machines, and *videofs*
does not know them yet. Films with ten bits to a color, and interlaced ones,
are refused.

Over a network the planes are large: 1280 by 720 at 30 frames a second takes
330 megabits a second. It is better to run the player at the near end.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.

## Further reading

*Draw*(2) has `yuvdraw`, *graphics*(2) `waitvblank`, and *draw*(3) the files
and their messages; `/sys/include/avc.h` has the parameters of a frame.
*Nusb*(4) and *camv*(1) are about cameras. *Video*, *videofs*, the tests and
the study are in the *draw3d* repository. *Triangles in the Draw Device* is
about `G`.
