CROSS   ?= arm-linux-gnueabi-
CC      := $(CROSS)gcc
LD      := $(CROSS)ld
OBJCOPY := $(CROSS)objcopy
NM      := $(CROSS)nm

CFLAGS  := -march=armv7-a -marm -O2 -Wall -Wextra -ffreestanding -nostdlib \
           -nostartfiles -fno-builtin -fno-pic -fno-stack-protector \
           -mno-unaligned-access -fno-exceptions -fno-asynchronous-unwind-tables
LDFLAGS := -T link.ld --gc-sections -nostdlib

OUT_HDR := ../../Drivers/SdhciMMCHSDxe/Cpu1TracePayload.h

all: $(OUT_HDR)

start.o: start.S
	$(CC) $(CFLAGS) -c $< -o $@

cpu1_trace.o: cpu1_trace.c
	$(CC) $(CFLAGS) -c $< -o $@

cpu1_trace.elf: start.o cpu1_trace.o link.ld
	$(LD) $(LDFLAGS) start.o cpu1_trace.o -o $@
	@echo "=== Checking undefined symbols (must be empty) ==="
	@test -z "$$($(NM) -u $@)"

cpu1_trace.bin: cpu1_trace.elf
	$(OBJCOPY) -O binary $< $@
	@ls -lh $@

$(OUT_HDR): cpu1_trace.bin
	python3 -c 'import pathlib; d=pathlib.Path("cpu1_trace.bin").read_bytes(); \
	lines=["/* Auto-generated from Tools/Cpu1Trace/cpu1_trace.bin (linked @ 0x80100000) */", \
	"#ifndef _CPU1_TRACE_PAYLOAD_H_", "#define _CPU1_TRACE_PAYLOAD_H_", \
	f"STATIC CONST UINT8 mCpu1TracePayload[{len(d)}] = {{"]; \
	lines+=[ "  " + ", ".join(f"0x{b:02X}" for b in d[i:i+12]) + "," for i in range(0,len(d),12) ]; \
	lines+=["};", "#endif"]; \
	pathlib.Path("$(OUT_HDR)").write_text("\n".join(lines)+"\n")'

clean:
	rm -f start.o cpu1_trace.o cpu1_trace.elf cpu1_trace.bin

.PHONY: all clean
