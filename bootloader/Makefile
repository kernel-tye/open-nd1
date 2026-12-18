PREFIX = arm-none-eabi-
CC = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy
SIZE = $(PREFIX)size

CFLAGS = -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard \
         -Os -Wall -Wextra -ffunction-sections -fdata-sections -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib
LDFLAGS = -T linker.ld -Wl,--gc-sections -nostdlib

all: bootloader.bin

bootloader.elf: ../firmware/startup.s boot_main.c ../firmware/usb_cdc.c ../firmware/usb_cdc.h ../firmware/at32f403a.h ../firmware/font5x7.h linker.ld
	$(CC) $(CFLAGS) -I../firmware $(LDFLAGS) ../firmware/startup.s boot_main.c ../firmware/usb_cdc.c -o $@
	$(SIZE) $@

bootloader.bin: bootloader.elf
	$(OBJCOPY) -O binary $< $@

clean:
	rm -f bootloader.elf bootloader.bin
