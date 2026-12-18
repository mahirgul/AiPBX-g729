CC      ?= gcc
OPT     ?= -O3
LTO     ?= -flto
MARCH   ?=
AST_INC ?= /usr/include
MOD_DIR ?= $(shell m="$$(find /usr/lib /usr/local/lib -name codec_ulaw.so 2>/dev/null | head -1)"; if [ -n "$$m" ]; then dirname "$$m"; else echo /usr/lib/x86_64-linux-gnu/asterisk/modules; fi)

TARGET      := codec_g729.so
BCG_DIR     := third_party/bcg729
BCG_SRCS    := $(sort $(wildcard $(BCG_DIR)/src/*.c))
BCG_OBJS    := $(BCG_SRCS:.c=.o)
CODEC_SRC   := codecs/codec_g729.c
CODEC_OBJ   := codecs/codec_g729.o
VERSION_MAP := codecs/codec_g729.map

COMMON_INC  := -I$(BCG_DIR)/include -I$(BCG_DIR)/src -Icodecs
BCG_CFLAGS  := $(OPT) $(LTO) $(MARCH) -fPIC -fno-strict-aliasing -fwrapv -fvisibility=hidden $(COMMON_INC)
MOD_CFLAGS  := $(OPT) $(LTO) $(MARCH) -fPIC -Wall -Wextra -Werror -Wno-unused-parameter \
               -DAST_MODULE_SELF_SYM=__internal_codec_g729_self \
               -DAST_MODULE=\"codec_g729\" \
               -I$(AST_INC) $(COMMON_INC)
MOD_LDFLAGS := -shared $(OPT) $(LTO) $(MARCH) -Wl,--version-script=$(VERSION_MAP)

TEST_BIN      := tests/test_codec_g729
TEST_ASAN_BIN := tests/test_codec_g729_asan

.PHONY: all test test-asan install clean

all: $(TARGET)

$(BCG_DIR)/src/%.o: $(BCG_DIR)/src/%.c
	$(CC) $(BCG_CFLAGS) -c $< -o $@

$(CODEC_OBJ): $(CODEC_SRC) codecs/g729_core.h codecs/ex_g729.h
	$(CC) $(MOD_CFLAGS) -c $< -o $@

$(TARGET): $(CODEC_OBJ) $(BCG_OBJS) $(VERSION_MAP)
	$(CC) $(MOD_LDFLAGS) $(CODEC_OBJ) $(BCG_OBJS) -o $@

test:
	$(CC) $(OPT) -fwrapv -fno-strict-aliasing -Wall -Wextra -Werror $(COMMON_INC) tests/test_codec_g729.c $(BCG_SRCS) -lm -o $(TEST_BIN)
	./$(TEST_BIN)

test-asan:
	mkdir -p tests/.asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
		-Wall -Wextra -Werror $(COMMON_INC) -c tests/test_codec_g729.c -o tests/.asan/test.o
	for f in $(BCG_SRCS); do \
		$(CC) -O1 -g -fsanitize=address -fwrapv -fno-strict-aliasing -fno-omit-frame-pointer \
			$(COMMON_INC) -c "$$f" -o "tests/.asan/$$(basename "$$f" .c).o" || exit 1; \
	done
	$(CC) -fsanitize=address,undefined tests/.asan/*.o -lm -o $(TEST_ASAN_BIN)
	./$(TEST_ASAN_BIN)

install: $(TARGET)
	install -m 0755 $(TARGET) $(MOD_DIR)/$(TARGET)

clean:
	rm -rf $(TARGET) $(CODEC_OBJ) $(BCG_OBJS) $(TEST_BIN) $(TEST_ASAN_BIN) tests/.asan
