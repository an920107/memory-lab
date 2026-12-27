CLANG   := /opt/homebrew/opt/llvm/bin/clang
LD      := /opt/homebrew/opt/lld/bin/ld.lld
OBJDUMP := /opt/homebrew/opt/llvm/bin/llvm-objdump
SIZE    := /opt/homebrew/opt/llvm/bin/llvm-size
MSPDEBUG := /opt/homebrew/bin/mspdebug

BUILD_DIR := build
TARGET    := $(BUILD_DIR)/temp_fram.elf

CFLAGS := --target=msp430 \
          -mmcu=msp430fr4133 \
          -D__MSP430FR4133__ \
          -Isupport \
          -Os -Wall -Wextra -Werror \
          -ffreestanding -fno-builtin \
          -ffunction-sections -fdata-sections

ASFLAGS := --target=msp430 -mmcu=msp430fr4133

LDFLAGS := -T src/msp430fr4133_lld.ld \
           -L support \
           --gc-sections \
           -Map=$(BUILD_DIR)/temp_fram.map

.PHONY: all clean flash monitor dump-fram

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/startup.o: src/startup.S | $(BUILD_DIR)
	$(CLANG) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/main.o: src/main.c | $(BUILD_DIR)
	$(CLANG) $(CFLAGS) -c $< -o $@

$(TARGET): $(BUILD_DIR)/startup.o $(BUILD_DIR)/main.o src/msp430fr4133_lld.ld
	$(LD) $(LDFLAGS) $(BUILD_DIR)/startup.o $(BUILD_DIR)/main.o -o $@
	$(SIZE) $@

MSPDEBUG_ENV := DYLD_LIBRARY_PATH=/opt/homebrew/lib

flash: $(TARGET)
	$(MSPDEBUG_ENV) $(MSPDEBUG) tilib "prog $(TARGET)"

dump-fram:
	$(MSPDEBUG_ENV) $(MSPDEBUG) tilib "md 0x1800 128"

monitor:
	python3 scripts/monitor.py

clean:
	rm -rf $(BUILD_DIR)
