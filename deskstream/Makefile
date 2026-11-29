# Cross-build for the phone (arm64, Ubuntu Touch 24.04) with the Android
# clang from the port's workdir and the sysroot made by tools/mksysroot.py.
TOP ?= $(abspath ..)
CLANG ?= $(TOP)/oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin/clang
SYSROOT ?= $(TOP)/sysroot

CC := $(CLANG) --target=aarch64-linux-gnu --sysroot=$(SYSROOT)
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -Wno-unused-parameter -std=gnu11 -mcpu=cortex-a77
CPPFLAGS += -I$(SYSROOT)/usr/include/dbus-1.0 -I$(SYSROOT)/usr/lib/aarch64-linux-gnu/dbus-1.0/include
LDFLAGS += -fuse-ld=lld
MIR_CPPFLAGS := $(addprefix -I$(SYSROOT)/usr/include/,mir1client mir1core mir1common mir1cookie)

PROGS := deskstream deskctl
# Probes from the first scheme (desktop as a Mir virtual output of the
# phone's shell); not part of the product.
LEGACY := encode-test capture-probe convert-bench pointer-test

all: $(PROGS)
legacy: $(LEGACY)
$(LEGACY): LDLIBS += -lmir1client
mircap.o encode-test.o capture-probe.o convert-bench.o: CPPFLAGS += $(MIR_CPPFLAGS)

deskstream: deskstream.o server.o pairing.o usbmode.o dshell.o power.o convert.o venc.o
deskstream: LDLIBS += -lssl -lcrypto -ldbus-1
encode-test: encode-test.o convert.o mircap.o venc.o
capture-probe: capture-probe.o
pointer-test: pointer-test.o input.o
deskctl: deskctl.o dshell.o
convert-bench: convert-bench.o convert.o mircap.o venc.o

%: %.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c $(wildcard *.h)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

clean:
	rm -f *.o $(PROGS) $(LEGACY)

.PHONY: all legacy clean
