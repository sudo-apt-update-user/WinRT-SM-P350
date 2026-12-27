CROSS_COMPILE ?= arm-linux-gnueabi-
CC := $(CROSS_COMPILE)gcc
OBJCOPY := $(CROSS_COMPILE)objcopy

UEFI_BASE ?= 0x80200000
UEFI_SIZE ?= 0x00200000

all: BootShim.bin

BootShim.elf: BootShim.S
	$(CC) -nostdlib -nostdinc -fPIC -march=armv7-a -marm \
		-DUEFI_BASE=$(UEFI_BASE) -DUEFI_SIZE=$(UEFI_SIZE) \
		-Wl,-Ttext=0x80008000 -Wl,--build-id=none \
		BootShim.S -o BootShim.elf

BootShim.bin: BootShim.elf
	$(OBJCOPY) -O binary BootShim.elf BootShim.bin

clean:
	rm -f BootShim.elf BootShim.bin

.PHONY: all clean
