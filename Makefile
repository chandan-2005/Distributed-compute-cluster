CC      ?= cc
CFLAGS  := -std=gnu11 -Wall -Wextra -g -pthread -Icommon -MMD -MP
LDFLAGS := -pthread
BUILD   := build

COMMON_SRC    := $(wildcard common/*.c)
SCHEDULER_SRC := $(wildcard scheduler/*.c)
WORKER_SRC    := $(wildcard worker/*.c)
CLIENT_SRC    := $(wildcard client/*.c)

obj = $(patsubst %.c,$(BUILD)/%.o,$(1))
COMMON_OBJ := $(call obj,$(COMMON_SRC))

.PHONY: all clean scheduler worker client

all: scheduler worker client

scheduler: scheduler/scheduler

worker: worker/worker

client: client/client

scheduler/scheduler: $(call obj,$(SCHEDULER_SRC)) $(COMMON_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

worker/worker: $(call obj,$(WORKER_SRC)) $(COMMON_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

client/client: $(call obj,$(CLIENT_SRC)) $(COMMON_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)
	rm -f scheduler/scheduler worker/worker client/client

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
