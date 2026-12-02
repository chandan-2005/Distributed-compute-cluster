CC      ?= cc
CFLAGS  := -std=gnu11 -Wall -Wextra -g -pthread -Iinclude -MMD -MP
LDFLAGS := -pthread
BUILD   := build

APPS := scheduler worker client

COMMON_OBJ := $(patsubst src/%.c,$(BUILD)/%.o,$(wildcard src/common/*.c))

.PHONY: all clean $(APPS)
all: $(APPS)

# The executables are built in the repository root: ./scheduler ./worker ./client
define app_rule
$(1): $$(patsubst src/%.c,$$(BUILD)/%.o,$$(wildcard src/$(1)/*.c)) $$(COMMON_OBJ)
	$$(CC) $$^ -o $$@ $$(LDFLAGS)

# each app sees only its own headers (the apps reuse names such as args.h)
$$(BUILD)/$(1)/%.o: src/$(1)/%.c
	@mkdir -p $$(dir $$@)
	$$(CC) $$(CFLAGS) -Iinclude/$(1) -c $$< -o $$@
endef
$(foreach a,$(APPS),$(eval $(call app_rule,$(a))))

$(BUILD)/common/%.o: src/common/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD) $(APPS) bin

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
