.SUFFIXES:
MAKEFLAGS += -r
CC=gcc
LD=ld
VERSION := $(shell cat root/etc/version)
O=build/amd64
ISO=dist/xii-amd64-dev.iso
IMG=dist/xii-amd64-dev.img
AUDIO ?= pa
QEMU=qemu-system-x86_64 -accel kvm -accel tcg -cpu max -m 512M -boot order=cd -cdrom $(ISO) -serial stdio -nic user,model=e1000 -audiodev $(AUDIO),id=a -device intel-hda -device hda-output,audiodev=a

.PHONY: all amd64 run debug clean test hosttest package FORCE
all: amd64 dist/xii-source.tar.gz
amd64: $(ISO) $(IMG)
build dist $(O) local:
	mkdir -p $@
local/xii64.img: | local
	truncate -s 1G $@
run: amd64 local/xii64.img
	$(QEMU) -drive file=local/xii64.img,format=raw,if=ide
debug: amd64
	$(QEMU) -S -gdb tcp:127.0.0.1:1234
clean:
	rm -rf build dist

FONTS=$(addprefix build/,font consolefont unicodefont gallant)
build/xii-font.stamp: font/sony-fixed-bold-16.bdf font/sony-fixed-unicode.txt font/gallant-12x22.hex tools/genxiifont.py | build
	python3 tools/genxiifont.py
	touch $@
font/unicode.hex font/gallant.hex: build/xii-font.stamp ;
build/font: font/bunix.hex
build/consolefont: $(if $(wildcard local/nt-console.hex),local/nt-console.hex,font/sony-fixed.hex)
build/unicodefont: font/unicode.hex
build/gallant: font/gallant.hex
$(FONTS): build/xii-font.stamp | build
	python3 -c 'import sys; open(sys.argv[2],"wb").write(bytes.fromhex(open(sys.argv[1]).read()))' $(filter %.hex,$^) $@
$(addprefix $(O)/,font.o consolefont.o unicodefont.o gallant.o): $(O)/%.o: build/% | $(O)
	$(LD) -m elf_x86_64 -r -b binary $< -o $@

KFLAGS=-m64 -mno-red-zone -mgeneral-regs-only -ffreestanding -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -ffunction-sections -O2 -Wall -Wextra -MMD -MP
LWIP=vendor/lwip/src
LWIP_FLAGS=-Iport -I$(LWIP)/include
LWIP_OBJ=$(patsubst $(LWIP)/%.c,$(O)/lw/%.o,$(wildcard $(LWIP)/core/*.c $(LWIP)/core/ipv4/*.c $(LWIP)/netif/*.c))
BSD=vendor/openbsd
BSD_FLAGS=-Iport/bsd -I$(O)/bsd/include -I$(BSD) -DNBPFILTER=0 -DNVLAN=0 -DNBRIDGE=0 -DNGCU=0 -DIEEE80211_STA_ONLY -D_KERNEL
BSD_OBJ=$(patsubst $(BSD)/%.c,$(O)/bsd/%.o,$(wildcard $(BSD)/dev/*/*.c $(BSD)/net/*.c $(BSD)/kern/*.c $(BSD)/net80211/*.c $(BSD)/crypto/*.c))
BSD_STUBS=$(addprefix $(O)/bsd/include/,bpfilter.h vlan.h bridge.h kstat.h gcu.h $(addprefix sys/,param.h systm.h socket.h kernel.h mbuf.h endian.h sockio.h errno.h malloc.h sysctl.h types.h task.h timeout.h time.h syslog.h stdint.h _null.h rwlock.h refcnt.h conf.h device.h kstat.h mutex.h atomic.h) $(addprefix net/,if.h if_dl.h if_llc.h bpf.h route.h if_vlan_var.h if_bridge.h netisr.h if_var.h) $(addprefix netinet/,in.h if_ether.h ip.h ip6.h tcp.h tcp_timer.h tcp_var.h udp.h) $(addprefix machine/,intr.h bus.h) $(addprefix dev/pci/,pcivar.h pcireg.h))
KERNEL_OBJ=$(patsubst kernel/%.c,$(O)/%.o,$(wildcard kernel/*.c)) $(O)/start.o $(O)/trap.o $(O)/gallant.o $(O)/unicodefont.o $(LWIP_OBJ) $(BSD_OBJ)
PANIC_TEST ?= 0
build/panic-config: FORCE | build
	@echo '$(PANIC_TEST) $(VERSION)' >$@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
$(O)/info.o: build/panic-config
$(O)/info.o: KFLAGS += -DVERSION='"$(VERSION)"' $(if $(filter 1,$(PANIC_TEST)),-DXII_PANIC_TEST)
$(O)/net.o $(O)/socket.o: KFLAGS += $(LWIP_FLAGS)
$(O)/bsd.o $(O)/wifi.o $(O)/wired.o: KFLAGS += $(BSD_FLAGS)
$(O)/bsd.o $(O)/wifi.o $(O)/wired.o: | $(BSD_STUBS)
$(O)/bsd/dev/ic/%.o $(O)/bsd/dev/mii/%.o $(O)/bsd/dev/pci/if_em.o $(O)/bsd/dev/pci/if_em_hw.o $(O)/bsd/dev/pci/if_re_pci.o: BSD_FLAGS += -DSMALL_KERNEL
$(BSD_STUBS):
	mkdir -p $(dir $@)
	echo '#include "bsd.h"' >$@
$(O)/%.o: kernel/%.S | $(O)
	$(CC) $(KFLAGS) -c $< -o $@
$(O)/%.o: kernel/%.c | $(O)
	$(CC) $(KFLAGS) -Werror -I. -c $< -o $@
$(O)/lw/%.o: $(LWIP)/%.c
	mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -Werror $(LWIP_FLAGS) -c $< -o $@
$(O)/bsd/%.o: $(BSD)/%.c | $(BSD_STUBS)
	mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -w $(BSD_FLAGS) -include port/bsd/bsd.h -fdata-sections -c $< -o $@
-include $(KERNEL_OBJ:.o=.d)
dist/kernel-amd64.elf: $(KERNEL_OBJ) $(O)/sysroot/lib/libc.a kernel/link.ld | dist
	$(LD) -m elf_x86_64 -z noexecstack --gc-sections -T kernel/link.ld -o $@ $(filter %.o,$^) $(filter %.a,$^)
	grub-file --is-x86-multiboot2 $@

$(O)/sysroot/lib/libc.a: tools/amd64-libc.sh ports/picolibc/amd64.cmake $(wildcard ports/picolibc/*.patch) $(shell find libc/include -type f) calls.h
	sh tools/amd64-libc.sh
LIBC=$(wildcard libc/src/*.c)
SDK=$(O)/sdk/crt0.o $(O)/sdk/libc.a
$(SDK) &: tools/amd64-sdk.sh libc/src/crt.S $(LIBC) $(O)/sysroot/lib/libc.a
	CC=$(CC) sh tools/amd64-sdk.sh $(filter-out libc/src/runtime.c,$(LIBC))
RUNTIME=Makefile libc/src/link.ld $(SDK)
UFLAGS=-m64 -ffreestanding -fno-pie -fno-stack-protector -fno-builtin -Os -ffunction-sections -fdata-sections -nostdinc -isystem $(O)/sysroot/include -isystem $(shell $(CC) -print-file-name=include)

SBASE_COMMANDS = cat cmp head uniq echo true false basename dirname sleep pwd printenv unlink link rmdir yes tty env tee comm grep wc split sponge seq \
	cal chgrp chmod chown chroot cksum cp cron cut date dc dd du expand expr find flock fold hostname \
	join kill ln logname ls md5sum mkdir mkfifo mktemp mv nice nl nohup od paste pathchk printf readlink renice rev rm sed setsid \
	sha1sum sha224sum sha256sum sha384sum sha512sum sort strings tail tar test time touch tr tsort uname unexpand uudecode uuencode which whoami xargs
TOOLS=panic more su login passwd may reboot shutdown sync trace df mem free fetch help man id clear stat ps uptime tac
NETTOOLS=ifconfig route netstat ping dhclient host nc httpget
elf=$(addprefix $(O)/,$(addsuffix .elf,$(1)))
APPS=$(call elf,supervisor ed apex img2ppm wm stray play record setup-xii $(TOOLS) $(NETTOOLS))
SBASE=$(call elf,$(SBASE_COMMANDS))
SBASE_GLUE=$(call elf,cat cron date expr find grep head od rev sed seq sleep tail touch tr uniq)
SBASE_OBJ=$(patsubst ports/sbase/%.c,$(O)/sbase/%.o,$(wildcard ports/sbase/libutil/*.c ports/sbase/libutf/*.c))
HOSTED=$(SBASE) $(call elf,make sntp stty copycat)
PORTS=$(call elf,httpsget wifi cpkg mz sh)
$(call elf,$(TOOLS)): user/tools.c user/password.h user/account.h font/unicode.h
$(call elf,$(NETTOOLS)): user/network.c netabi.h
$(call elf,$(TOOLS) $(NETTOOLS)): UFLAGS += -DPROGRAM=u_$(basename $(notdir $@))
$(O)/supervisor.elf: user/init.c user/account.h root/etc/version
$(O)/supervisor.elf: UFLAGS += -DVERSION='"$(VERSION)"'
$(O)/ed.elf: user/ed.c
$(O)/apex.elf: user/apex.c font/unicode.h
$(O)/img2ppm.elf: user/img2ppm.c
$(O)/wm.elf: user/wm.c user/account.h user/password.h font/vt.h $(addprefix $(O)/,font.o consolefont.o unicodefont.o gallant.o)
$(O)/stray.elf: user/stray.c user/httpurl.h
$(O)/play.elf: user/play.c $(O)/decode.o
$(O)/record.elf: user/record.c
$(O)/setup-xii.elf: user/setup-xii.c user/password.h user/account.h
$(APPS): UFLAGS += -I.
$(APPS): user/rt.c user/u.h abi.h $(RUNTIME)
$(O)/sbase/%.o: ports/sbase/%.c $(wildcard ports/sbase/*.h) $(O)/sysroot/lib/libc.a
	mkdir -p $(dir $@)
	$(CC) $(UFLAGS) -Iports/sbase -w -c $< -o $@
$(O)/sbase.a: $(SBASE_OBJ)
	ar rcs $@ $^
$(SBASE_GLUE): $(O)/%.elf: ports/sbase/glue/%.c
$(filter-out $(SBASE_GLUE),$(SBASE)): $(O)/%.elf: ports/sbase/%.c
$(O)/make.elf: $(wildcard ports/sbase/make/*.c)
$(O)/sntp.elf: user/sntp.c
$(O)/stty.elf: user/stty.c
$(O)/copycat.elf: user/copycat.c
$(HOSTED): UFLAGS += -Iports/sbase -w -D_GNU_SOURCE -DNZERO=20 '-Dmakedev(a,b)=((a)<<8|(b))'
$(HOSTED): $(O)/sbase.a $(RUNTIME)
$(O)/check.elf: user/check.c $(RUNTIME)
$(O)/check.elf $(APPS) $(HOSTED):
	$(CC) $(UFLAGS) -nostdlib -no-pie -Wl,--build-id=none,--gc-sections,-s,-T,libc/src/link.ld $(filter %.c %.o,$^) $(filter %.a,$^) -lgcc -o $@
	printf '\377\002' | dd of=$@ bs=1 seek=7 conv=notrunc status=none
$(O)/kcc.elf: tools/amd64-kcc.sh ports/kcc-version.h $(wildcard ports/tinycc/*) $(RUNTIME)
	CC=$(CC) sh tools/amd64-kcc.sh
$(PORTS) $(O)/decode.o &: tools/amd64-ports.sh ports/bearssl/httpsget.c ports/bearssl/wifi.c ports/cpkg/cpkg.c ports/miniz/mz.c ports/oksh/pconfig.h ports/oksh/xii.patch ports/play/decode.c user/httpurl.h $(RUNTIME)
	CC=$(CC) sh tools/amd64-ports.sh

$(O)/firmware/stamp: tools/amd64-firmware.sh
	sh tools/amd64-firmware.sh
BOOT=$(addprefix $(O)/,mbr.img bios.img efi.img)
$(BOOT) &: tools/amd64-grub.sh | $(O)
	sh tools/amd64-grub.sh
$(O)/root.minix: $(O)/check.elf $(APPS) $(HOSTED) $(O)/kcc.elf $(PORTS) $(BOOT) $(O)/firmware/stamp dist/kernel-amd64.elf $(shell find root -type f) tools/amd64-root.py
	python3 tools/amd64-root.py $@ $(filter $(O)/%.elf,$^)
$(ISO): dist/kernel-amd64.elf kernel/grub.cfg $(O)/root.minix
	mkdir -p $(O)/iso/boot/grub
	cp $< $(O)/iso/boot/
	cp $(O)/live.minix $(O)/iso/boot/root.minix
	cp kernel/grub.cfg $(O)/iso/boot/grub/
	grub-mkrescue -o $@.new $(O)/iso
	mv $@.new $@
$(IMG): $(ISO) $(O)/root.minix
	grep -v module2 kernel/grub.cfg >$(O)/disk.cfg
	grub-mkrescue -o $@.new $(O)/iso /boot/grub/grub.cfg=$(O)/disk.cfg -appended_part_as_gpt -append_partition 4 af3dc60f838472478e793d69d8477de4 $(O)/root.minix
	mv $@.new $@

HOST_TESTS=mouseqtest touchpadtest wmfasttest vttest apextest straytest img2ppmtest minixfstest \
	mxinit73test mxprovenancetest amd64markertest amd64jobtest amd64recoverytest keepalivetest
GUEST_TESTS=amd64kerneltest amd64hardwaretest amd64recoveryguesttest amd64boot amd64fbtest amd64wmtest amd64usbtest audiotest \
	amd64installtest amd64upgradetest amd64nictest amd64wifitest amd64smptest amd64shelltest usertest callstest copycattest \
	livestest strayguesttest wmkeystest wmtermtest logintest bootkeystest amd64cpkgtest amd64powertest
hosttest: amd64
	set -e; for t in $(HOST_TESTS); do python3 tests/$$t.py; done
test: hosttest
	python3 tools/packages.py upgrade-xii
	set -e; for t in $(GUEST_TESTS); do python3 tests/$$t.py; done

SOURCES=$(shell find kernel user libc port ports vendor font tools tests screenshots root -type f -not -path '*/__pycache__/*') Makefile abi.h calls.h netabi.h .gitignore LICENSE README.md ROADMAP.md
dist/xii-source.tar.gz: $(SOURCES) | dist
	python3 tools/package.py
package: all test
	cd dist && sha256sum $(notdir $(ISO) $(IMG)) xii-source.tar.gz >SHA256SUMS
