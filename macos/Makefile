# Makefile for MAC48GX
# Usage: make -f Makefile  (from the macos/ directory)

JNI  := ../app/src/main/jni
MAC  := .
BUILD := build

CC      := clang
VERSION := $(shell git describe --tags --abbrev=0 2>/dev/null || echo "dev")
# Universal binary requires universal SDL2. Use native arch by default.
# For universal: install universal SDL2, then set ARCH=-arch x86_64 -arch arm64
ARCH    :=
CFLAGS  := -std=gnu11 -O2 $(ARCH) \
           -I$(MAC) -I$(JNI) \
           -DMAC_BUILD=1 -DLINUX=1 -DSYSV_TIME=1 \
           -DAPP_VERSION='"$(VERSION)"' \
           $(shell sdl2-config --cflags) \
           -Wno-implicit-function-declaration \
           -Wno-incompatible-pointer-types \
           -Wno-int-conversion \
           -Wno-unused-variable \
           -Wno-unused-function \
           -Wno-deprecated-non-prototype

# FRAMEWORK_DIRS: space-separated list of .framework parent dirs to embed in the
# app bundle (used for universal builds with official SDL2 framework DMGs).
# Leave empty for Homebrew dylib builds.
FRAMEWORK_DIRS ?=
RPATH_FLAG     := $(if $(FRAMEWORK_DIRS),-rpath @executable_path/../Frameworks)

LDFLAGS := $(ARCH) $(shell sdl2-config --libs) -lSDL2_ttf -lpthread $(RPATH_FLAG)
# macOS has the math library in libSystem; Linux needs it named.
ifeq ($(shell uname -s),Linux)
LDFLAGS += -lm
endif

CORE_SRCS := \
    $(JNI)/actions.c \
    $(JNI)/binio.c \
    $(JNI)/debugger.c \
    $(JNI)/device.c \
    $(JNI)/disasm.c \
    $(JNI)/emulate.c \
    $(JNI)/errors.c \
    $(JNI)/init.c \
    $(JNI)/memory.c \
    $(JNI)/options.c \
    $(JNI)/register.c \
    $(JNI)/resources.c \
    $(JNI)/romio.c \
    $(JNI)/rpl.c \
    $(JNI)/serial.c \
    $(JNI)/timer.c

MAC_SRCS := \
    $(MAC)/main_sdl.c \
    $(MAC)/x48_sdl.c \
    $(MAC)/lcd_mac.c \
    $(MAC)/update_check.c \
    $(MAC)/update_verify.c

# Vendored Monocypher 4.0.2 (Ed25519 + BLAKE2b) to verify minisign signatures.
MONO_SRCS := $(MAC)/third_party/monocypher/monocypher.c \
             $(MAC)/third_party/monocypher/monocypher-ed25519.c

SRCS := $(CORE_SRCS) $(MAC_SRCS) $(MONO_SRCS)
UPDATE_TEST := $(BUILD)/update_test
OBJS := $(patsubst %.c,$(BUILD)/%.o,$(notdir $(SRCS)))

TARGET := $(BUILD)/MAC48GX

# Test build — no SDL2 dependency, uses test_harness.c instead of main_sdl.c
TEST_SRCS := $(CORE_SRCS) $(MAC)/x48_sdl.c $(MAC)/lcd_mac.c $(MAC)/test_harness.c
TEST_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(notdir $(TEST_SRCS)))

TEST_CFLAGS := -std=gnu11 -O2 \
               -I$(MAC) -I$(JNI) \
               -DMAC_BUILD=1 -DLINUX=1 -DSYSV_TIME=1 \
               -Wno-implicit-function-declaration \
               -Wno-incompatible-pointer-types \
               -Wno-int-conversion \
               -Wno-unused-variable \
               -Wno-unused-function \
               -Wno-deprecated-non-prototype

TEST_TARGET := $(BUILD)/MAC48GX-test

APP_NAME   := MAC48GX.app
APP_DIR    := $(BUILD)/$(APP_NAME)

.PHONY: all clean run test bundle dmg

all: $(BUILD) $(TARGET)

$(BUILD):
	mkdir -p $(BUILD)

# Generic rule: compile any .c → build/
$(BUILD)/%.o: $(JNI)/%.c
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(MAC)/third_party/monocypher/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(MAC)/%.c
	$(CC) $(CFLAGS) -c $< -o $@

ASSETS := ../app/src/main/assets

$(TARGET): $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@
	@echo "--- Built: $@"
	@# Copy data files next to binary so it can find them
	@cp -n $(JNI)/rom  $(BUILD)/rom  2>/dev/null || true
	@cp -n $(JNI)/ram  $(BUILD)/ram  2>/dev/null || true
	@cp -n $(ASSETS)/Asana-Math.ttf $(BUILD)/Asana-Math.ttf 2>/dev/null || true
	@test -f $(JNI)/hp48 && cp -n $(JNI)/hp48 $(BUILD)/hp48 2>/dev/null || true

run: all
	$(TARGET)

# Test target — compile test_harness.c with no SDL flags
$(BUILD)/test_harness.o: $(MAC)/test_harness.c
	$(CC) $(TEST_CFLAGS) -c $< -o $@

$(TEST_TARGET): $(TEST_OBJS)
	$(CC) $(TEST_OBJS) -lpthread -o $@
	@echo "--- Built: $@"
	@cp -n $(JNI)/rom  $(BUILD)/rom  2>/dev/null || true
	@cp -n $(JNI)/ram  $(BUILD)/ram  2>/dev/null || true

test: $(BUILD) $(TEST_TARGET) $(UPDATE_TEST)
	$(UPDATE_TEST)
	$(TEST_TARGET)

# macOS .app bundle — double-clickable, no terminal window
bundle: all
	@echo "--- Creating $(APP_NAME) bundle ($(VERSION)) ---"
	@mkdir -p "$(APP_DIR)/Contents/MacOS"
	@mkdir -p "$(APP_DIR)/Contents/Resources"
	@cp $(TARGET) "$(APP_DIR)/Contents/MacOS/MAC48GX"
	@sed 's/0\.1\.1/$(VERSION)/g' $(MAC)/Info.plist > "$(APP_DIR)/Contents/Info.plist"
	@cp $(MAC)/MAC48GX.icns "$(APP_DIR)/Contents/Resources/" 2>/dev/null || true
	@cp $(ASSETS)/Asana-Math.ttf "$(APP_DIR)/Contents/Resources/" 2>/dev/null || true
	@cp -n $(JNI)/rom "$(APP_DIR)/Contents/Resources/rom" 2>/dev/null || true
	@cp -n $(JNI)/ram "$(APP_DIR)/Contents/Resources/ram" 2>/dev/null || true
	@test -f $(JNI)/hp48 && cp -n $(JNI)/hp48 "$(APP_DIR)/Contents/Resources/hp48" 2>/dev/null || true
	@if [ -n "$(FRAMEWORK_DIRS)" ]; then \
		mkdir -p "$(APP_DIR)/Contents/Frameworks"; \
		for fdir in $(FRAMEWORK_DIRS); do \
			cp -R "$$fdir"/*.framework "$(APP_DIR)/Contents/Frameworks/"; \
		done; \
		echo "    Embedded frameworks from: $(FRAMEWORK_DIRS)"; \
	fi
	@echo "--- Built: $(APP_DIR)"
	@echo "    Open with: open $(APP_DIR)"
	@echo "    Or drag to /Applications"

# DMG installer image
DMG_NAME := MAC48GX-$(VERSION).dmg

dmg: bundle
	@echo "--- Creating $(DMG_NAME) ---"
	@rm -f "$(BUILD)/$(DMG_NAME)"
	@mkdir -p "$(BUILD)/dmg-staging"
	@cp -R "$(APP_DIR)" "$(BUILD)/dmg-staging/"
	@ln -sf /Applications "$(BUILD)/dmg-staging/Applications"
	@hdiutil create -volname "MAC48GX $(VERSION)" \
		-srcfolder "$(BUILD)/dmg-staging" \
		-ov -format UDZO \
		"$(BUILD)/$(DMG_NAME)" > /dev/null
	@rm -rf "$(BUILD)/dmg-staging"
	@echo "--- Built: $(BUILD)/$(DMG_NAME)"
	@echo "    Size: $$(du -h "$(BUILD)/$(DMG_NAME)" | cut -f1)"

clean:
	rm -rf $(BUILD)

# Signed-updater tests: minisign (real minisign fixtures), SHA-256, URL
# policy, the download -> verify flow with a throwaway key, and the
# check-at-startup preference. No SDL, no network.
$(UPDATE_TEST): $(MAC)/update_test.c $(MAC)/update_check.c $(MAC)/update_verify.c $(MONO_SRCS) | $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -I$(MAC) -DAPP_VERSION='"test"' $^ -lpthread -o $@

test-update: $(UPDATE_TEST)
	$(UPDATE_TEST)
.PHONY: test-update
