---
title: WebKit on Plan 9
author: Yaroslav Kolomiiets
date: December 2026
abstract: WebKit, the engine of Safari and other browsers, runs on 9front, on amd64 and arm64. Its pages are painted by the processor and put together by the draw device, films go through the system's own decoders, and https through libsec. This paper describes the choice of WebKit, how the port uses the system, and what was added to the system for it. Most of the code, and the first draft of this text, were written with Claude, an AI model.
---

## Introduction

Plan 9 has had browsers of its own for a long time. *Mothra* and *abaco*
are small and quick, and good for reading. Neither has style sheets or
scripts, and most of the Web now needs both. Those who wanted the rest
ran a browser on another machine and looked at it from here.

WebKit now runs on 9front. A program called *wk* shows a page in a window.
It draws current sites, plays films and runs WebGL. The port is young, and
its faults are listed at the end.

![Two sites over https, drawn by wk on 9front](fig1.png)

*Two sites over https, drawn by wk on 9front.*

## Choosing an engine

A modern browser can be had by extending a small one or by porting a
large one.

**Extending** *mothra* means writing an HTML5 parser, a document tree,
style sheets, layout and a script engine with all its bindings. That is a
new engine: an estimated two to four years of work for one person
without AI, to show the pages of ten years ago. NetSurf, which has been ported, starts
further along but stops at much the same place.

**Porting** a large one takes a compiler for its language. Plan 9 has
none for Rust, which leaves one engine:

- Firefox, Chromium and Servo need Rust.
- Ladybird was C++ until February 2026. By December its libraries had as
  many files in Rust as in C++.
- WebKit needs only C++, and its JavaScript engine can do without a
  compiler of its own.

C++ is no longer an obstacle. *Clang* runs on 9front, compiles itself, and
writes objects that *6l* links with those of *6c*.

### Which WebKit

WebKit is a family of ports. Those for Linux are built on GLib, and
porting GLib would be as much work as the browser. The one for the
PlayStation does without. It has a plain run loop, takes *curl* for the
network, and offers an interface in C. The Plan 9 port follows its
pattern:

- **No GLib.** Nothing in the port needs it.
- **No OpenSSL.** *Curl* speaks TLS through *libsec*, so that work on TLS
  serves every program of the system.
- **Skia paints, on the processor.** It is WebKit's current painter and
  comes with its sources.
- **The draw device composites.** WebKit has a place for this, made for
  OpenGL; the port fills it with *draw*(3).

The sources are those of a stable release, now 2.54.6. A program made of
*git*'s own code fetches the parts that are needed, on Plan 9, and a
script puts a newer release in place of an older one. What the port adds
is kept in directories called `plan9`, beside those of the other ports:
about 120 files and 22,000 lines, a third of them for WebGL.

## Putting it together

WebKit is compiled on Linux, by the same *clang*. The linker and the
system's own libraries are Plan 9's (on arm64, *7l* and *7c*):

```mermaid
flowchart LR
    W[WebKit, C++] --> C((clang))
    X[C++ library] --> C
    S[libc, libdraw, libsec] --> K((6c))
    C --> L((6l))
    K --> L
    L --> B[wk]
```

Two compilers have to agree on more than the shape of a file. *Clang*
follows *6c* in how functions are called. It lays out a structure as
*6c* does if the structure comes from a header with `#pragma lib`, for
that is what marks the system's own; all others keep the usual layout,
which libraries from outside rely on.

Under the C++ library is a layer called *cxx9*, some 15,000 lines of
Plan 9 C, which has what POSIX programs expect and *libc* lacks. OpenTTD
and other ports use it as well. For WebKit it makes:

- **threads** from processes that share memory;
- **socket pairs** from pipes, keeping the bounds of each message;
- **the passing of file descriptors** by posting them in `/srv`;
- **shared memory** from one global segment, `#g`, that every process of
  the browser attaches at the same address.

## Three processes

WebKit keeps a page apart from the program that shows it, and the network
apart from both. The three are ordinary Plan 9 processes that send each
other messages:

```mermaid
flowchart TD
    U[wk] <--> P[WebProcess]
    P <--> N[NetworkProcess]
    U --> I["/dev/mouse, cons, snarf"]
    P --> D["/dev/draw, /dev/audio"]
    N --> T["/net, libsec"]
```

*Wk* has the window, the mouse and the keys. The web process lays out the
page and runs its scripts, and draws into the window itself: it has the
same name space, so it opens the draw device and finds the window by its
name. No picture has to be sent back. The network process fetches, keeps
the cache, and has the cookies.

*Wk* behaves like other Plan 9 programs. Scroll bars are on the
left. Button 1 selects, button 2 has Back, Forward, Reload, Snarf and
Paste, and button 3 the pages seen, as in *page*(1). The keys are
*page*'s too. Two fingers scroll by the pixel. Under *riva* the page
is told whether the theme is dark, and the scroll bars take its colors.
Fonts are the files in `/lib/font/ttf`, chosen by the code that *fontsrv*
uses, so there is nothing to configure.

## Scripts

JavaScriptCore has an interpreter and a compiler, the JIT. The JIT needs
memory that can be both written and run. On 9front a page of data runs
once `segflush` has been called on it, and can still be written, so the
kernel did not have to change.

Its code calls C++ by the convention of Unix, which isn't that of *6c*.
Windows has the same trouble, so WebKit already marks each function that
crosses over. *Clang* reads the mark. With the JIT a small recursive
test runs about 3.5 times faster than without. WebAssembly runs in its
interpreter.

The garbage collector has to stop the other threads and look at their
registers. On Unix it sends a signal and the thread stops itself. Here it
writes `stop` to `/proc/n/ctl` and reads `/proc/n/regs`. A thread asleep in
a semaphore does not stop that way, since it doesn't leave the kernel, so
it writes down its registers before it goes to sleep.

## Drawing

A page is painted once and moved many times. Skia paints its layers into
tiles, and a compositor draws the tiles into the window as triangles with
textures, through the message `G` of the draw device: on the graphics chip
where there is a driver for it, else by *libmemdraw*. Films and WebGL
arrive at the same place:

```mermaid
flowchart LR
    L[layers] --> S((Skia)) --> T[tiles] --> C((compositor))
    F[film] --> H((decoder)) --> Y[Y, U, V] --> C
    G[WebGL] --> A((ANGLE)) --> M[canvas] --> C
    C --> W[window]
```

**Scrolling** should not redraw what is already on the screen. A page
without layers skips the compositor: *wk* moves the pixels with one draw,
and only the strip uncovered is painted. A page with layers copies its
last frame likewise, and draws what the move uncovered or left behind.
Under a fixed heading, a step of 120 pixels draws 27% of the window.

**Films.** WebKit's players are built on large media libraries, so there
is a small one here. It reads MP4, or the pieces that a streaming site's
script hands over. H.264 goes to the graphics chip's decoder, or to
*videofs*, one in software. Either leaves three images, and `yuvdraw`
converts and scales them in one step. The sound's clock leads, and
pictures wait for it. A film of 60 pictures a second loses 3 in 958 on a
laptop with Intel's graphics of 2011.

**WebGL** lets a page bring programs of its own for the graphics chip.
WebKit checks and translates them with ANGLE, which has a back end for
the draw device here. It writes the language of *dc*(8), and `aux/dc` and
`aux/da` make the form that the kernel takes and can check fully, as it
has no jumps. A page draws its next frame when the last one is done, so a
slow machine shows fewer frames and nothing piles up.

![Layers turned and see-through, a WebGL scene, and a film](fig2.png)

*Layers turned and see-through, a WebGL scene, and a film, all in wk.*

## The network

*Curl* hands the connection to `tlsClient`, in a process of its own, so
that the handshake holds nothing else up. Certificates are checked as
*webfs* does it, against the authorities in `/sys/lib/tls/ca.pem`. Eight
servers with one fault each in theirs were all refused. Without the file
every https page fails, by intention.

## Changes to the system

These changes are in the system for any program. Some were made for the
browser, others at the same time for something else.

**Made or extended:**

- *Libsec* and *webfs* check a certificate up to an authority. Before,
  *webfs* accepted any.
- The draw device takes programs with a part for each pixel, and the
  drivers for Intel, Radeon and the Raspberry Pi 3 run them. On Intel
  and Radeon the part for each vertex runs on the chip too: an aquarium
  in WebGL went from 5 frames a second to about 30 on a Radeon HD 7950.
- There are stencils, images of half floats, and depth buffers that a
  program can read, for shadows.
- `/dev/draw/n/vblank` says when the monitor has shown a frame. Before the
  browser waited for it, an animated page kept a whole processor busy.
- Kernels for arm64 have the segment device.

**Mended:**

- `segfree` could free pages beyond its range, which then read as zero.
- `fmod` and `hypot` never returned if given a NaN. A server's
  `Expires: -1` was enough to hang the browser.
- `ldexp` was wrong for NaN and infinity, and very slow for tiny results.
- `tsemacquire` counted ticks, so that a wait of 5 ms took 8 to 16.
- *6c* took a NaN to be equal to everything.

## Where it stands

*Wk* has run on five machines, from a laptop with Intel's 945GM to a
Raspberry Pi 3. A page such as nodejs.org takes about 240 MB on amd64, and
20 to 35 seconds to appear on the Pi. Of a sample of 554 of
JavaScriptCore's own tests, 539 pass on arm64.

Most of the work went into small differences between the systems: the size
of a structure, a descriptor closed twice, a wait that never ended. The
JIT and TLS took less than expected.

**Not there, or not right:**

- A page without layers does not scroll while its script is busy. One
  with layers does, in a thread of its own.
- VP9, AV1, Opus and MP3 are missing, and so are WebM, HLS and
  protected films.
- TLS is 1.2, HTTP is 1.1, and of Web Crypto there are only the digests.
- WebGL 2 has gaps, among them 3D textures and several targets at once.
- In composited layers rounded clips are cut square, and blurs and
  shadows are left out.
- WebKit's own tree doesn't have the port: each release means a merge.

*Wk* is not part of the system yet; *dist*(1)'s list of programs has an
entry for it, with nothing to fetch so far. The port's `doc/study.md`
compares the engines, and its `plan9/log.md` records what was tried.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.

*WebKit* is the work of its own authors. Only the port is described here.
