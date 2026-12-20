CC = cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined
CORE = ../core/doors.c ../core/crc8.c ../core/motor.c
CAP ?= ../../../re/can/captures/cap3-live-doors.log
all: test_motor replay
	./test_motor
	./replay $(CAP)
replay: replay.c $(CORE)
	$(CC) $(CFLAGS) $^ -o $@
test_motor: test_motor.c $(CORE)
	$(CC) $(CFLAGS) $^ -o $@
clean:
	rm -rf replay test_motor *.dSYM
