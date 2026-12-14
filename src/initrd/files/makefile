MAKEFLAGS=-s
.DEFAULT_GOAL := all

ROOT_DIR = "$(CURDIR)/root"

all: install

build:
# Uncomment below to actually build it. I need to update my libc on a lot of my toolchains, so that's a problem for later.
# 	@x86_64-wallos-gcc -z separate-code -z max-page-size=4096 -mno-red-zone $(ROOT_DIR)/test.c -o $(ROOT_DIR)/a.out
# 	@x86_64-wallos-gcc -z separate-code -z max-page-size=4096 -mno-red-zone $(ROOT_DIR)/test2.c -o $(ROOT_DIR)/a2.out
# 	@strip $(ROOT_DIR)/a.out
# 	@strip $(ROOT_DIR)/a2.out

# Copy files from ./root to $(OUTPUT_DIR)
install: build
	@echo "$(COLOR_CYAN)Copying files from $(ROOT_DIR) to $(MAKE_OUTPUT_DIR)$(END_COLOR)"
	@mkdir -p $(MAKE_OUTPUT_DIR)
	@cp -r $(ROOT_DIR)/* $(MAKE_OUTPUT_DIR)/
	@echo "$(COLOR_GREEN)Files copied successfully!$(END_COLOR)"

# Clean target (optional)
clean:
	@echo "$(COLOR_YELLOW)Nothing to clean up for 'files', skipping...$(END_COLOR)"