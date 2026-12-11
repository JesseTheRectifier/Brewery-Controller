# Plain make; targets gcc 5.4 / C11 on the controller (Ubuntu 16.04), and any newer gcc/clang.
#   make            build build/brew-iod and build/brewd
#   make test       unit tests
#   make smoke      brew-iod --sim + brewd end-to-end, then simulator scenarios (Unix host, python3)
#   make install    into $(DESTDIR)$(PREFIX) (binaries, systemd units, brewery-mode)

CC       ?= gcc
PREFIX   ?= /usr/local
BUILD    ?= build

CSTD     := -std=c11 -D_DEFAULT_SOURCE
WARN     := -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Werror
OPT      ?= -O2 -g
CPPFLAGS += -Isrc/common -Isrc/iod -Ithird_party/cjson
LDLIBS   += -lm -pthread
CFLAGS   += -pthread

COMMON   := src/common/log.c src/common/bclock.c src/common/linebuf.c src/common/ipc.c \
            src/common/config.c \
            third_party/cjson/cJSON.c
IOD_LIB  := src/iod/guard.c src/iod/thermistor.c src/iod/modbus.c src/iod/interlocks.c \
            src/iod/power.c
IOD      := src/iod/main.c src/iod/io.c src/iod/bus_i2c.c src/iod/bus_freewave.c \
            src/iod/bus_coriolis.c src/iod/sim.c $(IOD_LIB)
BREWD    := src/brewd/main.c
UNIT     := tests/unit/test_main.c tests/unit/test_iod.c $(IOD_LIB)

obj = $(patsubst %.c,$(BUILD)/obj/%.o,$(1))

all: $(BUILD)/brew-iod $(BUILD)/brewd

$(BUILD)/brew-iod: $(call obj,$(IOD) $(COMMON))
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/brewd: $(call obj,$(BREWD) $(COMMON))
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/test_unit: $(call obj,$(UNIT) $(COMMON))
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Vendored code is compiled as upstream ships it, without our -Werror.
$(call obj,third_party/cjson/cJSON.c): WARN := -w

$(BUILD)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CSTD) $(WARN) $(OPT) $(CFLAGS) -MMD -MP -c $< -o $@

test: $(BUILD)/test_unit
	$(BUILD)/test_unit

smoke: all
	sh tests/smoke.sh $(BUILD)
	python3 -I tests/sim_test.py $(BUILD)

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)/etc/systemd/system/nodered.service.d
	install -m 755 $(BUILD)/brew-iod $(BUILD)/brewd systemd/brewery-mode $(DESTDIR)$(PREFIX)/bin/
	install -m 644 systemd/brew-iod.service systemd/brewd.service $(DESTDIR)/etc/systemd/system/
	install -m 644 systemd/nodered.service.d/brewery-conflicts.conf \
	        $(DESTDIR)/etc/systemd/system/nodered.service.d/

clean:
	rm -rf $(BUILD)

.PHONY: all test smoke install clean

-include $(shell find $(BUILD)/obj -name '*.d' 2>/dev/null)
