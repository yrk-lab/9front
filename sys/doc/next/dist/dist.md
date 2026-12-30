---
title: Programs from Outside the System
author: Yaroslav Kolomiiets
date: December 2026
abstract: The dist commands install, build, update and remove programs that are not part of the system. There are no packages. A program is a set of files with a short description, the files live in a tree of their own bound behind the system's, and a window shows what there is to have. This paper describes how it works and why it is so. Most of the code, and the first draft of this text, were written with Claude, an AI model.
---

## Introduction

Plan 9 comes as one source tree, and what is in it is easy to have: update the
tree, run `mk install`. What is not in it has always been harder. A game, a
remote desktop client or a compiler from elsewhere is fetched by hand, built
by hand and copied into `/bin`, where nothing remembers which files came with
it. The next version is copied over it. Removing it is a matter of memory.

*Dist* is a small set of commands for such programs:

```
dist/pull openttd
dist/build rd
dist/ls
dist/rm openttd
```

A window, `dist/pick`, does the same with the mouse. It has a wall of programs,
and below it the details of the current one:

![The window dist/pick. The wall of programs is above, the details of the
current one below.](fig1.png)

## Why there are no packages

There were attempts before this one. Bell Labs had contributed directories on
its file server, and scripts that installed from them. 9front had a `pkg`
command from 2011 to 2015, which unpacked archives over `/` and was taken out
again. Others have done the same since, or kept the system clean but were
never finished. Two troubles kept coming back. The files of a program were
mixed with those of the system, and dependencies had to be looked after by
somebody.

Nearly all that a package manager keeps for itself is in the system already:

- instead of an archive format, any tree that can be mounted;
- instead of a list of contents, a proto file, *proto*(2);
- instead of records of what is installed, the text database of *replica*(8);
- for old versions, the dump;
- for shared libraries, static linking.

So *dist* has no packages. A program is a set of files, and the work is to
name them, copy them, compare them and remove them. Whatever it comes as is
made a file tree first, and the rest is the same for all:

```pic
boxht = 0.3; boxwid = 0.88; linewid = 0.25
T: box "file tree"
A: box "tar file," "git commit" with .e at T.w - (0.85,0.24)
S: box "source" with .e at T.w - (0.85,-0.24)
arrow from A.e to T.w - (0,0.06)
arrow from S.e to T.w + (0,0.06)
"mount" at (A.e.x+T.w.x)/2, A.y - 0.04
"mk install" at (A.e.x+T.w.x)/2, S.y + 0.04
arrow from T.e right 0.25
P: box "compare," "copy"
arrow right 0.25
N: box "/n/soft"
arrow right 0.6 "bind" above "behind" below
R: box "/" wid 0.3
D: box "/dist/replica" with .n at P.s - (0,0.22)
line <-> from P.s to D.n
```

## Where the files go

Installed programs live in `/n/soft`, a tree laid out like `/`. The name space
file binds its parts behind the directories of the system: `/n/soft/amd64/bin`
behind `/bin`, `/n/soft/sys/man/1` behind `/sys/man/1`, and so on.

```pic
boxht = 0.26; boxwid = 1.5; linewid = 0.45
A: box "/amd64/bin"
B: box "/rc/bin" with .n at A.s
C: box "/n/soft/amd64/bin" dashed with .n at B.s
D: box "/n/soft/rc/bin" dashed with .n at C.s
"the system " rjust at A.sw
"what was added " rjust at C.sw
arrow from (A.e.x + 2.0, A.n.y) to (A.e.x + 2.0, D.s.y)
" looked in first" ljust at (A.e.x + 2.0, A.n.y - 0.08)
" looked in last" ljust at (A.e.x + 2.0, D.s.y + 0.08)
E: box "/bin" wid 0.8 at (A.e.x + 1.2, B.s.y)
line from A.ne to E.nw
line from D.se to E.sw
```

Several things follow from this. A program from outside can't take the place of
`ls`, since the system's is found first. The system stays what its repository
says it is. Windows that are open see a new program at once. And the tree can
be anywhere: by default it is a directory of `/n/other`, the file system
without a dump, for programs can be fetched again. The records are what is
worth keeping. They are small and stay in `/dist/replica`, on the main file
system.

A tree for each program would be neater still, but would need a bind for each.
On an emulated machine 300 searches for a missing command took 1.4 seconds with
no extra binds and 15 with 200. One shared tree needs two.

Binding a tree behind the system has its traps. New files can't be made in
such a directory unless it is first bound to itself with `bind -c`. And
writing a new `/sys/man/1/foo` writes into the tree if the tree has a `foo`.
So `sysupdate` works in a mount of its own of the root file system. Nothing is
bound there, and what it writes is the system's.

## Descriptions

What there is to have is in `/dist/replica/index`, a directory for each
program. Two files matter. `Source` says where the program comes from:

```
git https://github.com/yrk-lab/rd c3ce1b34bdb4...
build .
release 2026.12.23
licence GPL-2.0+
title Remote Desktop
about client for Windows machines
```

The address is followed by the hash of a commit or, for a tar file, its
SHA-256, so it does not matter from whom the bytes came. `Proto` names the
files and where they go. If the source is laid out like `/`, it is a single
`+`. If not, the proto moves them. This is the one for OpenTTD:

```
amd64	d775 sys sys /openttd
	bin	d775 sys sys /openttd
		openttd	775 sys sys /openttd/6.openttd
sys	d775 sys sys /openttd
	lib	d775 sys sys /openttd
		openttd	d775 sys sys /openttd
			skip=^6\.openttd$
			+ - - - /openttd
```

Eight lines place some 260 files and directories. Beside these may be a face,
up to four pictures and a longer text, which only the window uses.

A description is data. Pulling a program runs nothing, neither from its
description nor from its files. It may put files only in the places on a fixed
list: commands and manual pages, and elsewhere a directory with its own name.
A name that ends in `.local` is refused everywhere, because the system runs
such files at start and at login.

Dependencies come in three kinds, and *dist* resolves none of them by itself:

- Libraries. Programs are linked statically, and those that are built bring
  their own along. A repair in a library reaches them when they are built again.
- What a program needs to run. GLQuake needs a kernel that draws in 3D, and
  the data of the game. The description says so in words; nothing checks it.
- What it needs to be built, such as Clang. The description names it in a
  `needs` line, and a build doesn't start before it is installed. Programs
  that need such a compiler had better come ready made.

## Pulling

`Dist/pull` compares three things: the new release, the record of what was
installed, and what is there now. *Replica*'s `updatedb` does the comparing,
by time and length. The rest is a few rules:

- What the release changed or dropped is replaced or removed.
- If it was edited here, it is kept instead, and named once.
- A new file is copied.
- If its name belongs to somebody else, nothing at all is copied.

This is an update after one file was edited and another removed:

```
% dist/ls openttd
openttd	newer	15.3 15.3	transport business game
% dist/pull openttd
! sys/lib/openttd/lang/latin.lng: removed here, left out
! sys/lib/openttd/README.Plan9: edited here, kept
% dist/pull -s sys/lib/openttd/README.Plan9 openttd
```

Both releases are 15.3, since only the port had changed. The last line takes
the release's copy after all.

A command that may be running is not overwritten but renamed to `_openttd`,
and goes away with the next pull. The record is written last. If a pull is cut
short, the program is listed as `unfinished`, and pulling again completes it.
If the whole tree is lost, its programs are `missing`, and the records are
enough to pull them again.

*Replica* has a second half, which replays a log of changes for a client that
can't see the server's files. *Dist* does without it, since both trees are at
hand and comparing them is enough. It would also refuse to go back to an older
release, and leave empty directories behind.

## Building

`Dist/build` fetches the source, runs `mk install` and installs what that
wrote. The mkfile is an ordinary one, and also a stranger's program, so it
runs in a name space made for it. The system is there, and so are the programs
that *dist* installed, but read-only. The
home directory, other processes, the network and the keys are not there at
all. The directories for programs are empty ones laid over the system's, and
what lands in them is the tree to compare and copy.

A mkfile can't replace `ls`, read keys, reach the network through *webfs* or
stop another process. One that tries eleven such things is stopped every time.
This guards the build only: once
installed, a program has the rights of whoever runs it.

`Pull` never starts a build. For a program that comes as source it says so and
names the command, since a build may take a while.

## The window

`Dist/pick` reads the descriptions itself and leaves all else to the commands,
so the window and the shell can't disagree. It is a launcher too: a double
click or Enter runs a program that is there. In *riva*, Super-Space opens it.

![Left, a search. Right, the menu of an installed program.](fig2.png)

Typing narrows the wall to what has all the words in its name or description,
as with *game* at the left. Button 3 offers what can be done with the program
under it, and leaves out the rest. An installed one can be run or removed; one
that is not there has `pull` or `build` in their place. `Website` and `bugs`
plumb the addresses in the description. All text in the details can be
selected, plumbed or searched for.

A face may come in two versions, for dark and light themes. A program without
one gets a letter on a colour made from its name. A picture can also be a film,
as the last small one in the first figure is, and plays in place of the large
one.

## Details

Some things are easy to get wrong:

- Whether one may write to a directory can't be asked with *access*(2): the
  disk file systems always say no. The window offers `pull` and
  leaves the answer to the command.
- A new file gets no more permissions than its directory has. A build therefore
  runs in a directory that others may read, or nobody but its owner could run
  the program.
- A program keeps its place on the wall when it is installed or removed, so
  nothing moves under the mouse.
- The official release of Go for Plan 9 is installed as it is. It needs only a
  proto and a script of a few lines that says where the rest of it is.

## What is left out

The index has nine programs now. One of thousands needs more of the window, as
in this drawing with made-up programs: groups, a seal for signed releases, and
what a program needs that this system doesn't have.

![A drawing of the window for a large index.](fig3.png)

Also missing are

- merging one's edits with a new release, with *merge3*;
- going back a release, and trying a program without installing it;
- programs installed by one user in the home directory;
- an index of its own, signed, on several servers. Today it is part of the
  system's source and arrives with it.

## Conclusion

*Dist* is small, some 650 lines of *rc* and *awk* and 3,000 of C for the window,
because the system was ready for it. Mounting makes all
sources alike, a proto says which files are meant, *replica* sees what has
changed, and a bind puts the result where programs are looked for. The rest
is care: where files may go, what is kept, and when to stop.
*Dist*(1) describes the commands and the descriptions in full.

## How it was made

The author set the goals, made the design decisions, tried the results on real
machines, and read much of the code of the critical parts, such as the drivers
and the file system, rigorously. *Claude*, an AI model made by Anthropic,
wrote most of the code and the first draft of this paper under that direction.
The commits it had a part in are marked in the log.
