# SPDX-License-Identifier: GPL-3.0-or-later
CC ?= cc
BYTE_OBJECT = build/bytes.o
MODULE_FLAGS = -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -nostdlib -Wl,-Bsymbolic,-z,defs,-z,noexecstack,-z,relro,-z,now,-z,nopack-relative-relocs,-z,max-page-size=4096
ifneq ($(findstring -fsanitize=,$(CFLAGS)),)
BYTE_OBJECT =
MODULE_FLAGS = -Wl,-z,defs
endif
CFLAGS ?= -O2
BASE = -std=c11 -Wall -Wextra -Werror -I Libraries/include
SRC = native/filesystems/jfs/jfs.c
HDR = $(wildcard native/filesystems/jfs/*.h)  native/filesystems/jfs/reader.h Libraries/include/infiltratr/filesystem_session_v2.h
.PHONY: all check clean
all: build/JFS.so
build/JFS.so: $(SRC) $(HDR) Makefile $(BYTE_OBJECT)
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -fPIC -fvisibility=hidden -shared $(MODULE_FLAGS) -o $@ $(SRC) $(BYTE_OBJECT)
ifeq ($(findstring -fsanitize=,$(CFLAGS)),)
	bash tests/check-single-driver.sh $@
endif
build/test_jfs: tests/test_jfs.c Libraries/tests/filesystem_reader_lifetime.h
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -o $@ $< -ldl -pthread
build/test_offline: tests/test_offline.c Makefile
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -o $@ $< -ldl
check: all build/test_jfs build/test_offline
	test "$$(nm -D --defined-only build/JFS.so | awk '{print $$3}')" = infiltrator_filesystem_api_v2
	build/test_jfs ./build/JFS.so
	@set -e; d=$$(mktemp -d); trap 'rm -rf "$$d"' EXIT; \
	for s in 512 4096; do build/test_offline ./build/JFS.so "$$d/test-$$s.img" $$s; done
clean:
	rm -rf build

# The compiler may emit block copies after whole-program optimisation.
build/bytes.o: native/bytes.c Makefile
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -fno-lto -fPIC -fvisibility=hidden -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -c $< -o $@
