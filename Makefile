CLANG := clang
LD := ld.lld
NASM := nasm
AR := llvm-ar
OBJCOPY := llvm-objcopy
KERNEL_CFLAGS := -target x86_64-elf -std=c11 -ffreestanding -fno-stack-protector -mno-red-zone -fno-pic -fno-pie -fno-omit-frame-pointer -mno-mmx -mno-sse -mno-sse2 -mcmodel=small -Wall -Wextra -Wno-unused-parameter -O2 -Ikernel/include
USER_CFLAGS := -target x86_64-elf -std=c11 -mcmodel=large -ffreestanding -fno-stack-protector -mno-red-zone -fno-pic -fno-pie -Wall -Wextra -Wno-unused-parameter -O2 -Iuserland/libc/include
KERNEL_C := $(shell find kernel fonts -name '*.c')
KERNEL_S := $(shell find kernel -name '*.S')
KERNEL_OBJ := $(patsubst %.c,build/%.o,$(KERNEL_C)) $(patsubst %.S,build/%.o,$(KERNEL_S))
LIBC_C := $(shell find userland/libc/src -name '*.c')
LIBC_OBJ := $(patsubst %.c,build/%.o,$(LIBC_C))
MBEDTLS_C := $(wildcard userland/mbedtls/library/*.c)
MBEDTLS_OBJ := $(patsubst %.c,build/%.o,$(MBEDTLS_C))
MBEDTLS_HEADERS := $(shell find userland/mbedtls/include -name '*.h') userland/mbedtls/configs/japos_config.h
MBEDTLS_CFLAGS := $(USER_CFLAGS) -Os -ffunction-sections -fdata-sections -Iuserland/mbedtls/include -Iuserland/mbedtls/library -Iuserland/mbedtls/configs -DMBEDTLS_CONFIG_FILE='"japos_config.h"'
TLS_CFLAGS := $(USER_CFLAGS) -Iuserland/tls -Iuserland/mbedtls/include -Iuserland/mbedtls/configs -DMBEDTLS_CONFIG_FILE='"japos_config.h"'
CHIBICC_C := $(wildcard userland/chibicc/*.c)
CHIBICC_OBJ := $(patsubst %.c,build/%.o,$(CHIBICC_C))
CHIBICC_HEADERS := userland/chibicc/chibicc.h $(wildcard userland/chibicc/include/*.h)
CHIBICC_CFLAGS := $(USER_CFLAGS) -Wno-switch -Wno-sign-compare -Wno-missing-field-initializers
UTIL_SRC := $(wildcard userland/utils/*.c)
UTIL_BIN := $(patsubst userland/utils/%.c,build/bin/%,$(UTIL_SRC))
APP_SRC := $(wildcard userland/apps/*.c)
APP_BIN := $(patsubst userland/apps/%.c,build/apps/%,$(APP_SRC))
UI_C := $(wildcard userland/ui/*.c)
UI_OBJ := $(patsubst %.c,build/%.o,$(UI_C))
UI_CFLAGS := $(USER_CFLAGS) -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-sign-compare -Wno-missing-field-initializers -Wno-implicit-fallthrough
LIBGUI := $(if $(wildcard userland/gui/gui.c),build/libgui.a)
TINYGL_C := $(filter-out userland/tinygl/src/glx.c userland/tinygl/src/nglx.c,$(wildcard userland/tinygl/src/*.c))
TINYGL_OBJ := $(patsubst %.c,build/%.o,$(TINYGL_C))
TINYGL_HEADERS := $(wildcard userland/tinygl/include/GL/*.h) $(wildcard userland/tinygl/src/*.h)
TINYGL_CFLAGS := $(USER_CFLAGS) -ffile-prefix-map=userland/tinygl= -Iuserland/tinygl/include -Iuserland/tinygl/src -DBYTE_ORDER=1234 -DLITTLE_ENDIAN=1234 -DBIG_ENDIAN=4321 -Wno-sign-compare -Wno-unused-but-set-variable -Wno-missing-field-initializers -Wno-implicit-fallthrough
DRIVER_SRC := $(wildcard userland/drivers/*.c)
DRIVER_ELF := $(patsubst userland/drivers/%.c,build/drivers/%.elf,$(DRIVER_SRC))
MODULES := $(patsubst userland/drivers/%.c,build/modules/%.jmod,$(DRIVER_SRC))
SHARE_FILES := $(wildcard share/icons/* share/wallpapers/* share/applications/* share/browser/* docs/handbook/*.md etc/ui.conf etc/japos.conf)
USER_BIN := build/bin/init build/bin/shell build/bin/edit build/bin/ui build/bin/chibicc build/bin/as build/bin/ld $(UTIL_BIN) $(APP_BIN)
KERNEL_HEADERS := $(wildcard kernel/include/*.h)
LIBC_HEADERS := $(shell find userland/libc/include -name '*.h')
QEMU_NET := -netdev user,id=net0 -device e1000,netdev=net0,mac=52:54:00:12:34:56
QEMU_CPU := -cpu qemu64,+rdrand,+rdseed

.PHONY: all kernel userland initrd iso modules run run-disk clean placeholders
all: iso
kernel: build/japos.elf
userland: $(USER_BIN)
initrd: build/initrd.tar
iso: build/japos.iso
modules: $(MODULES)
placeholders:
	python3 tools/make_placeholders.py

build/japos.elf: $(KERNEL_OBJ) linker.ld
	@mkdir -p $(dir $@)
	$(LD) -T linker.ld -o $@ $(KERNEL_OBJ)

build/kernel/%.o: kernel/%.c $(KERNEL_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(KERNEL_CFLAGS) -c $< -o $@

build/fonts/%.o: fonts/%.c $(KERNEL_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(KERNEL_CFLAGS) -c $< -o $@

build/kernel/%.o: kernel/%.S
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

build/userland/libc/src/%.o: userland/libc/src/%.c $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(USER_CFLAGS) -c $< -o $@

build/crt0.o: userland/libc/src/crt0.S
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

build/libc.a: $(LIBC_OBJ)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $(LIBC_OBJ)

build/userland/mbedtls/library/%.o: userland/mbedtls/library/%.c $(MBEDTLS_HEADERS) $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(MBEDTLS_CFLAGS) -c $< -o $@

build/libmbedtls.a: $(MBEDTLS_OBJ)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $(MBEDTLS_OBJ)

build/tls/japos_tls.o: userland/tls/japos_tls.c userland/tls/japos_tls.h $(MBEDTLS_HEADERS) $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(TLS_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

build/userland/chibicc/%.o: userland/chibicc/%.c $(CHIBICC_HEADERS) $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(CHIBICC_CFLAGS) -c $< -o $@

build/bin/chibicc: $(CHIBICC_OBJ) build/crt0.o build/libc.a userland/linker.ld
	@mkdir -p $(dir $@)
	$(LD) -T userland/linker.ld -o $@ build/crt0.o $(CHIBICC_OBJ) build/libc.a

build/bin/as: userland/toolchain/as.c build/crt0.o build/libc.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/toolchain
	$(CLANG) $(USER_CFLAGS) -c $< -o build/toolchain/as.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/toolchain/as.o build/libc.a

build/bin/ld: userland/toolchain/ld.c build/crt0.o build/libc.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/toolchain
	$(CLANG) $(USER_CFLAGS) -c $< -o build/toolchain/ld.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/toolchain/ld.o build/libc.a

build/bin/init: userland/init/init.c build/crt0.o build/libc.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(USER_CFLAGS) -c $< -o build/init.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/init.o build/libc.a

build/bin/shell: userland/shell/shell.c build/crt0.o build/libc.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(USER_CFLAGS) -c $< -o build/shell.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/shell.o build/libc.a

build/bin/edit: userland/editor/editor.c build/crt0.o build/libc.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(USER_CFLAGS) -c $< -o build/editor.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/editor.o build/libc.a

build/bin/wget: userland/utils/wget.c build/crt0.o build/libc.a build/libmbedtls.a build/tls/japos_tls.o userland/linker.ld userland/tls/japos_tls.h $(LIBC_HEADERS) $(MBEDTLS_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(TLS_CFLAGS) -ffunction-sections -fdata-sections -c $< -o build/utils/wget.o
	$(LD) -T userland/linker.ld --gc-sections -o $@ build/crt0.o build/utils/wget.o build/tls/japos_tls.o build/libmbedtls.a build/libc.a

build/bin/pkg: userland/utils/pkg.c build/crt0.o build/libc.a build/libmbedtls.a build/tls/japos_tls.o userland/linker.ld userland/tls/japos_tls.h $(LIBC_HEADERS) $(MBEDTLS_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(TLS_CFLAGS) -ffunction-sections -fdata-sections -c $< -o build/utils/pkg.o
	$(LD) -T userland/linker.ld --gc-sections -o $@ build/crt0.o build/utils/pkg.o build/tls/japos_tls.o build/libmbedtls.a build/libc.a

build/bin/nc: userland/utils/nc.c build/crt0.o build/libc.a build/libmbedtls.a build/tls/japos_tls.o userland/linker.ld userland/tls/japos_tls.h $(LIBC_HEADERS) $(MBEDTLS_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(TLS_CFLAGS) -ffunction-sections -fdata-sections -c $< -o build/utils/nc.o
	$(LD) -T userland/linker.ld --gc-sections -o $@ build/crt0.o build/utils/nc.o build/tls/japos_tls.o build/libmbedtls.a build/libc.a

build/userland/ui/%.o: userland/ui/%.c userland/gui/gui_protocol.h userland/stb/stb_image.h $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(UI_CFLAGS) -c $< -o $@

build/bin/ui: $(UI_OBJ) build/crt0.o build/libc.a userland/linker.ld
	@mkdir -p $(dir $@)
	$(LD) -T userland/linker.ld -o $@ build/crt0.o $(UI_OBJ) build/libc.a

build/userland/gui/gui.o: userland/gui/gui.c userland/gui/gui_protocol.h userland/stb/stb_image.h $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(UI_CFLAGS) -c $< -o $@

build/userland/gui/gui_tgl.o: userland/gui/gui_tgl.c $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(USER_CFLAGS) -c $< -o $@

build/libgui.a: build/userland/gui/gui.o build/userland/gui/gui_tgl.o
	@mkdir -p $(dir $@)
	$(AR) rcs $@ build/userland/gui/gui.o build/userland/gui/gui_tgl.o

build/userland/tinygl/src/%.o: userland/tinygl/src/%.c $(TINYGL_HEADERS) $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(TINYGL_CFLAGS) -c $< -o $@

build/userland/tinygl/glue/japos_tgl.o: userland/tinygl/glue/japos_tgl.c $(TINYGL_HEADERS) $(LIBC_HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(TINYGL_CFLAGS) -c $< -o $@

build/libTinyGL.a: $(TINYGL_OBJ) build/userland/tinygl/glue/japos_tgl.o
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $(TINYGL_OBJ) build/userland/tinygl/glue/japos_tgl.o

build/bin/gldemo: userland/utils/gldemo.c build/crt0.o build/libc.a build/libgui.a build/libTinyGL.a userland/linker.ld $(LIBC_HEADERS) $(TINYGL_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(USER_CFLAGS) -Iuserland/tinygl/include -c $< -o build/utils/gldemo.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/utils/gldemo.o build/libgui.a build/libTinyGL.a build/libc.a

build/libjmod.a: userland/jmod/libjmod.c userland/jmod/jmod_names.c userland/libc/include/sys/jmod.h $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/jmod
	$(CLANG) $(USER_CFLAGS) -c userland/jmod/libjmod.c -o build/jmod/libjmod.o
	$(CLANG) $(USER_CFLAGS) -c userland/jmod/jmod_names.c -o build/jmod/jmod_names.o
	$(AR) rcs $@ build/jmod/libjmod.o build/jmod/jmod_names.o

build/bin/modctl: userland/utils/modctl.c build/crt0.o build/libc.a build/libjmod.a userland/linker.ld userland/libc/include/sys/jmod.h $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(USER_CFLAGS) -c $< -o build/utils/modctl.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/utils/modctl.o build/jmod/jmod_names.o build/libc.a

build/drivers/%.elf: userland/drivers/%.c build/crt0.o build/libc.a build/libjmod.a userland/linker.ld userland/libc/include/sys/jmod.h $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/drivers-obj
	$(CLANG) $(USER_CFLAGS) -c $< -o build/drivers-obj/$*.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/drivers-obj/$*.o build/libjmod.a build/libc.a

build/modules/%.jmod: build/drivers/%.elf userland/drivers/%.jmodinfo tools/mkjmod.py
	@mkdir -p $(dir $@)
	python3 tools/mkjmod.py userland/drivers/$*.jmodinfo $< $@

build/bin/guidemo: userland/utils/guidemo.c build/crt0.o build/libc.a build/libgui.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(USER_CFLAGS) -c $< -o build/utils/guidemo.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/utils/guidemo.o build/libgui.a build/libc.a

build/bin/guibench: userland/utils/guibench.c build/crt0.o build/libc.a build/libgui.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(USER_CFLAGS) -c $< -o build/utils/guibench.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/utils/guibench.o build/libgui.a build/libc.a

build/apps/%: userland/apps/%.c build/crt0.o build/libc.a build/libgui.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/apps-obj
	$(CLANG) $(USER_CFLAGS) -c $< -o build/apps-obj/$*.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/apps-obj/$*.o build/libgui.a build/libc.a

build/bin/%: userland/utils/%.c build/crt0.o build/libc.a userland/linker.ld $(LIBC_HEADERS)
	@mkdir -p $(dir $@) build/utils
	$(CLANG) $(USER_CFLAGS) -c $< -o build/utils/$*.o
	$(LD) -T userland/linker.ld -o $@ build/crt0.o build/utils/$*.o build/libc.a

build/initrd.tar: $(USER_BIN) build/crt0.o build/libc.a $(LIBGUI) build/libTinyGL.a build/libjmod.a $(MODULES) $(TINYGL_HEADERS) mkinitrd.sh $(wildcard etc/japos.conf) etc/passwd etc/group etc/motd etc/issue etc/rc etc/resolv.conf etc/hosts etc/pkg.conf etc/ssl/certs/ca-certificates.crt $(LIBC_HEADERS) $(CHIBICC_HEADERS) $(SHARE_FILES)
	sh ./mkinitrd.sh

build/japos.iso: build/japos.elf build/initrd.tar iso/boot/grub/grub.cfg
	@mkdir -p iso/boot
	cp build/japos.elf iso/boot/japos.elf
	cp build/initrd.tar iso/boot/initrd.tar
	grub-mkrescue -o $@ iso

run: build/japos.iso
	qemu-system-x86_64 -m 256M $(QEMU_CPU) -cdrom build/japos.iso -serial stdio -display none $(QEMU_NET)

run-disk: build/japos.iso build/disk.img
	qemu-system-x86_64 -m 256M $(QEMU_CPU) -cdrom build/japos.iso -serial stdio -display none -drive file=build/disk.img,format=raw,if=none,id=disk0 -device ahci,id=ahci0 -device ide-hd,drive=disk0,bus=ahci0.0 $(QEMU_NET)

build/disk.img:
	@mkdir -p build
	dd if=/dev/zero of=$@ bs=1M count=64 status=none
	mke2fs -q -t ext2 -b 1024 -F $@

clean:
	rm -rf build iso/boot/japos.elf iso/boot/initrd.tar
