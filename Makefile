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

SRC     := $(wildcard src/*.c)
OBJ     := $(patsubst src/%.c,$(B)/%.o,$(SRC))

.PHONY: all clean check
all: $(B)/hakuba

$(RCH)/build/libraicho.a:
	$(MAKE) -C $(RCH) build/libraicho.a

$(B)/%.o: src/%.c src/hk.h
	@mkdir -p $(B)
	$(CC) $(CSTD) $(WARN) $(INC) $(CFLAGS) -c $< -o $@

$(B)/hakuba: $(OBJ) $(RCH)/build/libraicho.a
	$(CC) $(OBJ) $(RCH)/build/libraicho.a -o $@ $(LDLIBS)

clean:
	rm -rf $(B)
