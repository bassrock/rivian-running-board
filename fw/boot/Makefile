# WT1075N bootloader, HSI 8 MHz, pages 0-11 (12 KB)
PREFIX ?= $(HOME)/.local/arm-gnu-toolchain/bin/arm-none-eabi-
CC = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy
SIZE = $(PREFIX)size
OPENCM3 = ../libopencm3
GIT_HASH := 0x$(shell git rev-parse --short=8 HEAD 2>/dev/null || echo 0)
BOOT_VERSION ?= 0x010000
CFLAGS = -Os -g -std=c11 -Wall -Wextra -Werror -mcpu=cortex-m3 -mthumb -DSTM32F1 \
         -ffunction-sections -fdata-sections -fno-common -I$(OPENCM3)/include \
         -DFL_FLOOR=0x08003400u -DBOOT_VERSION=$(BOOT_VERSION) -DGIT_HASH=$(GIT_HASH)
LDFLAGS = -nostartfiles -Wl,--gc-sections -T boot.ld -L../common -L$(OPENCM3)/lib -mcpu=cortex-m3 -mthumb \
          --specs=nano.specs --specs=nosys.specs -Wl,-Map=build/boot.map
LDLIBS = -lopencm3_stm32f1
SRC = main.c bootcore.c dfu.c ../common/crc.c ../common/cobs.c ../common/sha256.c ../common/frame.c \
      ../common/session.c ../common/flash.c ../common/slots.c ../common/prov.c ../common/plat_stm32.c
B = build
$(B)/boot.bin: $(B)/boot.elf
	$(OBJCOPY) -O binary $< $@
	@$(SIZE) $<
	@sz=$$(wc -c < $@); echo "bootloader: $$sz bytes of 12288"; [ $$sz -le 12288 ] || { echo "bootloader too big"; exit 1; }
$(B)/boot.elf: $(SRC) boot.ld $(wildcard *.h ../common/*.h) | $(B)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SRC) $(LDLIBS) -o $@
$(B):
	mkdir -p $@
clean:
	rm -rf $(B)
.PHONY: clean
