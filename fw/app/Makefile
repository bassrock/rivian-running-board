# WT1075N application, linked for slot A and slot B. Host tests: app/test and fw/test.
PREFIX ?= $(HOME)/.local/arm-gnu-toolchain/bin/arm-none-eabi-
CC = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy
SIZE = $(PREFIX)size
NM = $(PREFIX)nm
OPENCM3 = ../libopencm3
GIT_HASH := 0x$(shell git rev-parse --short=8 HEAD 2>/dev/null || echo 0)
FW_VERSION ?= 0x010000
CFLAGS = -Os -g -std=c11 -Wall -Wextra -Werror -mcpu=cortex-m3 -mthumb -DSTM32F1 \
         -ffunction-sections -fdata-sections -fno-common -I$(OPENCM3)/include \
         -DFL_FLOOR=0x0801CC00u -DFW_VERSION=$(FW_VERSION) -DGIT_HASH=$(GIT_HASH)
LDFLAGS = -nostartfiles -Wl,--gc-sections -L../common -L$(OPENCM3)/lib -mcpu=cortex-m3 -mthumb \
          --specs=nano.specs --specs=nosys.specs
LDLIBS = -lopencm3_stm32f1
CORE = core/app.c core/config.c core/cfgstore.c core/evlog.c core/canmon.c core/relay.c core/doors.c \
       core/crc8.c core/motor.c core/timeline.c
COMMON = ../common/crc.c ../common/cobs.c ../common/sha256.c ../common/frame.c ../common/session.c \
         ../common/flash.c ../common/slots.c ../common/prov.c ../common/plat_stm32.c
SRC = hw/main.c $(CORE) $(COMMON)
HDR = $(wildcard core/*.h ../common/*.h)
B = build

all: $(B)/app_slotA.bin $(B)/app_slotB.bin

$(B)/app_slot%.elf: $(SRC) $(HDR) hw/slot_%.ld ../common/sections.ld | $(B)
	$(CC) $(CFLAGS) -DSLOT=$(if $(filter A,$*),0,1) $(LDFLAGS) -T hw/slot_$*.ld -Wl,-Map=$(B)/app_slot$*.map $(SRC) $(LDLIBS) -o $@
	@# CAN must be receive-only: no transmit code may be linked (ARCHITECTURE.md section 6)
	@if $(NM) $@ | grep -i transmit; then echo "ERROR: CAN transmit code linked into $@"; exit 1; fi
	@if grep -n -i -E "can_transmit|CAN_TSR|CAN_TIxR|TXRQ" $(SRC); then echo "ERROR: CAN transmit code in sources"; exit 1; fi

$(B)/app_slot%.bin: $(B)/app_slot%.elf mkdesc.py
	$(OBJCOPY) -O binary $< $@
	python3 mkdesc.py $@ $(if $(filter A,$*),0,1)
	@$(SIZE) $<

$(B):
	mkdir -p $@
clean:
	rm -rf $(B)
.PHONY: all clean
.PRECIOUS: $(B)/app_slot%.elf
