# Ola: the AI assistant mini app (CATEGORY gde, opens over a paused game).
# Needs OO_PS4_TOOLCHAIN, LLAMA_SRC and LLAMA_BUILD (see .github/workflows/brain.yml).

TITLE       := Ola
VERSION     := 0.10
TITLE_ID    := OLAL00010
CONTENT_ID  := IV0000-OLAL00010_00-OLAASSISTANT0000

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
INTDIR      := build
SHARED      := ../brain/source
JBC         := third_party/libjbc
WHISPER     := third_party/whisper
LIBMODULES  := $(wildcard sce_module/*)
ABOUT       := $(wildcard sce_sys/about/right.sprx)
ASSETS      := assets/fonts/NotoSans-Regular.ttf assets/knowledge/ps4.txt
ASSETS      += $(wildcard pro/OlaPro.pkg)
ifeq ($(WITH_MODELS),1)
ASSETS      += $(wildcard models/*.gguf) $(wildcard models/ggml-*.bin)
endif

CC          := clang
CXX         := clang++
LD          := ld.lld --error-limit=0
CDIR        := linux
PKGTOOL     := $(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core

COMMON      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -O2 -Wall \
               -march=btver2 -mtune=btver2 -nostdlibinc -isystem $(TOOLCHAIN)/include \
               -D__PS4__=1 -D__ORBIS__=1 -D_BSD_SOURCE -D_DEFAULT_SOURCE -D_GNU_SOURCE -isystem ../brain/compat_include \
               -include $(SHARED)/ps4_compat.h
CFLAGS      := $(COMMON)
CXXFLAGS    := $(EXTRA) -nostdinc++ -isystem $(TOOLCHAIN)/include/c++/v1 $(COMMON) -std=c++17 -fexceptions -fcxx-exceptions \
               -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -I$(LLAMA_SRC)/tools/mtmd -I$(JBC) \
               -I$(WHISPER)/include -DWHISPER_VERSION=\"ola\"

LLAMA_LIBS  := $(shell find $(LLAMA_BUILD) -name 'libmtmd.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libllama.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libggml.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libggml-cpu.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libggml-base.a' | head -1) \
               $(shell find $(LLAMA_BUILD) -name 'libvendor-hash.a' | head -1)

LIBS        := -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lc -lkernel -lc++ -lSceSystemService -lSceVideoOut -lSceGnmDriver \
               -lScePad -lSceUserService -lSceSysmodule -lSceNet
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib

OBJS        := $(INTDIR)/main.o $(INTDIR)/gfx.o $(INTDIR)/ai.o $(INTDIR)/pro_switch.o $(INTDIR)/dmem_arena.o $(INTDIR)/ps4_compat.o \
               $(INTDIR)/jbc_jailbreak.o $(INTDIR)/jbc_kernelrw.o $(INTDIR)/jbc_utils.o \
               $(INTDIR)/voice.o $(INTDIR)/whisper.o $(INTDIR)/whisper-aneforge.o $(INTDIR)/web.o

all: $(CONTENT_ID).pkg

$(INTDIR):
	mkdir -p $(INTDIR)

$(INTDIR)/%.o: source/%.cpp source/gfx.h source/ai.h source/pro_switch.h source/voice.h source/web.h source/third_party/stb_truetype.h | $(INTDIR)
	$(CXX) $(CXXFLAGS) -o $@ $<

# whisper.cpp (speech to text for voice input), on llama.cpp's ggml; checked out by the workflow
$(INTDIR)/whisper.o: $(WHISPER)/src/whisper.cpp | $(INTDIR)
	$(CXX) $(CXXFLAGS) -w -o $@ $<
$(INTDIR)/whisper-aneforge.o: $(WHISPER)/src/aneforge/whisper-aneforge.cpp | $(INTDIR)
	$(CXX) $(CXXFLAGS) -w -o $@ $<

# libjbc (sandbox escape and credentials, as Nova Vault uses it), checked out by the workflow
$(INTDIR)/jbc_%.o: $(JBC)/%.c | $(INTDIR)
	$(CC) --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -O2 -nostdlib -ffreestanding -mno-red-zone \
	      -isystem $(TOOLCHAIN)/include -I$(JBC) -o $@ $<

$(INTDIR)/%.o: $(SHARED)/%.c | $(INTDIR)
	$(CC) $(CFLAGS) -o $@ $<

eboot.bin: $(OBJS)
	$(LD) $(OBJS) --start-group $(LLAMA_LIBS) --end-group -o $(INTDIR)/ola.elf $(LDFLAGS) $(LIBS) $(TOOLCHAIN)/lib/crt1.o
	$(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(INTDIR)/ola.elf -out=$(INTDIR)/ola.oelf --eboot "eboot.bin" --paid 0x3800000000000011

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

pkg.gp4: eboot.bin sce_sys/param.sfo sce_sys/icon0.png $(ASSETS) $(ABOUT) $(LIBMODULES)
	python3 ../tools/make_gp4.py $@ $(CONTENT_ID) $^

$(CONTENT_ID).pkg: pkg.gp4
	$(PKGTOOL) pkg_build $< .

clean:
	rm -rf $(INTDIR) eboot.bin pkg.gp4 sce_sys/param.sfo $(CONTENT_ID).pkg
