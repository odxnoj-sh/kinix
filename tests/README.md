# Regression tests

Host models and QEMU tests. These are not runtime components.

From the repository root:

    make hosttest
    make test
    python3 tests/packagestest.py

`make hosttest` runs the checks that need no guest. `make test` adds the ones
that boot `dist/xii-amd64-dev.iso` in QEMU. Any test can also be run alone, and
most of them at the same time; `tests/amd64wmtest.py` wants the machine for
itself. `tests/packagestest.py` installs, runs and removes the packages that
`python3 tools/packages.py` built.

`tests/usertest.py` works as a normal user: read-only files, tar, `may` with a
script, `su`, `passwd` and set-user bits, on a disk installed after a first
try that failed. `tests/logintest.py` installs a system with the login screen
and logs in through the keyboard. `tests/bootkeystest.py` presses keys and moves
the mouse while it boots. `tests/keepalivetest.py` runs the page fetcher of the
browser against a local server on the host, and `tests/strayguesttest.py` signs in
to one with `stray` in a guest. `tests/amd64usbtest.py` plugs USB keyboards, hubs
and disks in and out. `tests/amd64cpkgtest.py` installs, upgrades and removes
sixteen packages at a time from a server that redirects, damages and loses some
of them.

`tests/callstest.py` works the files behind the 12 system calls by hand from
the shell, and checks that a set-user program does not take orders from them,
that sleeps are exact and that nothing needs a free descriptor.

`tests/amd64kerneltest.py` fills the memory with processes and files and frees it
again, then feeds the kernel random calls and damaged programs.

`tests/copycattest.py` saves running programs, cuts the power, wakes them, and
feeds the kernel damaged copies. `tests/livestest.py` does the same to windows
and to the whole desktop.

`tests/amd64wifitest.py` runs the wireless driver against `tests/wificard.py`,
a model of an Intel 9260 and three access points that QEMU reaches through its
PCI proxy device. `tests/amd64powertest.py` kills guests while they write and
checks the disk after each boot. `tests/audiotest.py` needs ffmpeg for MP3, Ogg
and FLAC and a QEMU with SDL audio for recording; it says what it skips.

The font atlases in `font/` are checked in. If the Sony Fixed source BDF or
the mascot changes, regenerate them with `python3 tools/genxiifont.py`
and run `tests/amd64fbtest.py`, which
inspects the actual GRUB framebuffer for glyph placement, wide-character
advance, invalid UTF-8, wrapping, scrolling and `clear`.
