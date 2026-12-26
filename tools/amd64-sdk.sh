#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
out=build/amd64
cc=${CC:-gcc}
headers=$($cc -print-file-name=include)
mkdir -p "$out/sdk"
rm -rf "$out/libc"
mkdir "$out/libc"
for file in libc/src/crt.S libc/src/runtime.c "$@"; do
    "$cc" -m64 -Os -ftls-model=local-exec -ffreestanding -fno-pie -fno-stack-protector -ffunction-sections -fdata-sections \
        -ffile-prefix-map="$PWD"=. -nostdinc -isystem "$out/sysroot/include" -isystem "$headers" \
        -c "$file" -o "$out/libc/$(basename "${file%.*}").o"
done
ld -r "$out/libc/crt.o" "$out/libc/runtime.o" -o "$out/sdk/crt0.o"
rm "$out/libc/crt.o" "$out/libc/runtime.o"
objcopy --strip-debug "$out/sysroot/lib/libc.a" "$out/libc/picolibc.a"
rm -f "$out/sdk/libc.a"
ar -M <<EOF
create $out/sdk/libc.a
$(printf 'addmod %s\n' "$out"/libc/*.o)
addlib $out/libc/picolibc.a
save
end
EOF
ranlib "$out/sdk/libc.a"
