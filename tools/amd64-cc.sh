#!/bin/sh
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
sdk=$root/build/amd64
cc=${XII_HOST_CC:-gcc}
link=1
out=a.out
previous=
for arg; do
    case $arg in -c|-S|-E|-M|-MM|-print-*|--version|-dump*|-v) link=0;; esac
    if test "$previous" = -o; then out=$arg; fi
    previous=$arg
done
set -- -m64 -ffreestanding -fno-pie -fno-stack-protector -ffunction-sections -fdata-sections \
    -fno-builtin-printf -U__linux__ -U__linux -Ulinux -U__gnu_linux__ -D__XII__ -D_GNU_SOURCE=1 -nostdinc -isystem "$sdk/sysroot/include" \
    -isystem "$("$cc" -print-file-name=include)" "$@"
if test $link = 0; then exec "$cc" "$@"; fi
"$cc" -nostdlib -no-pie -Wl,--build-id=none,--gc-sections,-s,-T,"$root/libc/src/link.ld" \
    -L"$sdk/ports/lib" "$sdk/sdk/crt0.o" "$@" -Wl,--start-group "$sdk/sdk/libc.a" -lgcc -Wl,--end-group
printf '\377\002' | dd of="$out" bs=1 seek=7 conv=notrunc status=none
