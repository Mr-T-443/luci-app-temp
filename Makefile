CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections
LDFLAGS ?= -Wl,--gc-sections
SAN_FLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer

SRCS := src/main.c src/discover.c src/ring.c src/ipc.c
LIB_SRCS := src/discover.c src/ring.c src/ipc.c
HDRS := src/tempd.h

SOCK ?= /var/run/tempd.sock
INTERVAL ?= 5
SAMPLES ?= 720

.PHONY: all run debug release kill test clean audit

all: release

release: tempd

tempd: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $@

debug: $(SRCS) $(HDRS)
	$(CC) $(SAN_FLAGS) $(SRCS) -o tempd-debug

run: release
	./tempd -s "$(SOCK)" -i "$(INTERVAL)" -H "$(SAMPLES)"

kill:
	pkill -TERM -x tempd 2>/dev/null || true
	rm -f "$(SOCK)"

test_tempd_gcc: tests/test_tempd.c $(LIB_SRCS) $(HDRS)
	gcc $(SAN_FLAGS) -Isrc tests/test_tempd.c $(LIB_SRCS) -o $@

test_tempd_clang: tests/test_tempd.c $(LIB_SRCS) $(HDRS)
	clang $(SAN_FLAGS) -Isrc tests/test_tempd.c $(LIB_SRCS) -o $@

test: test_tempd_gcc test_tempd_clang release
	sh -n root/etc/init.d/tempd
	./test_tempd_gcc
	./test_tempd_clang

audit: test
	lizard -C 10 -w src/
	cppcheck --enable=warning,style,performance --error-exitcode=1 src/
	git diff --check

clean:
	rm -f tempd tempd-debug test_tempd_gcc test_tempd_clang
