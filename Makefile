# Builds eboot.bin (objects, link, create-fself). Run inside the uob-prx-builder container
# with OO_PS4_TOOLCHAIN set; build.sh does that and then packages on the host.
TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
INTDIR      := build/obj
ELF         := build/fpkgi-v2.elf
OELF        := build/fpkgi-v2.oelf

SRCS        := $(wildcard src/*.cpp)
OBJS        := $(patsubst src/%.cpp,$(INTDIR)/%.o,$(SRCS))

LIBS        := -lc -lkernel -lc++ -lSceUserService -lSceVideoOut -lSceAudioOut -lScePad -lSceSysmodule \
               -lSDL2 -lcurl lib/libpolarssl-o2.a -lz -lSceNet \
               -lSceSystemService

CXXFLAGS    := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -isysroot $(TOOLCHAIN) \
               -isystem $(TOOLCHAIN)/include -isystem $(TOOLCHAIN)/include/c++/v1 -std=c++11 -O2 \
               -Wall -Wno-unused-function -D__ORBIS__ -D__PS4__ -D_DEFAULT_SOURCE
# musl's malloc/stdio locks are off with libkernel threads: see src/libc_locks.cpp.
WRAPS       := --wrap=malloc --wrap=free --wrap=calloc --wrap=realloc --wrap=posix_memalign --wrap=memalign \
               --wrap=fopen --wrap=fdopen --wrap=fclose --wrap=fflush --wrap=__cxa_atexit \
               --wrap=gethostbyname --wrap=gethostbyname2 \
               --wrap=clock_gettime --wrap=select --wrap=read --wrap=close --wrap=ssl_read
LDFLAGS     := $(WRAPS) -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib $(LIBS) \
               $(TOOLCHAIN)/lib/crt1.o

all: eboot.bin

eboot.bin: $(OBJS) lib/libpolarssl-o2.a
	ld.lld $(OBJS) -o $(ELF) $(LDFLAGS)
	$(TOOLCHAIN)/bin/linux/create-fself -in=$(ELF) -out=$(OELF) --eboot "eboot.bin" --paid 0x3800000000000011

$(INTDIR)/%.o: src/%.cpp $(wildcard src/*.hpp)
	@mkdir -p $(INTDIR)
	clang++ $(CXXFLAGS) -o $@ $<

clean:
	rm -rf build eboot.bin

.PHONY: all clean
