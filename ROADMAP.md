# Roadmap


## 1. Window manager and login

- [done] The login screen looks like the desktop of whoever logged in last
- [done] `reload` applies the whole config, not only key bindings
- [done] No fixed number of windows, menu entries or key bindings
- [done] Scrollback that grows instead of 128 lines
- [done] Copy and paste of any size
- [done] Wallpapers of any size, `img2ppm` included
- [done] Config files of any size

## 2. One copy of everything

- [done] One PS/2 keyboard and mouse driver instead of two
- [done] One set of helpers in `user/rt.c` instead of one per program
- [done] One reader for `wm.conf`
- [done] One architecture: the 32-bit i686 version is gone since 0.3

## 3. Kernel

- [done] `fork` shares memory until somebody writes to it
- [done] Process, open file, pipe and terminal tables that grow
- [done] 256 descriptors in one process instead of 64
- [done] A waiting program costs no processor time
- [done] The browser is called `stray`, and its search engine is a setting

## 4. Browser

No JavaScript, now or later.

- [done] POST forms
- [done] Cookies. yummy
- [done] GitHub and 4chan load and can be used, without JavaScript

## 5. Programs

- [done] `apex` and `ed` open files of any size
- [done] `cpkg` downloads six packages at a time and takes several names
- [done] `git`, `curl`, `vim`, `bash`, `rsync` and Python are packages
- [done] `upgrade-xii` moves an installed system to a newer version

## 6. USB disks

- [done] USB sticks and disks on xHCI, as an install target too

## 7. A program is memory, registers and open files

- [done] `copycat` saves a running program and wakes it again
- [done] `wm` saves windows, keeps the last nine and brings closed ones back
- [done] Windows come back by themselves after a power cut
- [done] 12 system calls, everything else is files
- [done] Locks, named pipes, deleted files and terminals are saved too
- [done] The whole desktop goes into one file and comes back
- [done] `autosave` sets how often `wm` saves windows, or turns it off
- [done] Sleeps and the clock are exact to less than a millisecond
- [done] Disks move 64 KiB at a time and read ahead

## Later

- USB 3 hubs
- Keyboard layouts and typing letters outside ASCII
- IPv6
- `mount` for more than one disk
- Settings program for `wm`
- Intel AX200 and newer wireless, 2.5 gigabit Ethernet
- Battery and sleep
- USB keyboards and mice on PCs from before about 2010 (OHCI, UHCI)
- Sound and Wi-Fi on more real machines
