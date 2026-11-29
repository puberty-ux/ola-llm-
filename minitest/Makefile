# Ola Mini Test: a mini app (CATEGORY gde) that measures memory and CPU while a game is paused.
# Needs OO_PS4_TOOLCHAIN (see .github/workflows/build.yml).

TITLE       := Ola Mini Test
VERSION     := 1.00
TITLE_ID    := OLAL00002
CONTENT_ID  := IV0000-OLAL00002_00-OLAMINITEST00000


LIBS        := -lc -lkernel -lSceSystemService

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
INTDIR      := build
LIBMODULES  := $(wildcard sce_module/*)
ABOUT       := $(wildcard sce_sys/about/right.sprx)

CC          := clang
LD          := ld.lld
CDIR        := linux
PKGTOOL     := $(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core

CFLAGS      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -Wall -O2 \
               -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include -I$(INTDIR)
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib $(LIBS) $(TOOLCHAIN)/lib/crt1.o

all: $(CONTENT_ID).pkg

$(INTDIR):
	mkdir -p $(INTDIR)

$(INTDIR)/main.o: source/main.c | $(INTDIR)
	$(CC) $(CFLAGS) -o $@ $<

eboot.bin: $(INTDIR)/main.o
	$(LD) $(INTDIR)/main.o -o $(INTDIR)/installer.elf $(LDFLAGS)
	$(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(INTDIR)/installer.elf -out=$(INTDIR)/installer.oelf --eboot "eboot.bin" --paid 0x3800000000000011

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
