# SPDX-License-Identifier: CC0-1.0
# Tests of the protocol code on the computer, without a Pico: make -C tests/host
ROOT = ../..
SOURCES = test_host.c $(addprefix $(ROOT)/,dln2.c dln2-pin.c dln2-i2c.c dln2-spi.c cdc-uart.c)
CFLAGS = -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -Iinclude -I$(ROOT)

.PHONY: test clean
test: test_host
	./test_host

test_host: $(SOURCES) $(wildcard $(ROOT)/*.h) $(shell find include -name '*.h')
	$(CC) $(CFLAGS) -o $@ $(SOURCES)

clean:
	rm -f test_host
