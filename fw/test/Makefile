CC = cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DHOST
COMMON = ../common/crc.c ../common/cobs.c ../common/sha256.c ../common/frame.c ../common/session.c \
         ../common/flash.c ../common/slots.c ../common/prov.c ../sim/flashsim.c
BOOT = ../boot/dfu.c ../boot/bootcore.c
B = build
all: $(B)/test_common $(B)/test_boot
	$(B)/test_common
	$(B)/test_boot
$(B)/test_common: test_common.c client.c $(COMMON) | $(B)
	$(CC) $(CFLAGS) $^ -o $@
$(B)/test_boot: test_boot.c client.c $(COMMON) $(BOOT) | $(B)
	$(CC) $(CFLAGS) $^ -o $@
$(B):
	mkdir -p $@
clean:
	rm -rf $(B)
