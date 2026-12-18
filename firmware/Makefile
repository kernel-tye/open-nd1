PREFIX = arm-none-eabi-
CC = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy
SIZE = $(PREFIX)size

CFLAGS = -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard \
         -O2 -Wall -Wextra -ffunction-sections -fdata-sections -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib
LDFLAGS = -T linker.ld -Wl,--gc-sections -nostdlib

all: opennd1.bin

opennd1.elf: startup.s main.c usb_cdc.c usb_msc.c usb_cdc.h usb_msc.h rad_log.h at32f403a.h hd_fonts.h dahai_splash.h ext_flash.h linker.ld
	$(CC) $(CFLAGS) $(LDFLAGS) startup.s main.c usb_cdc.c usb_msc.c -o $@
	$(SIZE) $@

opennd1.bin: opennd1.elf
	$(OBJCOPY) -O binary $< $@

clean:
	rm -f opennd1.elf opennd1.bin
