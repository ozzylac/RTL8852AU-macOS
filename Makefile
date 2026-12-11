# RTL8852AU-macOS
# Compile le kext avec la toolchain d'Xcode et MacKernelSDK.
#
#   make            -> build/RTL8852AU.kext
#   make clean

KEXT     := RTL8852AU
VERSION  := 0.0.1
SRC_DIR  := RTL8852AU
BUILD    := build
SDK_DIR  := MacKernelSDK

SYSROOT  := $(shell xcrun --sdk macosx --show-sdk-path)
CC       := xcrun clang
CXX      := xcrun clang++

ARCH     := -arch x86_64 -mmacosx-version-min=10.15

COMMON   := $(ARCH) -isysroot $(SYSROOT) \
            -nostdinc -I$(SDK_DIR)/Headers \
            -mkernel -fno-builtin -fno-common -fno-stack-protector \
            -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
            -DMODULE_VERSION=\"$(VERSION)\" \
            -O2 -g -Wall -Wno-unused-parameter

CFLAGS   := $(COMMON) -std=gnu11
CXXFLAGS := $(COMMON) -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -nostdinc++ \
            -I$(SRC_DIR)/osdep
LDFLAGS  := $(ARCH) -nostdlib -Xlinker -kext -Xlinker -export_dynamic \
            -L$(SDK_DIR)/Library/x86_64 -lkmod -lcc_kext

# --- Code Realtek (realtek/phl), réglages repris du Makefile Linux ------------

RTL      := realtek/phl
MAC      := $(RTL)/hal_g6/mac

RTL_CFLAGS := $(COMMON) -std=gnu11 \
            -DPHL_PLATFORM_MACOS -DCONFIG_RTL8852A -DCONFIG_USB_HCI -DCONFIG_PHL_ARCH \
            -include $(SRC_DIR)/osdep/rtw_macos_types.h -I$(SRC_DIR)/osdep \
            -I$(RTL) -I$(RTL)/hal_g6 -I$(MAC) \
            -Wno-pointer-sign -Wno-sign-conversion -Wno-unused-variable \
            -Wno-unused-function -Wno-unused-but-set-variable

# phl/hal_g6/mac/mac.mk, pour CONFIG_RTL8852A et CONFIG_USB_HCI
MAC_SRCS := mac_ax.c \
            $(addprefix mac_ax/, addr_cam.c cmac_tx.c coex.c cpuio.c dbgpkg.c \
              dbgport_hw.c dbg_cmd.c dle.c efuse.c fwcmd.c fwdl.c fwofld.c gpio.c \
              hci_fc.c hdr_conv.c hw_seq.c h2c_agg.c hw.c hwamsdu.c init.c \
              la_mode.c mcc.c mport.c phy_rpt.c power_saving.c pwr.c p2p.c role.c \
              rx_filter.c rx_forwarding.c ser.c security_cam.c sounding.c status.c \
              tblupd.c tcpip_checksum_offload.c trx_desc.c trxcfg.c twt.c wowlan.c \
              flash.c spatial_reuse.c pwr_seq_func.c phy_misc.c _usb.c) \
            $(addprefix mac_ax/mac_8852a/, gpio_8852a.c init_8852a.c \
              pwr_seq_8852a.c _usb_8852a.c) \
            $(addprefix fw_ax/rtl8852a/, hal8852a_fw.c hal8852a_fw_log.c)

RTL_OBJS := $(patsubst %.c,$(BUILD)/rtl/%.o,$(MAC_SRCS))

# Fichiers C macOS compilés avec les réglages Realtek
OSDEP_C  := hal_bb_macos.c rtw_mac_glue.c
RTL_OBJS += $(patsubst %.c,$(BUILD)/rtl/osdep/%.o,$(OSDEP_C))
RTL_HDRS := $(shell find $(RTL) -name '*.h') $(wildcard $(SRC_DIR)/osdep/*.h)

# --- Kext ----------------------------------------------------------------------

OBJS     := $(BUILD)/obj/RTL8852AU.o $(BUILD)/obj/RtlUsbIo.o $(BUILD)/obj/RtlPower.o \
            $(BUILD)/obj/osdep_macos.o $(BUILD)/obj/kmod_info.o
BUNDLE   := $(BUILD)/$(KEXT).kext

.PHONY: all clean

all: $(BUNDLE)

$(BUILD)/obj/%.o: $(SRC_DIR)/%.cpp $(SRC_DIR)/*.hpp $(SRC_DIR)/osdep/*.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/%.o: $(SRC_DIR)/osdep/%.cpp $(SRC_DIR)/osdep/*.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/rtl/%.o: $(MAC)/%.c $(RTL_HDRS)
	@mkdir -p $(dir $@)
	@echo "CC   $<"
	@$(CC) $(RTL_CFLAGS) -c $< -o $@

$(BUILD)/rtl/osdep/%.o: $(SRC_DIR)/osdep/%.c $(RTL_HDRS)
	@mkdir -p $(dir $@)
	@echo "CC   $<"
	@$(CC) $(RTL_CFLAGS) -c $< -o $@

$(BUNDLE): $(OBJS) $(RTL_OBJS) $(SRC_DIR)/Info.plist
	@rm -rf $@
	@mkdir -p $@/Contents/MacOS
	$(CXX) $(LDFLAGS) $(OBJS) $(RTL_OBJS) -o $@/Contents/MacOS/$(KEXT)
	sed 's/@VERSION@/$(VERSION)/g' $(SRC_DIR)/Info.plist > $@/Contents/Info.plist
	plutil -lint $@/Contents/Info.plist
	codesign --force --sign - $@

clean:
	rm -rf $(BUILD)
