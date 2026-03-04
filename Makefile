# PFS3 FUSE Filesystem Makefile

CC = gcc
CFLAGS = -Wall -Wextra -O2 -std=gnu11
CFLAGS += $(shell pkg-config --cflags fuse3)
LDFLAGS = $(shell pkg-config --libs fuse3)

# Debug build
ifdef DEBUG
CFLAGS += -g -DDEBUG
endif

TARGET = pfs3fuse
OBJECTS = pfs3.o pfs3fuse.o

.PHONY: all clean install debug test freshtest

all: $(TARGET)

test: test_pfs3
	./test_pfs3

# Run tests with fresh image
freshtest: test_pfs3
	dd if=/dev/zero of=/tmp/pfs3test.hdf bs=1M count=10 2>/dev/null
	python3 mkpfs3.py /tmp/pfs3test.hdf
	./test_pfs3

write_test: write_test.o pfs3.o
	$(CC) -o $@ $^

write_test.o: write_test.c pfs3.h
	$(CC) $(CFLAGS) -c -o $@ $<

test_pfs3: test_pfs3.o pfs3.o
	$(CC) -o $@ $^

test_pfs3.o: test_pfs3.c pfs3.h
	$(CC) $(CFLAGS) -c -o $@ $<

debug:
	$(MAKE) DEBUG=1 all

$(TARGET): $(OBJECTS)
	$(CC) -o $@ $^ $(LDFLAGS)

pfs3.o: pfs3.c pfs3.h
	$(CC) $(CFLAGS) -c -o $@ $<

pfs3fuse.o: pfs3fuse.c pfs3.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(TARGET) $(OBJECTS) test_pfs3 test_pfs3.o

install: $(TARGET)
	install -D -m 755 $(TARGET) /usr/local/bin/$(TARGET)

# Dependencies
pfs3.o: pfs3.h
pfs3fuse.o: pfs3.h
