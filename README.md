# riva screenshots

Screendumps (QEMU monitor) of riva, the rio successor prototype on branch `riva`,
in a 9front VM at 1280x800 (VESA). Three windows: rc with `lc` (top left), `stats`
(top right), rc with `cat deco.c` (current, with a word selected by a double click).

| file | what |
|---|---|
| riva-dark.png | dark theme (default) |
| riva-menu.png | dark, button 3 menu held open on the desktop |
| riva-hold.png | dark, current window in hold mode (Esc) |
| riva-light.png | `riva -t light` |
| riva-light-menu.png | light, button 3 menu |
| riva-light-hold.png | light, hold mode |
| zoom-dark-corner.png | 4x: focus mark at the bottom-left corner of the current window |
| zoom-dark-scroll.png | 4x: scroll bar thumb and rule |
| zoom-dark-bar.png, zoom-light-bar.png | 4x: left end of the status bar (eye, desktop miniature, label) |

## phase 2

Desktop 1 holds the three windows above; desktop 2 holds rc with ls -l and acme on desk.c.
Each shot is a step of one run of the test script.

| file | what |
|---|---|
| riva2-desk2.png | desktop 2 after button 1 on its miniature; desktop 1 dimmed in the bar |
| riva2-eye-menu.png | button 2 on the eye: the desktop's windows, top first |
| riva2-desk1.png | back on desktop 1 by its miniature |
| riva2-super-right.png | Super-Right from desktop 1: desktop 2 |
| riva2-glance.png | At Glance (button 1 on the eye), current window framed |
| riva2-fullscreen.png | button 2 on the current window's border: fullscreen over the bar |
| riva2-solo.png | button 2 on the current miniature: only the current window left |
| riva2-label-edit.png | the bar's label being edited in place |
| riva2-light-toggle.png | after a click on the sun and moon pill: light, windows redrawn |

## phase 3

Programs follow the theme: libdraw copies riva's named theme images into each
program's display, and acme and stats take their colours from them. Windows: rc
(top left), stats (bottom left), acme on libdraw/theme.c (right). One run of the
test script, dark first.

| file | what |
|---|---|
| riva3-dark.png | dark: rc, stats and acme all dark |
| riva3-dark-stats-menu.png | libdraw's menuhit (stats, button 3) in the dark theme |
| riva3-eye-list.png | button 2 on the eye: the window list drops down under the bar |
| riva3-glance.png | At Glance with three windows, tiles at most a third of the screen |
| riva3-toggle-before.png, riva3-toggle-after.png | a click on the sun and moon pill: every program redraws in light |
| riva3-light-stats-menu.png | the same menu after the switch |
| riva3-fullscreen.png | wctl fullscreen on the rc window: it covers the bar |
| riva3-window-item.png | button 3 menu on the fullscreen window, reading Window |
| riva3-restored.png | after choosing Window: back where it was |
| riva3-light.png | riva -t light from the start: acme and stats as they always look |

## phase 3b

Rounded corners and shadows, drawn by devdraw from images riva makes once (a
corner mask, two shadows) and hands over with the new K message; riva marks each
window with k. Windows: rc (top left), stats (bottom left), acme (right), clock
(bottom right, current). Kernel: the branch's pc64 with the new devdraw. The demo
programs (stats, acme, clock) are rebuilt against the branch's libdraw and libframe.

| file | what |
|---|---|
| riva4-dark.png | dark: rc, stats, acme, clock; the clock current, with the deeper shadow |
| riva4-dark-corner.png | 4x close-up: acme's top left corner over the desk |
| riva4-dark-corner-over.png | 4x: the clock's top left corner and shadow over acme |
| riva4-eye-menu.png | button 2 on the eye: a menu like button 3's, at the mouse, last pick under it |
| riva4-b3-menu.png | the button 3 menu, for comparison (both with a shadow) |
| riva4-moved-over.png | rc moved over stats and acme (wctl move) |
| riva4-raised-under.png | stats made current: it comes over rc |
| riva4-moved-back.png | rc moved back: no leftovers anywhere |
| riva4-glance.png, riva4-after-glance.png | At Glance and after it |
| riva4-light.png | after a click on the sun and moon pill |
| riva4-light-corner.png, riva4-light-corner-over.png | the same close-ups, light |
| riva4-old-devdraw.png | the stock kernel, whose devdraw has no K: riva square, as before |

## phase 5

Kernel: the branch's pc64. Windows as in phase 3b (rc, stats, acme, clock), plus the
paint test program for the corner check and new windows made in the shots.

| file | what |
|---|---|
| riva5-paint.png | paint fills its whole window red, corners and all |
| riva5-paint-corner.png, riva5-paint-corner-br.png | 4x: the border corners stay round over the red (devdraw draws riva's corner images over them) |
| riva5-paint-other.png, riva5-paint-other-corner.png | the same with paint not current |
| riva5-light-shadows.png | light theme, the stronger shadows |
| riva5-backdrop-dark.png, riva5-backdrop-light.png | the backdrop mark: Glenda and "Plan 9" from /lib/riva/logo, in deskmark |
| riva5-supertab.png | Super held after Tab: the frame on acme, the clock still current |
| riva5-focus-lit.png | rc just made current: its whole border lit |
| riva5-focus-anim-early.png, riva5-focus-anim.png | the light draining down the sides and opening at the bottom |
| riva5-new-sweep.png | button 1 dragged on the backdrop: New's band, the plus cursor |
| riva5-born.png | the new window, born current, its whole border lit |
| riva5-resize-sweep.png | Resize: hollow band, rc without its marks |
| riva5-resize-corner.png | 4x: a corner bracket and the corner cursor |
| riva5-calendar.png | button 1 on the clock |
| riva5-bar.png | 3x: load and mem graphs, layout, clock, theme |
| riva5-graphs-menu.png | button 3 on a graph: stats(8)'s menu |
| riva5-graphs-bar.png | 3x: idle added from that menu |
| riva5-glance.png, riva5-glance-tab.png, riva5-glance-picked.png | At Glance; Super-Tab moves the ring; letting Super go picks acme |

## phase 5b

Kernel: the branch's pc64. rc moved up to just below the bar.

| file | what |
|---|---|
| riva5b-bar-shadow-dark.png, riva5b-bar-shadow-dark-zoom.png | the bar's shadow over rc and the backdrop (6x) |
| riva5b-bar-shadow-light.png, riva5b-bar-shadow-light-zoom.png | the same in the light theme, lighter |
| riva5b-fullscreen.png | rc fullscreen: it covers the bar and its shadow |
| riva5b-supertab-round.png, riva5b-supertab-round-zoom.png | Super-Tab's frame on rc, its corners round (5x) |
| riva5b-supertab-held.png, riva5b-supertab-esc.png | Super-Tab held, then Escape: the frame goes, the clock stays current |
| riva5b-new-sweep.png | New's band over acme, filled with outlinehi at 15% |

## phase 6

Kernel: the branch's pc64. The shadow and mark shots have the clock, current, moved over
acme; from the fonts on, riva uses Go Regular from fontsrv.

| file | what |
|---|---|
| riva6-shadows-dark.png, riva6-shadows-light.png | the design's shadows: the current window's broad (deviation 24, fallen 16), the others' smaller (12, 8) |
| riva6-shadow-cur-dark-zoom.png, riva6-shadow-cur-light-zoom.png | 4x: the current window's shadow at its bottom right corner |
| riva6-shadow-other-dark-zoom.png, riva6-shadow-other-light-zoom.png | 4x: a window that is not current (stats) |
| riva6-marks-zoom.png, riva6-marks-light-zoom.png | 6x: a focus mark round the corner and 16 px on, round ended |
| riva6-bar-files.png | /dev/wsys/bar listed, read and written in an rc window; temp added to the bar's graphs |
| riva6-bar-items-zoom.png | 3x: the bar with the temp graph |
| riva6-bar-theme-file.png | after echo toggle >/dev/wsys/bar/theme/ctl |
| riva6-fonts-dark.png, riva6-fonts-light.png, riva6-fonts-zoom.png | antialiased Go Regular from fontsrv, which riva started |
| riva6-full-in-mid.png, riva6-full-in-end.png | Super-F: mid-frame (the VM stopped) and the end |
| riva6-full-out-mid.png, riva6-full-out-end.png | Super-F again: mid-frame and the end |
| riva6-hold-dark.png, riva6-hold-light.png, riva6-hold-*-zoom.png | hold mode: text, outline and scroll bar in the hold colour |

## phase 7

Kernel: the branch's pc64. Fonts: the Go TTFs in the tree's /lib/font/ttf, through fontsrv.

| file | what |
|---|---|
| riva7-acme-focus.png, riva7-acme-focus-zoom.png | acme's tag boxes: a dirty window's box filled with select, the focus outline on the window and column under the mouse, no box on the row tag; the tick lit there, dimmed elsewhere |
| riva7-acme-coltag.png, riva7-acme-coltag-zoom.png | the mouse on a column tag: its box outlined, the window's box and ticks dimmed |
| riva7-acme-light.png, riva7-acme-light-zoom.png | the same in the light theme |
| riva7-apps-dark.png, riva7-apps-light.png | sam's command window, abaco (tags pale green at hint) and mothra, following the theme |
| riva7-sam-*-zoom.png, riva7-abaco-*-zoom.png | 3x: sam and abaco in both themes |
| riva7-ctl-dark.png, riva7-ctl-light.png, riva7-ctl-*-zoom.png | a libcontrol demo on the role names: label, entry, slider, text buttons on and off, a text list |
| riva7-boot-strip.png | the boot screen: fixed dark colours, the logo centred, the console's last lines fading, the Esc legend |
| riva7-boot-full.png | after Esc: the full console under the logo |
| riva7-boot-after.png | riva after the boot screen |

## phase 8

| file | what |
|---|---|
| riva8-boot-strip.png | the boot screen: the word under Glenda as in the design, the strip's four lines centred, the legend |
| riva8-boot-full.png, riva8-boot-back.png | Esc: the full console, left-aligned; Esc again: back to the strip |
| riva8-boot-after.png | riva after the boot screen |
| riva8-backdrop.png | the desk's watermark, the same mark as the boot logo |
| riva8-acme*.png (acme, coltag, light) | acme's tag boxes as before (the yellow boxes are on branch acme-tagbox); the tick lit only under the mouse |
| riva8-acme-tick.png, -zoom | libframe's tick (1 px stem, 3 px ends, graded, a halo of the background) and libdraw's scroll bar in acme |
| riva8-scroll*.png | a riva window's scroll bar from libdraw: no band, a border rule, a rounded thumb; scrolled down a page; light theme |
| riva8-apps.png, riva8-apps-light.png | sam's layer framed as riva's windows, focus marks on the current one; mothra's scroll bars; the libcontrol demo |
| riva8-sam-zoom.png, riva8-sam-light-zoom.png, riva8-mothra-zoom.png | 2x of the same |
| riva8-ctl.png, riva8-ctl-zoom.png | libcontrol: frames with a graded outline and radius 3 corners, the slider as a rule, fill and thumb |

## phase 9

| file | what |
|---|---|
| riva9-boot-strip.png | the boot mark with the word clear of Glenda's feet: 28 px between them, the space between Plan and 9 being 23 px |
| riva9-backdrop.png | the same mark as the desk's watermark |
| riva9-ctl-focus.png, -zoom | libcontrol: the entry holding the keyboard, framed in the focus colour |
| riva9-sam.png, -zoom, -bottom-zoom | sam with two files, the bottom layer current: its outline lit, the focus marks at its corners, the other layer dimmed |
| riva9-sam-light.png, -zoom | the same in the light theme |
| riva9-boot-wide.png, riva9-boot-wide-3.png | the strip in its box, two thirds of the screen wide, centred; -3 earlier in the boot |
| riva9-boot-wide-full.png | Esc: the full console in the same box, from its left edge |
| riva9-glance.png | At Glance after the windows glided to their tiles |
| riva9-kbdon.png | a window whose program reads key messages from cons after kbdon |
| riva9-dpi.png | a program's display->dpi before and after vgactl dpi 266: GoRegular 13a opened as 26a, the second of a font pair taken |

## phase 10

| shot | what |
|---|---|
| riva10-boot-strip.png | the boot strip's lines from the left of the centred box |
| riva10-acme-dark/-light/-dark2.png | acme's empty column follows dark, light and dark again |
| riva10-full.png | acme fullscreen on a space of its own |
| riva10-full-desk1.png | desktop 1 meanwhile, untouched, a third miniature for the space |
| riva10-full-back.png | acme back on desktop 1, on top, the space gone |
| riva10-glance-dark/-light.png | At Glance on the dimmed backdrop with its logo, bright labels |
| riva10-sweep-diag/-rev.png | New's band mid-drag, a fast diagonal and a reversing drag |
| riva10-sweep-after.png | after the reversing sweep |
| riva10-bar-dark/-light.png | the bar's layout contour and theme capsule, 3x |
| riva10-amilo-desk.png | amilo on the riva-colobot kernel: riva, dpi 125 from the panel's EDID |
| riva10-amilo-after.png | amilo's desktop 1 in use |

## phase 11

| shot | what |
|---|---|
| riva11-bar.png | the theme switch at 44x18, the moon in its knob, 3x |
| riva11-barshadow-z.png | the bar's shadow on the backdrop, not over the windows under it, 3x |
| riva11-slide-b.png | a desktop slide mid-way (the screen dump caught a frame being drawn) |
| riva11-glance-1/-2.png | At Glance on one desktop, then on the next by Super-Right |
| riva11-live-move.png | a window moved live, mid-drag |
| riva11-live-resize/-resized.png | a window resized live, mid-drag and after |
| riva11-float.png | the bar floating over a fullscreen window after pushing at the top |
| riva11-float-gone.png | gone again a second after the mouse left it |

## phase 12

| shot | what |
|---|---|
| riva12-scroll-light.png / -dark.png | the lit scroll bar thumb of a riva text window, light (now a teal edge on a tinted fill) and dark (as before), 3x |
| riva12-scroll-light-full.png | riva, acme and sam in the light theme |
| riva12-sel-dark-before/-after.png | acme's selections in the dark theme: button 1 with button 2 held, then button 1 with button 3 held; before and after selblend |
| riva12-sel-light-before/-after.png | the same in the light theme |
| riva12-9boot-loader.png | 9bootfat under SeaBIOS with vgasize=auto, in text mode, a second before the kernel |
| riva12-9boot-kernel.png | the next second: the kernel's boot screen, logo and strip, from its CPU lines on |
| riva12-9boot-noedid-5.png | the same disk with the VGA's EDID off: text mode, as before |
