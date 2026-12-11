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
            -DCONFIG_CMD_DISP -DCONFIG_WIFI_6 -DUSE_TRUE_PHY -DCONFIG_RX_PSTS_PER_PKT \
            -include $(SRC_DIR)/osdep/rtw_macos_types.h -I$(SRC_DIR)/osdep \
            -I$(RTL) -I$(RTL)/hal_g6 -I$(MAC) \
            -Wno-pointer-sign -Wno-sign-conversion -Wno-unused-variable \
            -Wno-unused-function -Wno-unused-but-set-variable

# Liste des fichiers Realtek (générée depuis phl/phl.mk)
include realtek/sources.mk

RTL_OBJS := $(patsubst %.c,$(BUILD)/rtl/%.o,$(RTL_SRCS))

# Fichiers C macOS compilés avec les réglages Realtek
OSDEP_C  := rtw_core_macos.c rtw_mlme_macos.c rtw_wpa_crypto.c
RTL_OBJS += $(patsubst %.c,$(BUILD)/rtl/osdep/%.o,$(OSDEP_C))
RTL_HDRS := $(shell find $(RTL) -name '*.h') $(wildcard $(SRC_DIR)/osdep/*.h)

# --- Kext ----------------------------------------------------------------------

OBJS     := $(BUILD)/obj/RTL8852AU.o $(BUILD)/obj/RtlUsbIo.o $(BUILD)/obj/RtlPower.o \
            $(BUILD)/obj/osdep_macos.o $(BUILD)/obj/osdep_sync.o $(BUILD)/obj/kmod_info.o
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

$(BUILD)/rtl/%.o: $(RTL)/%.c $(RTL_HDRS)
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

# Outil en ligne de commande (espace utilisateur)
$(BUILD)/rtlctl: tools/rtlctl.c
	@mkdir -p $(BUILD)
	xcrun clang -O2 -Wall -Wextra -mmacosx-version-min=12.0 -framework IOKit -framework CoreFoundation $< -o $@

rtlctl: $(BUILD)/rtlctl

# App de barre de menus (espace utilisateur)
APP := $(BUILD)/RTL Wi-Fi.app

app: $(BUILD)/RTLWiFi.stamp

APP_SRCS := $(wildcard app/RTLWiFi/*.swift)

APP_STRINGS := $(wildcard app/RTLWiFi/Resources/*.lproj/Localizable.strings)

$(BUILD)/RTLWiFi.stamp: $(APP_SRCS) $(APP_STRINGS) app/RTLWiFi/Info.plist
	@mkdir -p "$(APP)/Contents/MacOS"
	xcrun swiftc -O -swift-version 5 -target x86_64-apple-macos13.0 \
		$(APP_SRCS) -o "$(APP)/Contents/MacOS/RTLWiFi"
	sed 's/@VERSION@/$(VERSION)/g' app/RTLWiFi/Info.plist > "$(APP)/Contents/Info.plist"
	plutil -lint "$(APP)/Contents/Info.plist"
	rm -rf "$(APP)/Contents/Resources" && mkdir -p "$(APP)/Contents/Resources"
	cp -R app/RTLWiFi/Resources/*.lproj "$(APP)/Contents/Resources/"
	codesign --force --sign - "$(APP)"
	@touch $@

.PHONY: app rtlctl
