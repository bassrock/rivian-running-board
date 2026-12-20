# Top level: `make -C fw test` builds both firmware images (size and no-CAN-transmit checks included)
# and runs every host test (ASan/UBSan), the replay test and the Python tool tests.
all: firmware
firmware:
	$(MAKE) -C boot
	$(MAKE) -C app
test: firmware
	$(MAKE) -C test
	$(MAKE) -C app/test
	$(MAKE) -C sim test
	cd .. && python3 -m unittest discover -s tools/tests -q
	@echo "ALL TESTS PASSED"
clean:
	$(MAKE) -C boot clean
	$(MAKE) -C app clean
	$(MAKE) -C test clean
	$(MAKE) -C app/test clean
	$(MAKE) -C sim clean
.PHONY: all firmware test clean
