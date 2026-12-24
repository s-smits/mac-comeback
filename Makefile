SDK := $(shell xcrun --show-sdk-path)
CC := /usr/bin/clang -isysroot $(SDK) -Wall -Wextra
RELEASE := -O2 -mmacosx-version-min=12.0
CHECKED := -O1 -g -fsanitize=address,undefined -Wno-unused-function -Wno-unused-result -Wno-deprecated-declarations

all: build/hang-guard build/near

build/hang-guard: src/hang-guard.c | build
	$(CC) $(RELEASE) -o $@ $<

build/near: src/near.c | build
	$(CC) $(RELEASE) -framework Network -o $@ $<

build/guard-test: test/guard-test.c src/hang-guard.c | build
	$(CC) $(CHECKED) -o $@ $<

build:
	mkdir -p $@

test: build/guard-test
	./build/guard-test
	bash test/comeback-test.sh

.PHONY: all test
