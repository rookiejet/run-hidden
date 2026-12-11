# run-hidden - build with LLVM-MinGW (clang + lld).
#
#   mingw32-make            build run-hidden.exe
#   mingw32-make helper     build the test helper
#   mingw32-make check      build everything and run the test suite (pwsh)
#   mingw32-make analyze    clang --analyze + clang-tidy
#   mingw32-make clean

CC      = clang
CFLAGS  ?= -std=c11 -Os -Wall -Wextra -Wshadow -Wundef \
           -ffunction-sections -fdata-sections
LDFLAGS ?= -static -s -Wl,--gc-sections
TIDY    ?= clang-tidy
PS      ?= powershell

all: run-hidden.exe

run-hidden.exe: run-hidden.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

helper: tests/helper.exe

tests/helper.exe: tests/helper.c
	$(CC) $(CFLAGS) -municode -o $@ $<

check: all helper
	$(PS) -NoProfile -File tests/run-tests.ps1

analyze:
	clang --analyze $(CFLAGS) run-hidden.c tests/helper.c
	$(TIDY) run-hidden.c tests/helper.c -- $(CFLAGS) -municode

clean:
	rm -f run-hidden.exe tests/helper.exe *.plist tests/*.plist

.PHONY: all helper check analyze clean
