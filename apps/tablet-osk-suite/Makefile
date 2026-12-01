CC ?= gcc
WAYLAND_SCANNER ?= wayland-scanner
PKG_CONFIG ?= pkg-config

UNAME_M := $(shell uname -m)
ARCH_FLAGS :=
ifeq ($(UNAME_M),aarch64)
  ARCH_FLAGS := -march=armv8-a
endif

CFLAGS := -std=c11 -O3 $(ARCH_FLAGS) -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE \
          -Isrc -Ibuild $(shell $(PKG_CONFIG) --cflags wayland-client cairo pangocairo xkbcommon)
LDFLAGS := $(shell $(PKG_CONFIG) --libs wayland-client cairo pangocairo xkbcommon) -lm

PROTO_DIR := protocols
BUILD_DIR := build

PROTO_SRCS := \
	$(BUILD_DIR)/wlr-layer-shell-unstable-v1-protocol.c \
	$(BUILD_DIR)/virtual-keyboard-unstable-v1-protocol.c \
	$(BUILD_DIR)/wlr-virtual-pointer-unstable-v1-protocol.c \
	$(BUILD_DIR)/wlr-data-control-unstable-v1-protocol.c \
	$(BUILD_DIR)/xdg-shell-protocol.c

PROTO_HDRS := \
	$(BUILD_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h \
	$(BUILD_DIR)/virtual-keyboard-unstable-v1-client-protocol.h \
	$(BUILD_DIR)/wlr-virtual-pointer-unstable-v1-client-protocol.h \
	$(BUILD_DIR)/wlr-data-control-unstable-v1-client-protocol.h \
	$(BUILD_DIR)/xdg-shell-client-protocol.h

APP_SRCS := \
	src/main.c \
	src/shm_render.c \
	src/input_virt.c \
	src/clipboard.c \
	src/bubble.c \
	src/trackpad.c \
	src/keyboard.c \
	src/gamepad.c \
	src/longpress.c

OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(APP_SRCS)) \
        $(patsubst $(BUILD_DIR)/%.c,$(BUILD_DIR)/%.o,$(PROTO_SRCS))

TARGET := tablet-osk-suite

.PHONY: all clean install test
.PRECIOUS: $(PROTO_HDRS) $(PROTO_SRCS)

all: $(TARGET)

test: $(TARGET)
	$(CC) $(CFLAGS) tests/test_xkb_and_clip.c \
		$(BUILD_DIR)/input_virt.o $(BUILD_DIR)/clipboard.o \
		$(BUILD_DIR)/gamepad.o $(BUILD_DIR)/shm_render.o \
		$(BUILD_DIR)/virtual-keyboard-unstable-v1-protocol.o \
		$(BUILD_DIR)/wlr-virtual-pointer-unstable-v1-protocol.o \
		$(BUILD_DIR)/wlr-data-control-unstable-v1-protocol.o \
		$(BUILD_DIR)/wlr-layer-shell-unstable-v1-protocol.o \
		$(BUILD_DIR)/xdg-shell-protocol.o \
		-o $(BUILD_DIR)/test_suite $(LDFLAGS)
	./$(BUILD_DIR)/test_suite

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%-client-protocol.h: $(PROTO_DIR)/%.xml | $(BUILD_DIR)
	$(WAYLAND_SCANNER) client-header $< $@

$(BUILD_DIR)/%-protocol.c: $(PROTO_DIR)/%.xml $(BUILD_DIR)/%-client-protocol.h | $(BUILD_DIR)
	$(WAYLAND_SCANNER) private-code $< $@

$(BUILD_DIR)/%.o: src/%.c $(PROTO_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(BUILD_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) /usr/bin/$(TARGET)
