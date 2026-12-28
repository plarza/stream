# libstream.a: Stream's core. `make`, `make test`, `make test SAN=address,undefined`, `make test SAN=thread`.
# Each folder's *.c and *.m go in; tests/<name>.c is a program of its own. AZA: protocol's c folder.
# While several people write (one WHO for one set of PARTS): `make run-<test> WHO=me PARTS=sound AZA_PARTS=` builds only those folders, beside
# everybody else's build.
SAN ?=
WHO ?=
PARTS ?= sound services verses app
AZA_PARTS ?= store sync account crypto
comma := ,
OUT := build/$(if $(WHO),$(WHO)-)$(if $(SAN),$(subst $(comma),-,$(SAN)),release)
AZA ?= $(if $(wildcard ../../protocol/c/Makefile),../../protocol/c,../.deps/protocol/c)
AZA_OUT := $(AZA)/$(OUT)
SDK ?= macosx
TARGET ?= arm64-apple-macos27.0
CC := xcrun --sdk $(SDK) clang
WARN := -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -Wno-nullability-extension -Wno-nullability-completeness -Werror
FLAGS := -target $(TARGET) -std=gnu23 -O$(if $(SAN),1,2) -g -fno-omit-frame-pointer -I. -I$(AZA) $(WARN) $(if $(SAN),-fsanitize=$(SAN) -fno-sanitize-recover=all)
LIBS := -lsqlite3 -lz -licucore -framework Foundation -framework Security -framework CoreFoundation -framework AudioToolbox -framework CoreAudio -framework Accelerate -framework Network

SOURCES := $(wildcard *.c $(PARTS:%=%/*.c) $(PARTS:%=%/*.m))
OBJECTS := $(SOURCES:%=$(OUT)/%.o)
TESTS := $(patsubst tests/%.c,$(OUT)/tests/%,$(filter-out tests/run.c tests/flush.c,$(wildcard tests/*.c)))

all: $(OUT)/libstream.a

# Which files are in it: with other parts it's another library.
$(OUT)/sources: FORCE
	@mkdir -p $(@D)
	@echo '$(SOURCES)' | cmp -s - $@ || echo '$(SOURCES)' > $@

$(OUT)/libstream.a: $(OBJECTS) $(OUT)/sources
	@rm -f $@
	ar rcs $@ $(OBJECTS)

$(AZA_OUT)/libaza.a: FORCE
	@$(MAKE) -s -C $(AZA) SAN=$(SAN) WHO=$(WHO) PARTS='$(AZA_PARTS)' SDK=$(SDK) TARGET=$(TARGET) $(OUT)/libaza.a

$(OUT)/%.c.o: %.c
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -MMD -MP -c $< -o $@

$(OUT)/%.m.o: %.m
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -fobjc-arc -MMD -MP -c $< -o $@

$(OUT)/tests/%: tests/%.c $(OUT)/libstream.a $(AZA_OUT)/libaza.a
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -MMD -MP $< $(OUT)/libstream.a $(AZA_OUT)/libaza.a $(LIBS) -o $@

$(OUT)/bench: bench/bench.c $(OUT)/libstream.a $(AZA_OUT)/libaza.a
	$(CC) $(FLAGS) -MMD -MP $< $(OUT)/libstream.a $(AZA_OUT)/libaza.a $(LIBS) -o $@

tests: $(TESTS)

# Each by itself, so `make -j4 test` runs them side by side; what one says comes in one piece.
test: $(TESTS:=.run)
$(TESTS:=.run): %.run: %
	@$< > $@ 2>&1 && tail -1 $@ | sed 's|^|$(notdir $<): |' || { cat $@; exit 1; }

run-%: $(OUT)/tests/%
	$<

clean:
	rm -rf build

FORCE:
.PHONY: all tests test clean FORCE $(TESTS:=.run)
.SECONDARY:
-include $(OBJECTS:.o=.d) $(TESTS:=.d)
