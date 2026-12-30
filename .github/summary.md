## What next adds to 9front

The `next` branch is 9front plus GPU graphics, a new window system, much
wider laptop support and a set of system fixes. On 30 December 2026 it
held everything in 9front's `front`, as mirrored on GitHub (last commit
24 December), and about 980 commits of its own, without merges. More than
120,000 added lines are its own; most of the others are typeset papers and
bundled copies of FreeType and an AAC decoder. About 6,000 upstream lines
are removed or changed. See the
[full diff](https://github.com/yrk-lab/9front/compare/front...next).

Most of the branch's own code, and this text, were written with Claude, an
AI model.

Seven papers in `/sys/doc/next` describe the work: 3D drawing, video, the
WebKit port, C++, riva, dist and md. Each is there as Markdown and PDF.

### Graphics

- **3D in the draw device.** `draw(3)` gains triangles, depth and stencil
  buffers, mipmaps and small programs for vertices and pixels, which
  `aux/dc` compiles from a C-like language. Without a GPU, the processor
  draws them, with SSE on amd64.
- **GPU drivers.** Intel Gen3 (945), Sandy Bridge and Skylake, AMD Radeon
  HD 7900 (with AMD's firmware files, not in the tree), the Raspberry
  Pi 3, and virtio-gpu with virgl in QEMU. Most also speed up ordinary
  fills, copies and text.
- **Video.** One draw message converts and scales a frame. Sandy Bridge,
  Skylake and the Pi 3 decode H.264 in hardware; `videofs` does it in
  software elsewhere. `video` plays H.264 films, with AAC sound.
- **Monitors.** `aux/vga` can mirror or extend the screen, and `vgawatch`
  reacts to plugging and unplugging. Fonts and windows follow each
  monitor's dpi.

### Desktop and programs

- **riva(1)** is rio with dark and light themes, a status bar, several
  desktops, an overview, fullscreen windows and touch gestures. It serves
  rio's files, so rio programs run unchanged, and rio is still there.
- **Existing programs** such as acme, sam, mothra, abaco and stats follow
  the theme. `fontsrv` is now in the tree, with the Go fonts, JuliaMono
  and Noto Emoji.
- **New programs:** `top` and `nettop` show what uses the machine and the
  network. `proof` is largely rewritten.
- **Markdown:** `md` turns it into troff or HTML and `mdcat` into plain
  text. `page` and `lp` format it by themselves.
- **dist(1)** installs programs from outside the system into a separate
  tree: Go, Clang, OpenTTD, Colobot and a Remote Desktop client. It
  fetches them ready made or builds them, and says how large each is;
  `dist/pick`, its window, first gets what a build needs. The Clang there
  was built on 9front. GLQuake
  and Warzone 2100 are listed too, but their repositories are not public.
  WebKit and EDG C++ are marked as coming soon.

### Hardware

- **Wi-Fi:** 802.11n, 802.11ac and 5 GHz on Intel cards, as far as each
  card allows.
- **Input:** multitouch for USB touch pads and screens, the Magic
  Trackpad 2 and Synaptics laptop pads.
- **Processor clocks:** `/dev/cpuclock` shows each processor's clock and
  what holds it back, and can set it.
- **Laptops:** brightness, volume and power keys, and fixes for Ricoh SD
  card readers.
- **Cameras and TPM:** any USB video-class camera, and an nvram that only
  this machine's TPM chip can unseal (TPM 2.0 not yet tried on a real
  chip).

### Network, storage and virtual machines

- **Names and addresses:** `ndb/dns` resolves `.local` names and, with
  `-m`, announces this machine. `ipconfig -L` picks a link-local address
  when DHCP does not answer.
- **TLS:** `webfs` checks https servers against certificate authorities;
  other programs can ask `libsec` for the same check.
- **gefs:** survives torn writes, repeated crashes, failed writes and a
  full disk, as tested in virtual machines, not yet by real power cuts.
- **vmx:** runs on AMD as well as Intel and boots PC firmware. Windows 10,
  Linux and 9front run as guests.
- **Remote files and screens:** 9front can use a QEMU host's folder as its
  root over virtio-9p. `vncv` gains ZRLE compression and scaling.

### Fixes to upstream code

These faults are in `front` too, and the fixes do not depend on the new
features:

- **Kernel:** `segfree` freed pages past its range; TCP reset calls when
  more than ten waited to be accepted; the EHCI driver released transfers
  the controller might still use.
- **Compiler and libraries:** `6c` compiled comparisons with NaN wrongly;
  `fmod`, `hypot` and `ldexp` mishandled NaN and infinity; stdio's
  `snprintf` leaked memory when given no buffer.
- **Network:** `ndb/dns` ignored a forwarder's "no such record" and asked
  the root servers instead. While one interface waited for DHCP, its
  queries could leave from address 0.0.0.0.
- **Files:** `dossrv` could not read or write the last, partial track of a
  volume.

### What behaves differently

- `sysupdate` follows `next` on GitHub instead of 9front.org, and prints
  what to rebuild, with the commands for it.
- `webfs` refuses an https server without a valid certificate unless its
  thumbprint is listed.
- GPU drawing is on wherever a driver supports it;
  `echo hwaccel off >/dev/vgactl` turns it off.
