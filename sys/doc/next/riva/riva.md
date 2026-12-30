---
title: Riva, a Window System for Plan 9
author: Yaroslav Kolomiiets
date: December 2026
abstract: Riva is rio with a new face. It keeps rio's windows, menus and files, and adds colour themes, a status bar, several desktops, an overview of all windows, and rounded corners and shadows that the kernel draws. This paper tells what it does, how it is built, and what changed on the way. Most of the code, and the first draft of this text, were written with Claude, an AI model.
---

## Introduction

*Rio* has served Plan 9 for a quarter of a century with few changes. It is
small, it stays out of the way, and its idea that a window is a set of files
has aged well. Its looks have aged less well. The colours are fixed in each
program, so there is no dark theme. All windows share one desktop, and even
the time needs a window.

*Riva* changes that and keeps the rest, by these rules:

- What works in *rio* works in *riva*: the same mouse buttons, the same menus,
  the same files under `/dev` and `/dev/wsys`.
- A program needs no change to run, and a small one at most to look right.
- Everything can be done with the mouse alone. Keys are a shortcut.
- Colours have meanings, and the accent always means *current*.
- Motion is short and rare, and is left out where the hardware is slow.

![A desktop in the dark theme. The window with the yellow marks at its bottom
corners is the current one.](fig1.png)

The first picture shows the result. The window with the yellow marks at its
bottom corners is the current one. Work started from *rio*'s source in the
middle of December 2026. Two weeks later, with Claude writing most of it,
*riva* was about 19,000 lines of C to *rio*'s 6,400. It is started like *rio*, usually from the user's profile:

```
riva -i riostart
```

## What is on the screen

**Windows** have a border four pixels wide: a dark line, a band that shades
from top to bottom, and a dark line. The corners are round and each window
drops a soft shadow, a heavier one for the current window. Text in the other
windows is dimmed. The current window has a mark that needs no room of its
own: a short line, yellow or in the light theme orange, that follows each
bottom corner inside the border. Such marks are easy to miss when the current
window has just changed, so the whole border lights up first, stays lit for
0.6 seconds, and then drains down into the marks:

![A window becomes current: its border is lit, drains, and leaves two
marks.](fig3.png)

**The status bar** runs along the top. From the left it has the mark for the
overview, a miniature of each desktop, a `+` that adds one, the launcher and
the label of the current window, which can be edited in place. From the right
it has the theme switch, the time, the power button, the battery, the wifi
mark, the keyboard layout and a few load graphs, the same as those of *stats*.
An item without its hardware is not shown. Over a fullscreen window the bar is
away, and comes down when the mouse is pushed against the top edge.

**Desktops** are sets of windows. There are two at the start and at most
eight. Going to another one hides one set and shows the other, which is all
that *rio*'s `Hide` ever did. A window made fullscreen gets a desktop of its
own, next to the one it left. With several monitors, each has its own bar and
its own desktops.

**The overview** shows all windows of the desktop at once, made small, with
the desktops in a row above them. A click picks a window. A window dragged to
a desktop in the row moves there. Below are the same desktop in the light
theme and its overview in the dark one.

![Left, the same desktop in the light theme. Right, its overview.](fig2.png)

## Menus and mouse

The button 3 menu is *rio*'s with one more item, `Overview`. The mouse still
sweeps out new windows, but a sweep can now be a click. The click then takes
the size of what it lands on: another window gives its own size, the bare
backdrop the largest free space around the click, and the `+` on the bar the
whole screen. The cursor shows which it will be before the button is let go.

Button 1 on the backdrop opens the same menu, for the sake of touchpads and
touch screens. `Exit` now asks first: the cursor changes, and only another
click of button 3 leaves *riva*.

The keys work from any window and go with the Super key: the arrows change
desktops and open the overview, `F` makes the window fullscreen and back, and
`Tab` steps through the windows. While Super is held only a frame moves from
window to window, and the framed one becomes current when it is let go.

## Files

*Riva* serves the files of *rio*, and programs find in them what they expect.
What is new for a window is a few more messages in its `wctl` file, in the
manner of the old ones:

```
echo fullscreen >/dev/wctl
echo nofullscreen >/dev/wctl
echo desktop 2 >/dev/wctl
window -desktop 2 stats
```

The third line moves the window to desktop 2, and the last starts a program
there.

```mermaid
flowchart LR
	P[programs] -->|cons, mouse, wctl| R[riva]
		U[mouse, keyboard] --> R

	R -->|windows, K, k, J| D[devdraw]
	P -->|drawing| D
	D --> V[screen]
```

As in *rio*, a program draws into its window directly. The window system is
not in the path of the pixels; it only says where the window is and how it is
to be shown.

## Themes

A colour in *riva* is a role, not a number: the back of a window, its text,
dimmed text, the selection, the border, the focus, and so on, 25 in all. A
theme gives each role a value. The question was how other programs should
learn them.

A header file for each theme, chosen when the system is built, would be
simple, but then a theme could not be changed at the push of a button.
Switching needs no new message. *Devdraw* can already give an image a public
name, which is how a program finds its window. *Riva* makes one image of a
single pixel for each role and names it `theme.back`, `theme.text` and so on.
*Libdraw* looks these names up when a program opens its window, and falls back
to the light theme when they are missing. A program that wants the colour of
text then writes `display->theme[DText]` and runs unchanged under *rio*.

Changing the theme is the best part of this. *Riva* repaints its pixels and
tells each window that it was resized. Every program knows how to redraw after
a resize, so a program that takes its colours from the roles changes its theme
with no code for it.

```mermaid
sequenceDiagram
	participant S as user
	participant R as riva
	participant D as devdraw
	participant P as program
	S->>R: click
	R->>D: hold, repaint roles
	R->>P: resized
	P->>D: copy colours, redraw
	R->>D: let go
```

The screen is held meanwhile, so that the old theme is replaced by the new one
in one step instead of window by window. The libraries for text frames, menus
and panels take their colours from the roles, and *acme*, *sam*, *stats*,
*mothra*, *abaco* and others follow through them.

## Corners and shadows

*Rio*'s windows are rectangles and the draw device is very good at rectangles.
Round corners and shadows need to know what lies under a window, and only
*devdraw* knows it. So *devdraw* does the drawing, but it was not taught what
a corner or a shadow is. *Riva* makes the pictures once, a disc for the
corners, blurred shadows and the corners of the border, and hands them over.
Three messages were added:

- `K` gives a screen its corner mask and its shadows.
- `k` says what a window is: plain, with a shadow, with the heavier one, a
  bar, or fullscreen.
- `J` puts the screen on hold, or composes it into an image, for the overview.

```pic
boxht = 0.24; boxwid = 2.2
C: box dashed "cover, never drawn"
B: box "status bar" with .n at C.s - (0,0.05)
W: box "current window" with .n at B.s - (0,0.05)
O: box "other windows" with .n at W.s - (0,0.05)
D: box "backdrop" with .n at O.s - (0,0.05)
"front " rjust at C.w
"back " rjust at D.w
line invis from C.e to C.e + (1.5,0)
" sends all drawing to memory" ljust at C.e
" a shadow below it" ljust at B.e
" corners, heavy shadow" ljust at W.e
" corners, light shadow" ljust at O.e
arrow from D.w - (0.6,0) to C.w - (0.6,0)
```

The windows of a screen are layers, and a layer that is covered already keeps
its contents in memory. A last layer is therefore kept in front of all others
and never drawn. Everything below it counts as covered, so all drawing goes to
memory without a change in the code for layers. When a program flushes,
*devdraw* takes the rectangle that has changed and goes through the layers
from back to front: shadow, contents through the mask, corners of the border.
The result goes to the screen once, so nothing flickers.

The first version was correct and slow. GLQuake in a window on a Sandy Bridge
laptop fell below 7 frames a second, because each frame was blended in video
memory, which is slow to read. Two changes repaired it. The inside of a window
is opaque and is now copied, not blended, and the rest is composed in ordinary
memory. The game then ran at 180 frames a second, against some 135 under
*rio*.

An old *devdraw* refuses `K`. *Riva* then goes on with square windows and no
shadows. Over a slow *drawterm* link an outline follows the mouse in place of
the window.

## Starting and stopping

The kernel can draw a boot screen: a logo in the middle and room for messages
below it. *Riva*'s first frame is the same picture, drawn from the same
outlines, so nothing flashes when it takes over. The logo then fades to the
colour of a watermark and glides to the bottom right corner, and the first
windows open. At `fshalt` it all runs backwards. A panic shows the full
console.

![From the kernel's boot screen to the desktop.](fig4.png)

## What changed on the way

*Riva* was drawn as pictures before there was code. Some of what was drawn is
not in the program:

- Sweeping a new window with button 1 on the backdrop. Button 1 there opens
  the menu.
- A separate terminal program. To behave like a *rio* window it would have to
  serve the same files, and so repeat much of the window system.
- Theme files. The two themes are a table in the program.
- Wallpaper.
- A special message for live resizing. The ordinary one, sent at most twenty
  times a second, does as well, and a program that cannot keep up may ask for
  an outline.
- A `K` message with radii and colours in it. Handing over finished pictures
  left *devdraw* with nothing to know about style.

Other things came from daily use: the volume and brightness levels, the power
button, the launcher, mirrored and extended monitors, and sizing by a click.

The most useful correction was about size. At first text was enlarged on fine
screens, but only up to a limit. Now all sizes are given for 112 dots to the
inch and scaled by the true figure of each monitor, so text has the same
height on a laptop and on the monitor beside it, and a window dragged from one
to the other keeps its size.

## Conclusion

Most of *riva* is made of parts that were there: named images carry the
themes, hidden windows make the desktops, a resize changes the colours, and
covered layers hold what is composed. The kernel learned three messages. *Rio*
is still in the system, and a program that runs under one runs under the
other.

*Riva*(1) describes the use of the program in full, *draw*(3) the messages,
and *rio*(4) the files.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.

*Riva* began as *rio*, and the parts of *rio* in it are the work of its
authors.
