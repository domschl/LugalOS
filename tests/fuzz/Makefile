# Coverage-guided libFuzzer harnesses (Clang + ASan + UBSan).
#
#   make              build all fuzz targets into build/fuzz/
#   make smoke        build and run every target for TIME=10 s (copies corpora)
#   make fuzz         build and run every target for TIME=60 s
#   make clean        remove build/fuzz/

ROOT    := ../..
OUT     := $(ROOT)/build/fuzz
CC      := clang
TIME    ?= 10
MAXLEN  ?= 65536

INC     := -I. -I../host -I$(ROOT)/drivers -I$(ROOT)/kernel/include -I$(ROOT)/fs/include \
           -I$(ROOT)/drivers/include -I$(ROOT)/net/include -I$(ROOT)/net \
           -I$(ROOT)/user/chibicc/include -I$(ROOT)/user/zmachine -I$(ROOT)/arch/riscv/include -I$(ROOT)
WARN    := -Wall -Wextra -Wno-unused-parameter -Wno-format
CFLAGS  := -std=gnu11 -O1 -g -fno-omit-frame-pointer $(INC) $(WARN) \
           -DLUGALOS_HOST_TEST=1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all

TARGETS := fuzz_tls_client fuzz_x509 fuzz_git_pack fuzz_zlib fuzz_ssh

CRYPTO_SRCS := $(ROOT)/kernel/crypto.c $(ROOT)/kernel/sha256.c \
               $(ROOT)/third_party/crypto/monocypher/monocypher.c \
               $(ROOT)/third_party/crypto/monocypher/monocypher-ed25519.c \
               $(ROOT)/third_party/crypto/p256-m/p256-m.c

X509_SRCS   := $(ROOT)/kernel/der.c $(ROOT)/kernel/x509.c $(ROOT)/kernel/sha512.c $(ROOT)/kernel/rsa.c $(CRYPTO_SRCS)

fuzz_tls_client_SRC := fuzz_tls_client.c $(ROOT)/net/tls.c $(X509_SRCS)
fuzz_x509_SRC       := fuzz_x509.c $(X509_SRCS)
fuzz_git_pack_SRC   := fuzz_git_pack.c $(ROOT)/net/git.c $(ROOT)/net/git_pack.c $(ROOT)/kernel/zlib.c $(CRYPTO_SRCS)
fuzz_zlib_SRC       := fuzz_zlib.c $(ROOT)/kernel/zlib.c
fuzz_ssh_SRC        := fuzz_ssh.c $(ROOT)/net/ssh.c $(CRYPTO_SRCS)

COMMON_SRCS := ../host/shim.c fuzz_common.c

.DEFAULT_GOAL := all

all: $(addprefix $(OUT)/,$(TARGETS))

$(OUT)/%: %.c $(COMMON_SRCS) fuzz_common.h FORCE
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $(COMMON_SRCS) $($*_SRC)

smoke: all
	@mkdir -p $(OUT)/artifacts $(OUT)/work
	@for t in $(TARGETS); do \
	    rm -rf $(OUT)/work/$$t && mkdir -p $(OUT)/work/$$t; \
	    if [ -d corpus/$$t ]; then cp corpus/$$t/* $(OUT)/work/$$t/ 2>/dev/null || true; fi; \
	    echo "== $$t ($(TIME)s)"; \
	    ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
	        $(OUT)/$$t $(OUT)/work/$$t \
	        -artifact_prefix=$(OUT)/artifacts/$$t- \
	        -max_total_time=$(TIME) -max_len=$(MAXLEN) -print_final_stats=1 || exit 1; \
	done

fuzz:
	@$(MAKE) smoke TIME=60

clean:
	rm -rf $(OUT)

FORCE:
.PHONY: all smoke fuzz clean FORCE
