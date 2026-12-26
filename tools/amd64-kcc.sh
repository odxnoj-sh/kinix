#!/bin/sh
set -eu
out=build/amd64
rev=79ba990875c3c316f8cd06672896063e38f40887
archive=$out/tinycc.tar.gz
if ! test -f "$archive"; then
    curl -fsSL "https://codeload.github.com/TinyCC/tinycc/tar.gz/$rev" -o "$archive.tmp"
    mv "$archive.tmp" "$archive"
fi
echo "2f79bd82c93b3c5f6423ccc8f5865ca3c9f5068b1b72c378245cbf23644d7313  $archive" | sha256sum -c -
src=$out/kcc-source
mkdir -p "$src" "$out/sdk"
tar xzf "$archive" --strip-components=1 -C "$src"
patch -d "$src" -p1 <ports/tinycc/xii.patch
cp ports/tinycc/config.h "$src/"
cc=${CC:-gcc}
headers=$($cc -print-file-name=include)
compile() {
    "$cc" -m64 -Os -ftls-model=local-exec -ffreestanding -fno-pie -fno-stack-protector -ffunction-sections -fdata-sections \
        -nostdinc -isystem "$out/sysroot/include" -isystem "$headers" "$@"
}
compile -Dmain=tcc_main -c "$src/tcc.c" -o "$out/kcc-backend.o"
objcopy --strip-debug "$("$cc" -print-libgcc-file-name)" "$out/sdk/libgcc.a"
ar t "$out/sdk/libgcc.a" | grep -E '^bid|_[sdt]d(_|\.)|(bitint|fix|fixuns)[sdt]d|(float|floatuns?)[a-z]*[sdt]d\.|bitintpow10' | xargs ar d "$out/sdk/libgcc.a"
compile -nostdlib -no-pie -Wl,--build-id=none,--gc-sections,-s,-T,libc/src/link.ld \
    ports/tinycc/kcc.c "$out/kcc-backend.o" "$out/sdk/crt0.o" "$out/sdk/libc.a" -lgcc -o "$out/kcc.elf.new"
python3 -c 'import sys; f=open(sys.argv[1],"r+b"); f.seek(7); f.write(bytes((255,2)))' "$out/kcc.elf.new"
mv "$out/kcc.elf.new" "$out/kcc.elf"
