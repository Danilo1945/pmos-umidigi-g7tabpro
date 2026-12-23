CC ?= gcc
WAYLAND_SCANNER ?= wayland-scanner
PKG_CONFIG ?= pkg-config

UNAME_M := $(shell uname -m)
ARCH_FLAGS :=
ifeq ($(UNAME_M),aarch64)
  ARCH_FLAGS := -march=armv8-a
endif

CFLAGS := -std=c11 -O2 $(ARCH_FLAGS) -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE \
          -Ibuild $(shell $(PKG_CONFIG) --cflags wayland-client cairo)
LDFLAGS := $(shell $(PKG_CONFIG) --libs wayland-client cairo) -lm

PROTO_DIR := ../tablet-osk-suite/protocols
BUILD_DIR := build

PROTO_SRCS := \
	$(BUILD_DIR)/wlr-layer-shell-unstable-v1-protocol.c \
	$(BUILD_DIR)/xdg-shell-protocol.c

PROTO_HDRS := \
	$(BUILD_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h \
	$(BUILD_DIR)/xdg-shell-client-protocol.h

OBJS := $(BUILD_DIR)/main.o \
        $(BUILD_DIR)/wlr-layer-shell-unstable-v1-protocol.o \
        $(BUILD_DIR)/xdg-shell-protocol.o

TARGET := tablet-rotate-suggest

.PHONY: all clean install
.PRECIOUS: $(PROTO_HDRS) $(PROTO_SRCS)

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%-client-protocol.h: $(PROTO_DIR)/%.xml | $(BUILD_DIR)
	$(WAYLAND_SCANNER) client-header $< $@

$(BUILD_DIR)/%-protocol.c: $(PROTO_DIR)/%.xml $(BUILD_DIR)/%-client-protocol.h | $(BUILD_DIR)
	$(WAYLAND_SCANNER) private-code $< $@

$(BUILD_DIR)/main.o: src/main.c $(PROTO_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(BUILD_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) /usr/bin/$(TARGET)
