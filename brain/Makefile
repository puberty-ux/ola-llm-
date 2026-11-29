# Ola Vision Test (brain test 1.1): a mini app (CATEGORY gde) that runs llama.cpp + mtmd on the PS4 CPU.
# Needs OO_PS4_TOOLCHAIN, LLAMA_SRC (llama.cpp source) and LLAMA_BUILD (its static libs, built
# with cmake/openorbis.cmake). See .github/workflows/brain.yml.

TITLE       := Ola Vision Test
VERSION     := 1.10
TITLE_ID    := OLAL00003
CONTENT_ID  := IV0000-OLAL00003_00-OLABRAINTEST0000

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
INTDIR      := build
LIBMODULES  := $(wildcard sce_module/*)
ABOUT       := $(wildcard sce_sys/about/right.sprx)

CC          := clang
CXX         := clang++
LD          := ld.lld --error-limit=0
CDIR        := linux
PKGTOOL     := $(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core

COMMON      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -O2 -Wall \
               -march=btver2 -mtune=btver2 -nostdlibinc -isystem $(TOOLCHAIN)/include \
               -D__PS4__=1 -D__ORBIS__=1 -D_BSD_SOURCE -D_DEFAULT_SOURCE -D_GNU_SOURCE -isystem compat_include \
               -include source/ps4_compat.h
CFLAGS      := $(COMMON)
CXXFLAGS    := -nostdinc++ -isystem $(TOOLCHAIN)/include/c++/v1 $(COMMON) -std=c++17 -fexceptions -fcxx-exceptions \
               -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -I$(LLAMA_SRC)/tools/mtmd

LLAMA_LIBS  := $(shell find $(LLAMA_BUILD) -name 'libmtmd.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libllama.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libggml.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libggml-cpu.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libggml-base.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libvendor-hash.a' | head -1)

LIBS        := -lc -lkernel -lc++ -lSceSystemService
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib

OBJS        := $(INTDIR)/main.o $(INTDIR)/dmem_arena.o $(INTDIR)/ps4_compat.o

all: $(CONTENT_ID).pkg

$(INTDIR):
	mkdir -p $(INTDIR)

$(INTDIR)/main.o: source/main.cpp | $(INTDIR)
	$(CXX) $(CXXFLAGS) -o $@ $<

$(INTDIR)/%.o: source/%.c | $(INTDIR)
	$(CC) $(CFLAGS) -o $@ $<

eboot.bin: $(OBJS)
	$(LD) $(OBJS) --start-group $(LLAMA_LIBS) --end-group -o $(INTDIR)/brain.elf $(LDFLAGS) $(LIBS) $(TOOLCHAIN)/lib/crt1.o
	$(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(INTDIR)/brain.elf -out=$(INTDIR)/brain.oelf --eboot "eboot.bin" --paid 0x3800000000000011

sce_sys/param.sfo: Makefile
	$(PKGTOOL) sfo_new $@
	$(PKGTOOL) sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 0
	$(PKGTOOL) sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)'
	$(PKGTOOL) sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value 18
	$(PKGTOOL) sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value 'gde'
	$(PKGTOOL) sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)'
	$(PKGTOOL) sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
	$(PKGTOOL) sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value 0
	$(PKGTOOL) sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)'
	$(PKGTOOL) sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)'
	$(PKGTOOL) sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)'

pkg.gp4: eboot.bin sce_sys/param.sfo sce_sys/icon0.png $(ABOUT) $(LIBMODULES)
	$(TOOLCHAIN)/bin/$(CDIR)/create-gp4 -out $@ --content-id=$(CONTENT_ID) --files "$^"

$(CONTENT_ID).pkg: pkg.gp4
	$(PKGTOOL) pkg_build $< .

clean:
	rm -rf $(INTDIR) eboot.bin pkg.gp4 sce_sys/param.sfo $(CONTENT_ID).pkg
