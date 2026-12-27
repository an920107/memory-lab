# TI MSP430-GCC-OPENSOURCE full Linux x64 installer root (override via make MSP430_GCC_DIR=...)
MSP430_GCC_DIR ?= $(firstword $(wildcard /opt/ti/msp430-gcc $(HOME)/ti/msp430-gcc))
ifeq ($(MSP430_GCC_DIR),)
MSP430_GCC_DIR := /opt/ti/msp430-gcc
endif

MSP430_INC_DIR := $(MSP430_GCC_DIR)/include
MSP430_LIB_DIR := $(MSP430_GCC_DIR)/bin

CC        := $(MSP430_GCC_DIR)/bin/msp430-elf-gcc
OBJDUMP   := $(MSP430_GCC_DIR)/bin/msp430-elf-objdump
SIZE      := $(MSP430_GCC_DIR)/bin/msp430-elf-size
GDB       := $(MSP430_GCC_DIR)/bin/msp430-elf-gdb
GDB_AGENT := $(MSP430_GCC_DIR)/bin/gdb_agent_console
GDB_DAT   := $(MSP430_GCC_DIR)/msp430.dat
GDB_PORT  ?= 55000

BUILD_DIR := build
TARGET    := $(BUILD_DIR)/temp_fram.elf

SRCS := src/main.c \
        src/temp_sensor.c \
        src/fram_store.c \
        src/board.c \
        src/uart.c \
        src/lcd.c

OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)

CFLAGS := -mmcu=msp430fr4133 \
          -I$(MSP430_INC_DIR) \
          -Isrc \
          -Os -g -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections \
          -MMD -MP

LDFLAGS := -mmcu=msp430fr4133 \
           -L$(MSP430_INC_DIR) \
           -Wl,--gc-sections \
           -Wl,-Map=$(BUILD_DIR)/temp_fram.map

MSP430_ENV := LD_LIBRARY_PATH=$(MSP430_LIB_DIR):$(MSP430_GCC_DIR)/lib$(if $(LD_LIBRARY_PATH),:$(LD_LIBRARY_PATH))

define run_with_gdb_agent
	@LOG="$(BUILD_DIR)/gdb_agent.log"; \
	$(MSP430_ENV) stdbuf -oL $(GDB_AGENT) -p $(GDB_PORT) $(GDB_DAT) > "$$LOG" 2>&1 & \
	AGENT_PID=$$!; \
	trap 'kill $$AGENT_PID 2>/dev/null || true; wait $$AGENT_PID 2>/dev/null || true' EXIT INT TERM; \
	READY=0; \
	for i in $$(seq 1 100); do \
		if ! kill -0 $$AGENT_PID 2>/dev/null; then \
			echo "Error: gdb_agent_console exited early:"; \
			cat "$$LOG"; \
			exit 1; \
		fi; \
		if [ -n "$$(ss -ltnH 'sport = :$(GDB_PORT)')" ]; then \
			READY=1; \
			break; \
		fi; \
		sleep 0.1; \
	done; \
	if [ "$$READY" -ne 1 ]; then \
		echo "Error: gdb_agent_console did not listen on port $(GDB_PORT) in time:"; \
		cat "$$LOG"; \
		exit 1; \
	fi; \
	$(1)
endef

.PHONY: all clean flash monitor dump-fram

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) -o $@
	$(SIZE) $@

flash: $(TARGET)
	$(call run_with_gdb_agent,$(GDB) -q -batch -ex "target remote :$(GDB_PORT)" -ex "load" -ex "monitor reset" -ex "detach" -ex "quit" $(TARGET))

dump-fram: | $(BUILD_DIR)
	$(call run_with_gdb_agent,$(GDB) -q -batch -ex "target remote :$(GDB_PORT)" -ex "x/128xb 0x1800" -ex "detach" -ex "quit")

monitor:
	python3 scripts/monitor.py

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
