# onion_drawstat.prx — draw-call counter plugin for the OnionHEN Mod overlay.
#
# Same toolchain as examples/sprx_hello (clang + ld.lld + python3, no
# proprietary SDK) and the same linker script, CRT and packer, so there is one
# PRX recipe in this repo, not two.
#
# make -> build/onion_drawstat.prx, which the daemon build embeds (see
#         source/daemon/CMakeLists.txt): the DRAWS field then needs nothing
#         else loaded.

MODULE_NAME ?= OnionDrawStat
TARGET      ?= onion_drawstat.prx
BUILD_DIR   ?= build
EXAMPLE     ?= ../../examples/sprx_hello

SDK_VER     ?= 0x10590001
PPR_SDK     ?= 0x07000038
SDK_UNK     ?= 0x00000411

LLVM_BIN := $(firstword $(wildcard /opt/homebrew/opt/llvm@18/bin /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin))
ifneq ($(LLVM_BIN),)
  DEFAULT_CC := $(LLVM_BIN)/clang
  DEFAULT_LD := $(LLVM_BIN)/ld.lld
else ifdef PS5_PAYLOAD_SDK
  DEFAULT_CC := $(PS5_PAYLOAD_SDK)/bin/clang
  DEFAULT_LD := $(PS5_PAYLOAD_SDK)/bin/ld.lld
else
  DEFAULT_CC := clang
  DEFAULT_LD := ld.lld
endif
ifeq ($(origin CC),default)
  CC := $(DEFAULT_CC)
endif
ifeq ($(origin LD),default)
  LD := $(DEFAULT_LD)
endif
PYTHON ?= python3

CFLAGS := \
	--target=x86_64-pc-freebsd12-elf \
	-I../../source/include \
	-fPIC \
	-fvisibility=hidden \
	-ffreestanding \
	-fno-builtin \
	-fno-stack-protector \
	-fno-exceptions \
	-fno-asynchronous-unwind-tables \
	-O2 \
	-Wall -Wextra

STUB_CFLAGS := --target=x86_64-pc-freebsd12-elf -fPIC -ffreestanding -fno-builtin -O2

KERNEL_SO := $(BUILD_DIR)/libkernel.so
AGC_SO    := $(BUILD_DIR)/libSceAgcDriver.so
OBJS      := $(BUILD_DIR)/crtprx.o $(BUILD_DIR)/main.o
RAW_SO    := $(BUILD_DIR)/$(MODULE_NAME).so
OELF      := $(BUILD_DIR)/$(MODULE_NAME).oelf
OUT_PRX   := $(BUILD_DIR)/$(TARGET)

.PHONY: all clean

all: $(OUT_PRX)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(KERNEL_SO): stubs/libkernel_stub.c | $(BUILD_DIR)
	$(CC) $(STUB_CFLAGS) -c $< -o $(BUILD_DIR)/libkernel_stub.o
	$(LD) -shared -soname libkernel.prx -o $@ $(BUILD_DIR)/libkernel_stub.o

$(AGC_SO): stubs/libagcdriver_stub.c | $(BUILD_DIR)
	$(CC) $(STUB_CFLAGS) -c $< -o $(BUILD_DIR)/libagcdriver_stub.o
	$(LD) -shared -soname libSceAgcDriver.sprx -o $@ $(BUILD_DIR)/libagcdriver_stub.o

$(BUILD_DIR)/main.o: src/main.c ../../source/include/onion/drawstat.h ../../source/include/onion/pm4_count.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/crtprx.o: $(EXAMPLE)/src/crtprx.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(RAW_SO): $(OBJS) $(KERNEL_SO) $(AGC_SO) $(EXAMPLE)/prx.ld
	$(LD) -shared -Bsymbolic --hash-style=sysv -z max-page-size=0x4000 \
		--init=_init --fini=_fini \
		-T $(EXAMPLE)/prx.ld \
		-o $@ $(OBJS) $(KERNEL_SO) $(AGC_SO)

$(OUT_PRX): $(RAW_SO) $(EXAMPLE)/tools/elf2ps5prx.py
	$(PYTHON) $(EXAMPLE)/tools/elf2ps5prx.py \
		--module-name $(MODULE_NAME) \
		--sdk-ver $(SDK_VER) \
		--ppr-sdk $(PPR_SDK) \
		--sdk-unk $(SDK_UNK) \
		--oelf $(OELF) \
		$(RAW_SO) $@

clean:
	rm -rf $(BUILD_DIR)
