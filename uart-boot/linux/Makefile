# Makefile for Milk-V Duo Linux BootROM UART injector & uart_boot 1 bridge
#
# Host build (macOS / Linux):
#   make
#
# Milk-V Duo (CV1800B / Duo 256M) cross-compile:
#   make CROSS_COMPILE=riscv64-unknown-linux-musl-

CROSS_COMPILE ?=
ifdef CROSS_COMPILE
CC            := $(CROSS_COMPILE)gcc
else
CC            ?= gcc
endif
CFLAGS        := -std=c11 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE \
                 -O2 -Wall -Wextra -Werror -I..
LDFLAGS       := -pthread
STATIC        ?= 0
ifeq ($(STATIC),1)
LDFLAGS       += -static
endif

TARGET        := duo_uart_boot
HOST_TARGET   := duo_uart_boot.host
SRCS          := duo_uart_boot.c uart_termios2.c uart_dw_mmio.c gpio_ctrl.c rtos_mailbox.c sha256.c
HDRS          := ../protocol.h uart_dw_mmio.h uart_termios2.h gpio_ctrl.h rtos_mailbox.h sha256.h
OBJS          := $(SRCS:.c=.o)

TEST_TARGET   := ../tests/test_uart_protocol
TEST_SRCS     := ../tests/test_uart_protocol.c gpio_ctrl.c sha256.c ../rtos-c906/c906_serialboot.c

.PHONY: all test clean selfcheck

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

$(HOST_TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

%.o: %.c $(HDRS)
	$(CC) $(CFLAGS) -c -o $@ $<

selfcheck: $(HOST_TARGET)
	./$(HOST_TARGET) selfcheck

$(TEST_TARGET): $(TEST_SRCS) ../protocol.h
	$(CC) $(CFLAGS) -I. -o $@ $(TEST_SRCS) $(LDFLAGS)

test: $(TEST_TARGET) $(HOST_TARGET)
	$(TEST_TARGET)
	./$(HOST_TARGET) selfcheck
	@tmp_p=$$(mktemp /tmp/duo_nwr_test.XXXXXX) && printf '\000\000\000\024test' > "$$tmp_p" && \
		./$(HOST_TARGET) inject --backend dry-run --no-wait-ready --payload "$$tmp_p" --unlock-code 0x12345678 --transmit-start-ms 700 --record-gap-ms 5 --ready-timeout-ms 500 && \
		rm -f "$$tmp_p"

clean:
	rm -f $(OBJS) $(TARGET) $(HOST_TARGET) $(TEST_TARGET)
