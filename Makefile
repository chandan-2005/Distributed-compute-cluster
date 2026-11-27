CC      ?= cc
CFLAGS  := -std=gnu11 -Wall -Wextra -g -pthread -Icommon -Ischeduler -Iworker -Iclient -MMD -MP
LDFLAGS := -pthread
BUILD   := build
BIN     := bin

COMMON_SRC    := $(wildcard common/*.c)
SCHEDULER_SRC := $(wildcard scheduler/*.c)
WORKER_SRC    := $(wildcard worker/*.c)
CLIENT_SRC    := $(wildcard client/*.c)

obj = $(patsubst %.c,$(BUILD)/%.o,$(1))
COMMON_OBJ := $(call obj,$(COMMON_SRC))

.PHONY: all clean scheduler worker client
all: scheduler worker client

scheduler: $(BIN)/scheduler
worker:    $(BIN)/worker
client:    $(BIN)/client

$(BIN)/scheduler: $(call obj,$(SCHEDULER_SRC)) $(COMMON_OBJ)
	@mkdir -p $(BIN)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BIN)/worker: $(call obj,$(WORKER_SRC)) $(COMMON_OBJ)
	@mkdir -p $(BIN)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BIN)/client: $(call obj,$(CLIENT_SRC)) $(COMMON_OBJ)
	@mkdir -p $(BIN)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD) $(BIN)

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)