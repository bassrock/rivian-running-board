CC = cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DHOST
COMMON = ../common/crc.c ../common/cobs.c ../common/sha256.c ../common/frame.c ../common/session.c \
         ../common/flash.c ../common/slots.c ../common/prov.c ../sim/flashsim.c
BOOT = ../boot/dfu.c ../boot/bootcore.c
APP = ../app/core/app.c ../app/core/config.c ../app/core/cfgstore.c ../app/core/evlog.c ../app/core/canmon.c \
      ../app/core/relay.c ../app/core/doors.c ../app/core/crc8.c ../app/core/motor.c ../app/core/timeline.c ../sim/hwhost.c
B = build
all: $(B)/test_common $(B)/test_boot $(B)/test_app $(B)/tools_default_cfg.bin
	$(B)/test_common
	$(B)/test_boot
	$(B)/test_app $(B)/tools_default_cfg.bin
$(B)/test_app: test_app.c client.c $(COMMON) $(APP) | $(B)
	$(CC) $(CFLAGS) $^ -o $@
$(B)/tools_default_cfg.bin: ../../tools/wtimage.py | $(B)
	cd ../../tools && python3 -c "import wtimage,sys; sys.stdout.buffer.write(wtimage.build_config())" > $(CURDIR)/$@
$(B)/test_common: test_common.c client.c $(COMMON) | $(B)
	$(CC) $(CFLAGS) $^ -o $@
$(B)/test_boot: test_boot.c client.c $(COMMON) $(BOOT) | $(B)
	$(CC) $(CFLAGS) $^ -o $@
$(B):
	mkdir -p $@
clean:
	rm -rf $(B)
