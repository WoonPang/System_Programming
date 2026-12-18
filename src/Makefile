CC ?= cc
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
CFLAGS ?= -O2
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic

OBJECTS = main.o scan.o worker.o records.o state.o baseline.o report.o

.PHONY: all test clean
all: fic

fic: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

$(OBJECTS): fic.h

test: fic
	python3 test_fic.py ./fic

clean:
	$(RM) fic $(OBJECTS)
