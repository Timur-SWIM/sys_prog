CC      ?= gcc
CFLAGS  := -std=c11 -Wall -Wextra -Werror -pedantic -O2
SANFLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

TARGET  := program_05_03
SRC     := program_05_03.c
TEST    := tests_05_03.sh
SAN_BIN := $(TARGET)_san

.PHONY: all clean test sanitize

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(TARGET) $(SAN_BIN)

test: $(TARGET)
	@sh ./$(TEST) ./$(TARGET)

sanitize:
	@set -e; \
	$(CC) $(CFLAGS) $(SANFLAGS) -o $(SAN_BIN) $(SRC); \
	trap 'rm -f $(SAN_BIN)' EXIT HUP INT TERM; \
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	sh ./$(TEST) ./$(SAN_BIN)
