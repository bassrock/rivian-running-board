# Host simulator (fw/sim/README.md) and its integration test against tools/wtctl.
CC = cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -O1 -g -DHOST
SRC = sim.c flashsim.c hwhost.c \
      ../app/core/app.c ../app/core/config.c ../app/core/cfgstore.c ../app/core/evlog.c ../app/core/canmon.c \
      ../app/core/relay.c ../app/core/doors.c ../app/core/crc8.c ../app/core/motor.c ../app/core/timeline.c \
      ../boot/dfu.c ../boot/bootcore.c \
      ../common/crc.c ../common/cobs.c ../common/sha256.c ../common/frame.c ../common/session.c \
      ../common/flash.c ../common/slots.c ../common/prov.c
B = build
all: $(B)/wtsim
$(B)/wtsim: $(SRC) $(wildcard *.h ../app/core/*.h ../common/*.h ../boot/*.h) | $(B)
	$(CC) $(CFLAGS) $(SRC) -o $@ $(if $(filter Linux,$(shell uname)),-lutil)
test: $(B)/wtsim
	python3 test_sim.py
$(B):
	mkdir -p $@
clean:
	rm -rf $(B)
.PHONY: all test clean
