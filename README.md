# XII

XII is a hobby operating system i've been building from scratch, in C and
assembly. It has its own kernel, window system, editor and browser, it runs on
real 64-bit PCs, and git, vim, python and doom run on it. It started small and
didn't stay that way. The name is just twelve, and you say it like that.

yes. i changed the logo and the name for the 4th time.

![boot](screenshots/boot-amd64.png)
![fetch](screenshots/fetch-amd64.png)

## What is different

A running program is its memory, its registers and its open files. The kernel
has 12 system calls and everything else is text in files, see `man calls`.

So a program can be copied while it runs. `copycat pid file` saves it, and
running the file goes on from that moment, after a reboot too. `wm` does this
by itself: `Super+C` saves a window, `Super+Z` brings the last one back, and
after a power cut your windows open again where they were.

## Window manager

![wm](screenshots/wm-amd64.png)
![menu](screenshots/wm-menu.png)

Run `wm` in the guest to start it. The colours, the wallpaper and the fonts can be changed (see below). The text console uses
Sun Gallant too.

Windows are created with `Super+Enter` or from the right click menu.


Keyboard: `Super+Enter` new, `Super+Q` delete, `Super+M` hide,
`Super+J`/`Super+K` next/previous, `Super+arrows` move,
`Super+Shift+arrows` resize, `Super+Shift+Q` quit.

Windows run on PTYs. The terminal has 256 colours, scroll regions, line
drawing and an alternate screen, and its terminfo entry is `xii`. It also
speaks a small client protocol for full-screen programs:
they can query the text area size (`CSI 18 t`) and cell size (`CSI 16 t`), enable SGR mouse reporting
(`CSI ? 1000 h` and `CSI ? 1006 h`), use bold, underline and reverse video, show images, and ask
for raw keys (`CSI ? 9001 h`) so Ctrl-C and Page Up/Down reach the program. Games get key
releases and draw whole pictures (`CSI ? 9002 h`, see `man wm`); that is how `doom` runs in a window.
`apex`, the Acme-style full-screen editor, is such a client; run it from a
window or the console.

### Config

`/etc/wm.conf` ships the defaults, `.wmrc` in the home directory overrides
them. One `key = value` per line, `#` starts a comment. `wm --defaults` ignores
both files, and `-r`/`-s` win over the config. `Super+R` applies a changed
config right away and keeps the windows; the login screen uses the config of
whoever logged in last.

```ini
resolution = auto
scale = auto
font.ui = gallant
font.terminal = gallant
bind.super+enter = terminal
bind.super+q = close
# wallpaper = /home/cat.png
# wallpaper.scale = stretch
```

- `resolution` - `auto` (default, the native size) or `WIDTHxHEIGHT`
- `scale` - `auto` or `1`-`3`
- `font.ui` - `gallant` (Sun Gallant 12x22), `sony` (Sony Fixed Bold), `bunix`,
  `terminal` or `fixedsys`
- `font.terminal`, `font.terminal.scale` - terminal bitmap font (`gallant`,
  `console`, `bunix`, `terminal` or `fixedsys`) and scale
- `wallpaper` - `weave` (default), `none`, a named color (`black`, `graphite`, `slate`, `navy`,
  `teal`, `forest`, `wine`, `sand`), `#RRGGBB`, or the absolute path of a PNG, JPEG,
  GIF, PPM or MXW1 file of any size;
  `-w` overrides it. The frames and the active title match a named color
- `wallpaper.scale` - `stretch` (default), `fit`, `fill`, `center` or `tile`
- `color.background`, `color.text`, `color.active`, `color.border`,
  `color.frame` - `#RRGGBB`
- `scrollback` - lines a window keeps, `10000` by default
- `autosave` - seconds between saves of a window in use, `30` by default, or `off`
- `startup` - absolute path of a program to run in the first window
- `autostart` - `yes` starts `wm` at boot
- `login` - `yes` asks for a name and password at boot, on the screen of `wm`
  or on the console
- `bind.super+KEY = action` - `terminal`, `close`, `hide`, `menu`,
  `focus-next`, `focus-prev`, `move-up/down/left/right`,
  `resize-up/down/left/right`, `reload`, `quit`, `none`, or `launch:/path`

## Editor

![apex](screenshots/apex.png)

`apex` is the full-screen Acme-style editor. Its inspired by plan9's acme. Every file gets a pane with an
tag line and a body. The middle button runs a word, the right button opens or
finds it, and `Ctrl-O` takes an order: `120` goes to a line, `/word` searches,
`|sort` sends the selection through a command, and anything else runs. Enter
on a compiler error opens the file at that line. `man apex` has all of it. It
runs in a `wm` window or directly on the console.

`img2ppm` converts PNG (all color types, bit depths and Adam7 interlace), JPEG,
GIF (first frame) and PPM/PGM images into PPM and can scale them. `wm` and `stray`
use it for their pictures:

    img2ppm -m 640x480 photo.jpg small.ppm

## Browser

![stray](screenshots/stray.png)

`stray` runs in a `wm` window and opens [wiby.me](https://wiby.me/). It does
HTTP and verified HTTPS, text, links, forms, cookies, images, a part of CSS,
history and a page cache. The search engine is wiby, brave, duckduckgo,
marginalia, mwmbl, rightdao, wikipedia or any address you put into `~/.strayrc`.
The address bar takes a URL or words to search for (click it or press
`Ctrl-L`). Pages show up while they load, and connections are reused.
There is no JavaScript and there won't be any. GitHub and 4chan work without
it: code, issues, commits and releases on one, boards, catalogs and threads on
the other. Posting on 4chan needs a captcha script, so that part doesn't work.
`stray -d URL` prints a page as text. See `man stray`.

## Packages

`cpkg` installs signed packages over HTTPS from
[xii-packages](https://github.com/odxnoj-sh/xii-packages):

    cpkg update
    cpkg list
    cpkg install doom git vim

Other repositories go in `/etc/cpkg/repos.conf`;
[ports/cpkg/README.md](ports/cpkg/README.md) has the format and explains how to
build and publish one.

[ports/packages/packages.toml](ports/packages/packages.toml) describes 172
packages, built from pinned upstream sources:

- games: `tetris`, `vitetris`, `nethack`, `doom` with sound, music and the
  Freedoom data, `zork1` to `zork3`, `adventure`, `pacman`, `ninvaders`,
  `moon-buggy`, `twenty48`, `nudoku`, `backgammon`, `trek`, `mines`, `rogue`,
  `brogue`, `gnugo`, `frotz`, ...
- languages and tools: `git`, `python` (MicroPython), `lua`, `janet`, `mujs`,
  `bash`, `ksh`, `awk`, `forth`, `scheme`, `gmake`, `m4`, `flex`, `yacc`,
  `nasm`, `patch`, `diff`, `ctags`, `cscope`, `sqlite3`, `jq`
- editors and terminal: `vim`, `vi`, `nano`, `mg`, `kilo`, `less`, `dvtm`,
  `hexedit`
- files: `rsync`, `xz`, `zstd`, `bzip2`, `lz4`, `zip`, `unzip`, `ncdu`, `tree`
- network: `curl`, `ssh`, `sshd`, `scp`, `ssh-keygen`, `darkhttpd`, `sfeed`

`git clone https://...` works, submodules and other parts of git that are shell
or Perl scripts are not included.

`python3 tools/packages.py` builds them and `python3 tests/packagestest.py`
installs, runs and removes them in a guest.

## What works

- BIOS and UEFI boot, from a CD, a USB stick or a disk
- all processors run programs, each in its own address space, with NX and a
  stack that grows on demand
- fork/exec/wait, signals, sessions and job control, pipes, FIFOs and PTYs,
  users and permissions
- a writable MINIX V3 root with a redo journal; a power cut loses at most the
  last fifth of a second. Roots go up to 128 GiB
- a live system whose root grows into free memory, so large packages fit
- IDE, AHCI, NVMe and USB disks, GPT, and an installer
- Wi-Fi with open, WPA2 and WPA3 networks, and gigabit Ethernet
- TCP/IP with lwIP, HTTPS with BearSSL, and `/dev/random` that also works on
  CPUs without RDRAND
- HD Audio: `play` with WAV, MP3, Ogg Vorbis and FLAC, and `record`
- the oksh shell, the sbase tools, `make`, and KCC, a C compiler made of
  TinyCC and Picolibc that builds most portable C programs
- a colour text console, power off through ACPI, `sntp` for the clock

Keyboards only type ASCII. UTF-8 text is shown everywhere and can be pasted.
XII does not run 32-bit programs, and there is no 32-bit version any more.

## Wi-Fi

    wifi join
    wifi scan
    wifi join "Home Network"

`join` asks for the password, saves a key derived from it and gets an address.
Saved networks are joined again at boot. See `man wifi`.

## Hardware

This is what the drivers cover. All of it is tested in QEMU. On real
hardware XII has run on a ThinkPad T495s, with its network, packages and browser.

| | |
| --- | --- |
| Boot | BIOS and UEFI through GRUB |
| Disk | several IDE, AHCI, NVMe and USB disks, on xHCI and EHCI |
| Display | 24/32-bit linear framebuffer |
| Input | PS/2 keyboard and wheel mouse, Elantech touchpads with two-finger scrolling, serial, and USB keyboards and mice on xHCI and EHCI, also behind hubs |
| Network | Intel gigabit (OpenBSD `em`), Realtek gigabit (`re`), RTL8139 |
| Wireless | Intel 7260 to 9560 (OpenBSD `iwm`) |
| Audio | Intel HD Audio, playback and recording |

The wireless driver was tested against a model of the 9260 in
[tests/wificard.py](tests/wificard.py), `em` against QEMU's 82540EM and 82574L, and
`re` against its RTL8139C+. The other chips those drivers list have not been tried.

Not supported: other sound cards, sleep and battery status, other display and
network chips (Intel AX200 and later, 2.5 gigabit), Bluetooth, and USB devices
other than disks, keyboards and mice. USB disks need 512-byte blocks and are
not found behind a USB 3 hub. OHCI and UHCI controllers are not driven, so on
PCs from before about 2010 a USB keyboard or mouse may not work.
[ROADMAP.md](ROADMAP.md) lists what is done and what comes next.

## Build

You need GNU Make, GCC, binutils, Python 3, CMake, curl, patch, GRUB, xorriso
and mtools, and QEMU for the guest tests. UEFI tests also need OVMF.

```sh
make -j$(nproc)
```

This gives you `dist/xii-amd64-dev.iso`, `dist/xii-amd64-dev.img` and
`dist/xii-source.tar.gz`. The first build downloads pinned Picolibc,
TinyCC, BearSSL, oksh and audio decoder sources and the Intel wireless firmware.

## Run

The ISO and the disk image of the last release are on the
[releases page](https://github.com/odxnoj-sh/XII/releases).

`make run` boots it with a 1 GiB disk in `local/xii64.img`, networking and
sound (`make run AUDIO=none` without). Without make:

```sh
qemu-system-x86_64 -m 512M -cdrom dist/xii-amd64-dev.iso -boot d \
    -serial stdio -monitor none -nic user,model=e1000 \
    -audiodev pa,id=a -device intel-hda -device hda-output,audiodev=a
```

It gets on the network by itself. `wm` starts the graphical environment.

To install XII from the live ISO, attach a hard disk, run `setup-xii` at the
root prompt, and reboot from the disk. On a terminal it starts an installation
wizard. It shows every disk with its partitions and asks which disk to use and
how large the system should be. It can erase the whole disk, use the
free space of a GPT disk and keep its partitions, or replace one partition.
Then it asks for the hostname, root password,
an optional user account and `may` permissions, and how the window system
starts and looks: at boot or by hand, with or without a login screen,
resolution and background. It shows a summary before it writes anything. Take
out the CD before rebooting, or the live system may start again. The same
settings are available as command-line options, see `man setup-xii`. The disk
boots with BIOS and UEFI.

To upgrade an installed system, run `cpkg install upgrade-xii`, then
`upgrade-xii`, and restart. `/home`, `/etc`, `/usr/local` and the accounts stay.

## Project structure

- `kernel/` — the kernel
- `user/` — the programs written for XII: `wm`, `apex`, `stray` and the tools
- `libc/` — startup code, system calls and the POSIX layer on top of Picolibc
- `ports/` — third-party software and the package recipes
- `vendor/` — lwIP and the OpenBSD network drivers
- `port/` — what connects those to the kernel
- `tools/` — build, ISO, installer and screenshot tooling
- `root/` — files installed into the disk root
- `tests/` — host and QEMU test suites

## Tests

```sh
make hosttest
make test
```

`make hosttest` runs the checks that need no guest, `make test` everything. See
[tests/README.md](tests/README.md) for the rest.

## License

XII is under the [MIT + NO CLAUDE license](LICENSE) (MITNC-1.0): do what you
want with it and keep the notice, unless you are Anthropic. That makes it
source-available, not open source by the official definition.

These parts are under plain [MIT](libc/LICENSE), because they get linked into
programs with other licenses: `libc/`, what was written for XII in `ports/`,
`abi.h`, `calls.h` and `netabi.h`. Code from other projects keeps its own
license.

## Credits

XII uses sbase, Picolibc, TinyCC, miniz, lwIP, BearSSL, oksh, dr_libs,
stb_vorbis and OpenBSD's network drivers, and boots with GRUB (GPL-3.0). The
licenses are in `/usr/share` of the system. The files in `vendor/openbsd` carry
their own notices, and the Intel wireless firmware ships with its licence in
`/usr/share/firmware`. Font and third-party notices are in [font/NOTICE](font/NOTICE), [ports/](ports) and
[vendor/lwip/COPYING](vendor/lwip/COPYING). Keep them if you redistribute
this thing.

The root certificates in `root/etc/ca.der` are the Mozilla set (MPL-2.0) from
Debian's `ca-certificates` 20250419, converted with `tools/ca.py`.

## Special thanks to
me
