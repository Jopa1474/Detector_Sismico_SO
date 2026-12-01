CPPFLAGS += -I../include
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11
BUILD := ../build/lib
TEST := ../bin/test_seismic
CHECK := $(BUILD)/test_abi
DEVICE ?= /dev/seismic0

.PHONY: all check test-device clean

all: libseismic.a

libseismic.a: $(BUILD)/seismic.o
	$(AR) rcs $@ $^

$(BUILD)/seismic.o: seismic.c ../include/seismic.h ../include/seismic_ioctl.h
	@mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(TEST): test_seismic.c libseismic.a ../include/seismic.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< libseismic.a $(LDLIBS)

$(CHECK): tests/test_abi.c libseismic.a ../include/seismic.h ../include/seismic_ioctl.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< libseismic.a -Wl,--wrap=ioctl $(LDLIBS)

check: $(CHECK)
	$(CHECK)

test-device: $(TEST)
	$(TEST) "$(DEVICE)"

clean:
	$(RM) $(BUILD)/seismic.o libseismic.a $(TEST) $(CHECK)
