# M1 bring-up image for WT1075N (GD32F103), linked at 0x08000000
PREFIX ?= $(HOME)/.local/arm-gnu-toolchain/bin/arm-none-eabi-
CC = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy
SIZE = $(PREFIX)size
OPENCM3 = ../libopencm3
CFLAGS = -Os -g -std=c11 -Wall -Wextra -Werror -mcpu=cortex-m3 -mthumb -DSTM32F1 \
         -ffunction-sections -fdata-sections -I$(OPENCM3)/include
LDFLAGS = -nostartfiles -Wl,--gc-sections -T bringup.ld -L$(OPENCM3)/lib \
          -mcpu=cortex-m3 -mthumb --specs=nano.specs --specs=nosys.specs
LDLIBS = -lopencm3_stm32f1
build/bringup.bin: build/bringup.elf
	$(OBJCOPY) -O binary $< $@
	$(SIZE) $<
build/bringup.elf: main.c bringup.ld
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) main.c $(LDLIBS) -o $@
build/bringup-bench-ack.bin: main.c bringup.ld
	@mkdir -p build
	$(CC) $(CFLAGS) -DBENCH_ACK $(LDFLAGS) main.c $(LDLIBS) -o build/bringup-bench-ack.elf
	$(OBJCOPY) -O binary build/bringup-bench-ack.elf $@
clean:
	rm -rf build
