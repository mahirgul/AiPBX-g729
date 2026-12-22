# SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
# SPDX-License-Identifier: GPL-3.0-or-later

ifeq ($(origin CC),default)
CC := gcc
endif
OPT       ?= -O3
LTO       ?= -flto
MARCH     ?=
WERROR    ?=
AST_INC   ?= /usr/include
MULTIARCH ?= $(shell dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || echo x86_64-linux-gnu)
MOD_DIR   ?= $(shell m="$$(find /usr/lib /usr/local/lib -name codec_ulaw.so 2>/dev/null | head -1)"; if [ -n "$$m" ]; then dirname "$$m"; else echo /usr/lib/$(MULTIARCH)/asterisk/modules; fi)

TARGET      := codec_g729.so
BCG_DIR     := third_party/bcg729
BCG_SRCS    := $(sort $(wildcard $(BCG_DIR)/src/*.c))
BCG_HDRS    := $(sort $(wildcard $(BCG_DIR)/include/bcg729/*.h $(BCG_DIR)/src/*.h))
BCG_OBJS    := $(BCG_SRCS:.c=.o)
CODEC_SRC   := codecs/codec_g729.c
CODEC_OBJ   := codecs/codec_g729.o
VERSION_MAP := codecs/codec_g729.map

HARDEN_CFLAGS := -fstack-protector-strong
ifeq ($(filter -O0,$(OPT)),)
HARDEN_CFLAGS += -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
endif
HARDEN_LDFLAGS := -Wl,-z,relro,-z,now

COMMON_INC  := -I$(BCG_DIR)/include -I$(BCG_DIR)/src -Icodecs
BCG_CFLAGS  := $(OPT) $(LTO) $(MARCH) $(HARDEN_CFLAGS) -fPIC -fno-strict-aliasing -fwrapv -fvisibility=hidden $(COMMON_INC)
MOD_CFLAGS  := $(OPT) $(LTO) $(MARCH) $(HARDEN_CFLAGS) -fPIC -fno-strict-aliasing -fwrapv \
               -Wall -Wextra $(WERROR) -Wno-unused-parameter \
               -DAST_MODULE_SELF_SYM=__internal_codec_g729_self \
               -DAST_MODULE=\"codec_g729\" \
               -I$(AST_INC) $(COMMON_INC)
MOD_LDFLAGS := -shared $(OPT) $(LTO) $(MARCH) -fno-strict-aliasing -fwrapv \
               $(HARDEN_LDFLAGS) -Wl,--version-script=$(VERSION_MAP)

TEST_BIN      := tests/test_codec_g729
TEST_ASAN_BIN := tests/test_codec_g729_asan
FUZZ_BIN      := tests/fuzz_g729_decode
FUZZ_CC       ?= clang
FUZZ_TIME     ?= 60

.PHONY: all test test-asan fuzz install clean

all: $(TARGET)

$(BCG_DIR)/src/%.o: $(BCG_DIR)/src/%.c $(BCG_HDRS)
	$(CC) $(BCG_CFLAGS) -c $< -o $@

$(CODEC_OBJ): $(CODEC_SRC) codecs/g729_core.h codecs/ex_g729.h $(BCG_DIR)/include/bcg729/decoder.h $(BCG_DIR)/include/bcg729/encoder.h
	$(CC) $(MOD_CFLAGS) -c $< -o $@

$(TARGET): $(CODEC_OBJ) $(BCG_OBJS) $(VERSION_MAP)
	$(CC) $(MOD_LDFLAGS) $(CODEC_OBJ) $(BCG_OBJS) -o $@

test:
	rm -rf tests/.test
	mkdir -p tests/.test
	$(CC) $(OPT) $(LTO) $(MARCH) -fwrapv -fno-strict-aliasing -Wall -Wextra -Werror \
		$(COMMON_INC) -c tests/test_codec_g729.c -o tests/.test/test.o
	for f in $(BCG_SRCS); do \
		$(CC) $(OPT) $(LTO) $(MARCH) -fwrapv -fno-strict-aliasing \
			$(COMMON_INC) -c "$$f" -o "tests/.test/$$(basename "$$f" .c).o" || exit 1; \
	done
	$(CC) $(OPT) $(LTO) $(MARCH) -fwrapv -fno-strict-aliasing tests/.test/*.o -lm -o $(TEST_BIN)
	rm -rf tests/.test
	./$(TEST_BIN)

test-asan:
	rm -rf tests/.asan
	mkdir -p tests/.asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
		-Wall -Wextra -Werror $(COMMON_INC) -c tests/test_codec_g729.c -o tests/.asan/test.o
	for f in $(BCG_SRCS); do \
		$(CC) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fwrapv -fno-strict-aliasing -fno-omit-frame-pointer \
			$(COMMON_INC) -c "$$f" -o "tests/.asan/$$(basename "$$f" .c).o" || exit 1; \
	done
	$(CC) -fsanitize=address,undefined tests/.asan/*.o -lm -o $(TEST_ASAN_BIN)
	./$(TEST_ASAN_BIN)

# Coverage-guided fuzzing of the decoder; needs clang with libFuzzer
fuzz:
	$(FUZZ_CC) -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fwrapv -fno-strict-aliasing -fno-omit-frame-pointer \
		$(COMMON_INC) tests/fuzz_g729_decode.c $(BCG_SRCS) -lm -o $(FUZZ_BIN)
	mkdir -p tests/.fuzz
	./$(FUZZ_BIN) -max_total_time=$(FUZZ_TIME) -max_len=2048 -timeout=10 -print_final_stats=1 -artifact_prefix=tests/.fuzz/ tests/.fuzz

install: $(TARGET)
	install -d $(MOD_DIR)
	install -m 0755 $(TARGET) $(MOD_DIR)/$(TARGET)

clean:
	rm -rf $(TARGET) $(CODEC_OBJ) $(BCG_OBJS) $(TEST_BIN) $(TEST_ASAN_BIN) $(FUZZ_BIN) tests/.asan tests/.test tests/.fuzz
