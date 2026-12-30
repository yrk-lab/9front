---
title: The Road to a Native Compiler
author: Yaroslav Kolomiiets
date: December 2026
abstract: Plan 9's compilers take C and nothing else. In a month, with an AI model writing most of the code, C++ came to 9front four times, by way of C with llvm-cbe, by way of C again with EDG's front end, as whole programs with clang and elf2aout, and as object files that clang writes for 6l. The first needs a Linux machine. The others build themselves on 9front. This paper tells the road in order, with four games as the tests, and what it is like to work with a compiler that was built where it runs. Claude, the model, also wrote the first draft of this text.
---

## Four games and four steps

![OpenTTD, Colobot, Warzone 2100 and GLQuake](fig1.png)

*OpenTTD and Colobot (above), Warzone 2100 and GLQuake (below), on 9front.*

A compiler is easy to believe in while it compiles small tests. A game is
large, wants a window, sound, files, threads and the network at once, and
anyone can see when it is wrong. OpenTTD and Colobot are C++. Warzone 2100
and GLQuake are C, and test a compiler that says it can replace *6c*.

```
25 November  OpenTTD goes through clang and llvm-cbe
27 November  OpenTTD plays in a window on 9front
 9 December  EDG's front end writes C for 6c
10 December  EDG translates itself on 9front
12 December  clang and elf2aout make a.outs
17 December  clang builds itself on 9front
23 December  clang writes .6 files, and Colobot runs
24 December  clang builds from a checkout with mk alone
```

## First: C from llvm-cbe

Clang has a good optimizer and no idea of Plan 9. But LLVM's intermediate
code can be printed as C, and C is what *6c* takes:

```mermaid
flowchart LR
    a[OpenTTD] --> b((clang)) --> c((llvm-cbe)) --> d((6c)) --> e((6l))
```

**OpenTTD** was the test, and a strict one. It computes the same world on
every machine, or players on a network would drift apart. So two saved games
are played for 100,000 ticks and saved again, and the files have to equal
those of the ordinary Linux build, byte for byte. A day after the first
import they did, on 9front.

This road is still the one OpenTTD is released by. Its C is optimized before
*6c* sees it, and it can be given away: a bundle of it builds on 9front with
nothing but the system's tools. But C is all that arrives there. Clang and
*llvm-cbe* stay on Linux, and a change of one line of C++ has to be made on
another machine.

## Second: C from EDG

Plan 9 had C++ once. The second edition's *cfront* translated it to C, and
EDG's front end does the same for the C++ of today. Its source has been open
since September 2026. The program, *cpfe*, is itself C++ of a modest kind,
so it can take the road that it makes:

```mermaid
flowchart LR
    s[EDG] --> a((cpfe)) --> c((6c)) --> b((cpfe 1)) --> d((6c)) --> e((cpfe 2))
```

On Linux its 75 files became 2.8 million lines of C, and *6c* made *cpfe 1* of
them, the first generation. That one translated the same 75 files on 9front,
and the C was the same but for a time stamp. What *6c* makes of this C is the
second generation, *cpfe 2*: a C++ compiler made on 9front from its C++. All
this took a day from the first program that EDG translated. The same was then
done on a 386 and on a Raspberry Pi 3 with 1 GB of memory, where *5c* needs
nine minutes and the translation fourteen.

EDG works out every size and offset itself, so it has to know what *6c* will
do. The first **Colobot** showed what happens otherwise. It drew a black
screen: its mathematics library, *glm*, keeps each component of a vector in a
union, *6c* rounds a union up to 8 bytes, and four floats took 32 bytes in
place of 16. A patch to *glm* cured it.

### Living with the second generation

*Cpfe 2* was then the only C++ compiler on a laptop with two processors, and
everything was built there again.

- EDG, from its C++ to the installed program, took six minutes. Colobot took
  half an hour, and the 175 tests of its script language passed. Warzone,
  being C, took 18 seconds.
- OpenTTD's 654 files took 100 minutes, some of them spent waiting for the
  processor to cool, and the machine was restarted four times on the way. *Mk*
  went on where it had stopped, once a file's C was written only when whole.
- The compiler was not what failed. The scripts around it were: they were
  Python, and became a mkfile. OpenTTD crashed in its font code, because
  FreeType's headers had been read with a *long* of 64 bits. *6c*'s has 32.
- *Cpfe* names a file's private symbols after the time of the file. Sources
  copied without their times gave C that differed in every such name, and the
  comparison was worth nothing until *tar* kept them.

The game it made plays as *llvm-cbe*'s does. What remained was speed. *6c*
doesn't put small functions in line, C++ is made of them, and EDG does only a
little about it.

## Third: clang and elf2aout

Could clang come by way of C too? It would be one to three gigabytes of C,
and slow for ever after. So clang was taught to make Plan 9 programs itself,
by the shortest way: it writes ELF files as usual, *ld.lld* links them, and
*elf2aout*, 350 lines of C, writes the *a.out*. The C library is APE, compiled
by clang. Nothing of *6c*'s is in such a program, so nothing has to agree with
it. Then clang was put on the road:

```mermaid
flowchart LR
    s[LLVM] --> a((clang)) --> b((clang 1)) --> c((clang 2)) --> d((clang 3))
```

*Clang 1* is made on Linux and runs on 9front, *clang 2* is made there by the
first, and *clang 3* by the second. All three are the same, byte for byte. A
compiler that is wrong about its own system rarely manages that.

It took five days, and most faults were not in the code that clang makes. They
were in what a compiler takes for granted:

- Clang runs itself again for each file, and couldn't find itself: there is no
  */proc/self/exe*. It looks at *argv[0]* now.
- It knows a header by its inode, and APE's had 16 bits. Different headers
  looked like one, and were skipped as already included.
- *Ld.lld* deletes an old output file in a thread, and there were no threads.
- Two rules of a mkfile made the same directory at once, and one failed.

### Living with the second generation

LLVM is built by *cmake*, *ninja* and Python, and 9front has none of them. What
they write, 294 files, is checked in, and `mk all` is enough. The libraries
take 6 minutes and clang five and a half hours in a virtual machine, with three
compilers at a time. The three want 2 GB of memory. With less one of them dies,
and *mk* goes on from there.

So it isn't built often, and needn't be. Clang from Linux and clang from 9front
give the same code, and either will do to make the next one. Its worst fault as
a neighbour is that it is a stranger: *acid* sees names in such an *a.out*, but
no lines and no stack, and the program can't use the system's own libraries.

## Fourth: clang and 6l

The last step was to make clang a compiler like *6c*. A `.6` file isn't machine
code but *6l*'s own instructions, and to translate all of the processor's into
them would be a long job. It isn't needed: *6l* copies the values of `BYTE` and
`LONG` as they are. *Elf2obj* writes clang's finished code that way, and leaves
only calls, frames and addresses for *6l* to see:

```mermaid
flowchart LR
    a[x.cpp] --> clang((clang)) --> o((elf2obj)) --> l((6l))
    b[y.c] --> c((6c)) --> l
    lib[libdraw.a] --> l
    l --> out[a.out]
```

Clang passes arguments and lays out the system's structures as *6c* does, so
either may call the other, and *acid* shows lines and stacks again. In a mkfile
one line changes:

```
mk 'CC=clang --target=x86_64-unknown-plan9-kencc -c -O2' all
```

On 9front this built *grep*, *gzip*, *rc* and *mk*, and the new *mk* built
*diff* with *6c*. All 155 commands that are one file in `/sys/src/cmd` compile.
**Warzone 2100** took 34 seconds against *6c*'s 21, and its first mission has
the same picture in every pixel. **GLQuake** differed in 78 bytes of a frame:
*6c* multiplies a *float* by &pi;/180 in single precision, and clang, as the
standard says, in double.

**Colobot** came the same day. Its 283 files needed two missing `#include`
lines, and *glm* no patch. It takes ten minutes on 9front, with 12 processors.

![A mission of Colobot, twice](fig2.png)

*The same mission of Colobot, built by EDG and 6c (left) and by clang
(right).*

It has 6.5 megabytes of code, where EDG's has 8.3. In half a minute of the
mission the game's own code used one second of processor time where EDG's
used four. A small benchmark of C++'s library, run
on Linux with each compiler's code, gives the worst case:

```
clang         ===== 26 ms
llvm-cbe, 6c  =================== 97 ms
EDG, 6c       ========================================== 211 ms
```

## What a second generation is good for

A compiler that has compiled itself has passed a test that nobody had to
write. It is a large program of somebody else's, and the right answer is known
to the last byte. *Cpfe*'s own C showed that EDG had misjudged how *6c* lays
out bit fields, and *6c* refused it until that was right.

But the comparison proves only that the compiler agrees with itself. *Glm*'s
unions and FreeType's *long* passed it and stopped the games. So each new
generation had to do three things here: make its own like, pass the small
tests, and play.

In daily use the difference is where one works. With *llvm-cbe* a fault seen
on 9front was mended on Linux and carried back. With a native compiler the
source, the compiler, *mk* and *acid* are on the machine where the game runs,
and a changed file is one compilation away. The price is time and memory: *6c*
once needed 3 GB for a single file of *cpfe*, and now all of it takes less than
one. And whatever builds for hours will be interrupted. It has to go on where
it was.

## What stayed in the system

Each step had its own C library at first. Now they share *cxx9*, some 15,000
lines of C over Plan 9's *libc*. The compilers, the loader, *ar* and *libmach*
grew by about 150 lines:

- **`#pragma dupok`.** C++ defines an inline function in every file that uses
  it. *6l* could already keep one of several; now C can ask for it. Without it
  OpenTTD through EDG was a program of 335 megabytes. By way of *llvm-cbe* it
  had 50.
- **Odd numbers.** *6c* took a NaN as equal to any number, and *6l* refused a
  float constant below the smallest normal one.

The games also needed triangles, which *draw*(3) has now. That is the subject
of a paper of its own.

## Which one to use

- For C++, clang: `dist/pull clang` installs it. For C, *6c* is faster to
  compile and always there.
- To give away C++ as C, *llvm-cbe*.
- To need only the system's compilers, or for a second opinion, EDG.

*Acid* doesn't know the names of clang's variables yet, and clang itself runs
on amd64 only, though it makes programs for arm64 too. The sources and longer
studies are at `github.com/yrk-lab`, in *edg9*, *cxx9*, *ottd-p9* and the
branch *plan9* of *llvm-project*.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.

*Clang*, *llvm-cbe*, EDG's front end and the games are the work of their own
authors. What is told here is their way to Plan 9.
