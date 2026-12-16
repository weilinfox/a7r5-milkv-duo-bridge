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
SRCS          := duo_uart_boot.c uart_termios2.c gpio_ctrl.c rtos_mailbox.c sha256.c
OBJS          := $(SRCS:.c=.o)

TEST_TARGET   := ../tests/test_uart_protocol
TEST_SRCS     := ../tests/test_uart_protocol.c gpio_ctrl.c sha256.c ../rtos-c906/c906_serialboot.c

.PHONY: all test clean selfcheck

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c ../protocol.h
	$(CC) $(CFLAGS) -c -o $@ $<

selfcheck: $(TARGET)
	./$(TARGET) selfcheck

$(TEST_TARGET): $(TEST_SRCS) ../protocol.h
	$(CC) $(CFLAGS) -I. -o $@ $(TEST_SRCS) $(LDFLAGS)

test: $(TEST_TARGET) $(TARGET)
	$(TEST_TARGET)
	./$(TARGET) selfcheck

clean:
	rm -f $(OBJS) $(TARGET) $(TEST_TARGET)
