# host/ui/Makefile — Host SDL3 UI runners for LugalOS Reader (& Writer)

ROOT := ../..
CC ?= gcc
CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Werror \
          -Wno-unused-function -Wno-format-truncation -Wno-stringop-truncation \
          -DLUGALOS_HOST_UI=1 \
          -fsanitize=address,undefined -fno-omit-frame-pointer \
          -I. -I$(ROOT) -I$(ROOT)/drivers/include -I$(ROOT)/kernel/include \
          -I$(ROOT)/fs/include -I$(ROOT)/net/include \
          $(shell pkg-config --cflags sdl3)

LDFLAGS := -fsanitize=address,undefined $(shell pkg-config --libs sdl3) -lm

COMMON_SRCS := \
	host_platform.c \
	host_sdl3.c \
	$(ROOT)/drivers/canvas1.c \
	$(ROOT)/drivers/font8x16.c \
	$(ROOT)/drivers/font_math.c \
	$(ROOT)/drivers/font_noto_mono.c \
	$(ROOT)/drivers/font_noto_serif.c \
	$(ROOT)/drivers/font_serif.c \
	$(ROOT)/drivers/font_serif_faces.c \
	$(ROOT)/drivers/latex_layout.c \
	$(ROOT)/drivers/md_render.c \
	$(ROOT)/drivers/ttf.c \
	$(ROOT)/drivers/ttf_cache.c \
	$(ROOT)/drivers/ttf_ot.c \
	$(ROOT)/drivers/ugui.c \
	$(ROOT)/drivers/ui_fs.c \
	$(ROOT)/drivers/file_dialog.c \
	$(ROOT)/fs/epub.c \
	$(ROOT)/fs/gemtext.c \
	$(ROOT)/fs/latex_math.c \
	$(ROOT)/fs/markdown.c \
	$(ROOT)/kernel/zlib.c

READER_SRCS := $(COMMON_SRCS) \
	$(ROOT)/drivers/writer_vault.c \
	$(ROOT)/drivers/reader_view.c \
	main_reader.c

WRITER_SRCS := $(COMMON_SRCS) \
	$(ROOT)/drivers/writer_doc.c \
	$(ROOT)/drivers/writer_vault.c \
	$(ROOT)/drivers/writer_view.c \
	main_writer.c

OBJ_DIR := build
READER_OBJS := $(patsubst %.c,$(OBJ_DIR)/%.o,$(subst $(ROOT)/,repo/,$(READER_SRCS)))
WRITER_OBJS := $(patsubst %.c,$(OBJ_DIR)/%.o,$(subst $(ROOT)/,repo/,$(WRITER_SRCS)))

.PHONY: all clean test

all: bin/lugal-reader bin/lugal-writer

bin/lugal-reader: $(READER_OBJS)
	@mkdir -p bin
	$(CC) $(READER_OBJS) -o $@ $(LDFLAGS)

bin/lugal-writer: $(WRITER_OBJS)
	@mkdir -p bin
	$(CC) $(WRITER_OBJS) -o $@ $(LDFLAGS)

$(OBJ_DIR)/repo/%.o: $(ROOT)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

test: all
	@mkdir -p $(OBJ_DIR)
	@for p in rp2350 lcd7b tab5 vf2; do \
		echo "=== Testing lugal-reader profile $$p ==="; \
		SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
			./bin/lugal-reader --profile $$p --test-frames 2 \
			--screenshot $(OBJ_DIR)/shot_$$p.ppm \
			$(ROOT)/doc/user/cas.md || exit 1; \
		test -s $(OBJ_DIR)/shot_$$p.ppm || exit 1; \
	done
	@for p in rp2350 lcd7b tab5 vf2; do \
		echo "=== Testing lugal-writer profile $$p ==="; \
		SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
			./bin/lugal-writer --profile $$p --test-frames 2 --smoke-edit \
			--screenshot $(OBJ_DIR)/wshot_$$p.ppm \
			$(ROOT)/doc/user/cas.md || exit 1; \
		test -s $(OBJ_DIR)/wshot_$$p.ppm || exit 1; \
	done
	@rm -rf $(OBJ_DIR)/tmp_vault
	@mkdir -p $(OBJ_DIR)/tmp_vault/sub
	@printf '# Index\n\nSee [sub note](sub/note2.md).\n' > $(OBJ_DIR)/tmp_vault/index.md
	@printf '# Note 2\n\nBack to [[index]].\n' > $(OBJ_DIR)/tmp_vault/sub/note2.md
	@echo "=== Testing lugal-writer live initial render & Down/PgDn nav (tab5) ==="
	@SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
		./bin/lugal-writer --profile tab5 --mode live --test-frames 1 \
		--screenshot $(OBJ_DIR)/wshell_tab5.ppm $(ROOT)/doc/user/shell.md || exit 1
	@python3 -c 'd=open("$(OBJ_DIR)/wshell_tab5.ppm","rb").read().split(b"\n",3); w,h=map(int,d[1].split()); px=d[3]; ink=sum(1 for y in range(80,400) for x in range(0,w*3,3) if px[y*w*3+x]<230); assert ink>10000, f"shell.md live ink too low: {ink}"' || exit 1
	@echo "=== Testing lugal-reader directory file-pane --smoke-sidebar (tab5) ==="
	@SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
		./bin/lugal-reader --profile tab5 --test-frames 2 --smoke-sidebar \
		--screenshot $(OBJ_DIR)/rdir_tab5.ppm $(ROOT)/doc/user || exit 1
	@test -s $(OBJ_DIR)/rdir_tab5.ppm || exit 1
	@echo "=== Testing lugal-writer --smoke-vault (tab5) ==="
	@SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
		./bin/lugal-writer --profile tab5 --test-frames 2 --smoke-vault \
		--screenshot $(OBJ_DIR)/wshot_vault_tab5.ppm \
		$(OBJ_DIR)/tmp_vault
	@test -s $(OBJ_DIR)/wshot_vault_tab5.ppm
	@echo "=== Testing lugal-writer vault (rp2350) ==="
	@SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
		./bin/lugal-writer --profile rp2350 --test-frames 2 \
		--screenshot $(OBJ_DIR)/wshot_vault_rp2350.ppm \
		$(ROOT)/doc/user
	@test -s $(OBJ_DIR)/wshot_vault_rp2350.ppm
	@echo "=== Testing lugal-writer --smoke-dialog (tab5, file_dialog draw) ==="
	@SDL_VIDEO_DRIVER=dummy ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
		./bin/lugal-writer --profile tab5 --test-frames 2 --smoke-dialog \
		--screenshot $(OBJ_DIR)/wshot_dialog_tab5.ppm \
		$(OBJ_DIR)/tmp_vault || exit 1
	@test -s $(OBJ_DIR)/wshot_dialog_tab5.ppm || exit 1
	@rm -rf $(OBJ_DIR)/tmp_vault
	@echo "PASS: all 4 profiles rendered reader + writer + vault + file_dialog with ASan/UBSan/LSan"

clean:
	rm -rf $(OBJ_DIR) bin
