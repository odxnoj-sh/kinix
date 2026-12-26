#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
root=$PWD/build/amd64
rev=ef746a4b07128a243c6ba0980fd518abac901678
hash=88ab2f1df591271f70984759df65e48b547e1aee66d41ab016dee53ef43b26f2
mkdir -p "$root"
archive=$root/picolibc.tar.gz
if ! test -f "$archive"; then
    curl -fL --retry 2 "https://codeload.github.com/picolibc/picolibc/tar.gz/$rev" -o "$archive.tmp"
    mv "$archive.tmp" "$archive"
fi
echo "$hash  $archive" | sha256sum -c -
src=$root/picolibc-src
if ! test -f "$src/.verified-$rev"; then
    mkdir -p "$src"
    tar xzf "$archive" --strip-components=1 -C "$src"
    touch "$src/.verified-$rev"
fi
signals=$src/libc/include/signal.h
if ! grep -q '^#define SIGUSR1 10$' "$signals"; then
    sed -i '/^#define SIG\(EMT\|LOST\) /d' "$signals"
    for entry in BUS=7 USR1=10 USR2=12 CHLD=17 CLD=17 CONT=18 STOP=19 TSTP=20 IO=29 SYS=31; do
        sed -i "s/^#define SIG${entry%=*}  *[0-9].*/#define SIG${entry%=*} ${entry#*=}/" "$signals"
    done
fi
if ! grep -q __STDIO_EXIT_FLUSH "$src/picolibc.h.in"; then
    patch -d "$src" -p1 <ports/picolibc/flush.patch
fi
if ! grep -q '^number(' "$src/libc/time/strptime_l.c"; then
    patch -d "$src" -p1 <ports/picolibc/strptime.patch
fi
if ! grep -q FD_CLOEXEC "$src/libc/stdio/popen.c"; then
    patch -d "$src" -p1 <ports/picolibc/streams.patch
fi
if ! grep -q 'saved = errno' "$src/libc/posix/getpwnam_r.c"; then
    patch -d "$src" -p1 <ports/picolibc/accounts.patch
fi
if ! grep -q __BCALL "$src/libc/include/stdio-bufio.h"; then
    patch -d "$src" -p1 <ports/picolibc/fixes.patch
fi
sed -i 's/^#define BUFSIZ 512$/#define BUFSIZ 4096/' "$src/libc/include/stdio.h"
cmake -S "$src" -B "$root/picolibc" \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/ports/picolibc/amd64.cmake" \
    -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_C_FLAGS="-ffile-prefix-map=$PWD=. -D__FAST_BUFIO -U__OPTIMIZE_SIZE__" \
    -DCMAKE_ASM_FLAGS="-ffile-prefix-map=$PWD=." \
    -DCMAKE_INSTALL_PREFIX="$root/sysroot" -D__MB_CAPABLE=ON \
    -D__IO_LONG_LONG=ON -D__IO_LONG_DOUBLE=ON -D__IO_POS_ARGS=ON -D__IO_PERCENT_N=ON -D__IO_WCHAR=ON -D__SINGLE_THREAD=ON -D__PREFER_SIZE_OVER_SPEED=OFF
cmake --build "$root/picolibc" --parallel "${JOBS:-6}"
cmake --install "$root/picolibc"
sed -i "s/^#define FD_SETSIZE 64$/#define FD_SETSIZE 256/" "$root/sysroot/include/sys/_select.h"
cp -R calls.h libc/include/. "$root/sysroot/include/"
wait_header=$root/sysroot/include/sys/_wait.h
if ! grep -q WCOREDUMP "$wait_header"; then
    sed -i 's/^#define WCONTINUED.*/&\n#define WIFCONTINUED(w) ((w) == 0xffff)\n#define WCOREDUMP(w) 0/' "$wait_header"
fi
unistd_header=$root/sysroot/include/sys/unistd.h
if ! grep -q _SC_NPROCESSORS_ONLN "$unistd_header"; then
    sed -i 's/^#define _SC_ARG_MAX .*/&\n#define _SC_NPROCESSORS_CONF 1000\n#define _SC_NPROCESSORS_ONLN 1001/' "$unistd_header"
fi
stat_header=$root/sysroot/include/sys/stat.h
if ! grep -q '^#define UTIME_NOW' "$stat_header"; then
    cat >> "$stat_header" <<'EOF'
#ifndef UTIME_NOW
#define UTIME_NOW ((1L << 30) - 1L)
#define UTIME_OMIT ((1L << 30) - 2L)
#endif
EOF
fi
stdio_header=$root/sysroot/include/stdio.h
sed -i 's/^#define putchar_unlocked(c, f)/#define putchar_unlocked(c)/' "$stdio_header"
if ! grep -q 'renameat(int' "$stdio_header"; then
    cat >> "$stdio_header" <<'EOF'
#ifndef __XII_RENAMEAT_DECLARED
#define __XII_RENAMEAT_DECLARED 1
#ifdef __cplusplus
extern "C" {
#endif
int renameat(int, const char *, int, const char *);
#ifdef __cplusplus
}
#endif
#endif
EOF
fi
objcopy --rename-section .fini_array_onexit=.fini_array "$root/sysroot/lib/libc.a"
