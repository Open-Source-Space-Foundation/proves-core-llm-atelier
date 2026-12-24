##@ Build Tools

.PHONY: download-bin
download-bin: uv

TOOLS_DIR ?= $(shell pwd)/bin
$(TOOLS_DIR):
	mkdir -p $(TOOLS_DIR)

### Tool Versions
UV_VERSION ?= 0.8.13

### uv & uvx
UV_DIR ?= $(TOOLS_DIR)/uv-$(UV_VERSION)
UV ?= $(UV_DIR)/uv
UVX ?= $(UV_DIR)/uvx
.PHONY: uv
uv: $(UV) ## Download uv
$(UV): $(TOOLS_DIR)
	@test -s $(UV) || { mkdir -p $(UV_DIR); n=0; \
	  until { curl -LsSf https://astral.sh/uv/$(UV_VERSION)/install.sh | UV_UNMANAGED_INSTALL=$(UV_DIR) sh > /dev/null; test -s $(UV); }; do \
	    n=$$((n + 1)); [ $$n -lt 5 ] || exit 1; \
	    echo "uv download failed, retry $$n of 4"; sleep $$((n * 5)); \
	  done; }

UV_RUN ?= $(UV) run --active
