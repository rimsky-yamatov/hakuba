# Hakuba build. Needs a C11 compiler and make; Raicho is built from the
# submodule in third_party/raicho.
B       ?= build
CC      ?= cc
CFLAGS  ?= -O2 -g
WARN    ?= -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
CSTD    := -std=gnu11
RCH     := third_party/raicho
INC     := -Isrc -I$(RCH)/include
LDLIBS  := -ldl -lpthread -lm

STD     := $(wildcard std/*.hkb)
SRC     := $(wildcard src/*.c)
OBJ     := $(patsubst src/%.c,$(B)/%.o,$(SRC)) $(B)/std_data.o

.PHONY: all clean check rcc
all: $(B)/hakuba

check: $(B)/hakuba
	HK=$(B)/hakuba tests/run.sh
	HK=$(B)/hakuba tests/targets.sh

# The C front end used by --link FILE.c (needs the nested submodule: git submodule update --init --recursive)
rcc:
	$(MAKE) -C third_party/rcc

$(RCH)/build/libraicho.a:
	$(MAKE) -C $(RCH) build/libraicho.a

$(B)/embed: tools/embed.c
	@mkdir -p $(B)
	$(CC) -O1 $< -o $@

$(B)/std_data.c: $(B)/embed $(STD)
	$(B)/embed $(STD) > $@

$(B)/std_data.o: $(B)/std_data.c src/hk.h
	$(CC) $(CSTD) $(INC) $(CFLAGS) -c $< -o $@

$(B)/%.o: src/%.c src/hk.h
	@mkdir -p $(B)
	$(CC) $(CSTD) $(WARN) $(INC) $(CFLAGS) -c $< -o $@

$(B)/hakuba: $(OBJ) $(RCH)/build/libraicho.a
	$(CC) $(OBJ) $(RCH)/build/libraicho.a -o $@ $(LDLIBS)

clean:
	rm -rf $(B)
