ifndef CC
CC = gcc
endif

CORE = ../../core/snes

CFLAGS = -std=gnu11 -Wall -O2 -I$(CORE)
SRCS = main.c $(CORE)/snes.c $(CORE)/cpu65816.c $(CORE)/snes_ppu.c $(CORE)/spc700.c $(CORE)/s_dsp.c

all: bin/snestest

bin/snestest: $(SRCS) $(CORE)/snes_machine.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) -o bin/snestest

clean:
	rm -rf bin

rebuild: clean all

.PHONY: all clean rebuild
