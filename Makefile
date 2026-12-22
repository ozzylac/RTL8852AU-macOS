# RTL8852AU-macOS
# Builds the kext with the Xcode toolchain and MacKernelSDK.
#
#   make            -> build/RTL8852AU.kext
#   make app        -> build/RTL Wi-Fi.app
#   make rtlctl     -> build/rtlctl
#   make pkg        -> build/RTL-WiFi-<version>.pkg (app + rtlctl)
#   make clean

KEXT     := RTL8852AU
VERSION  := 0.0.4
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

# --- Realtek code (realtek/phl), settings taken from the Linux Makefile ------

RTL      := realtek/phl
MAC      := $(RTL)/hal_g6/mac

RTL_CFLAGS := $(COMMON) -std=gnu11 \
            -DPHL_PLATFORM_MACOS -DCONFIG_RTL8852A -DCONFIG_USB_HCI -DCONFIG_PHL_ARCH \
            -DCONFIG_CMD_DISP -DCONFIG_WIFI_6 -DUSE_TRUE_PHY -DCONFIG_RX_PSTS_PER_PKT \
            -DCONFIG_USB_TX_AGGREGATION -DCONFIG_USB_RX_AGGREGATION \
            -include $(SRC_DIR)/osdep/rtw_macos_types.h -I$(SRC_DIR)/osdep \
            -I$(RTL) -I$(RTL)/hal_g6 -I$(MAC) \
            -Wno-pointer-sign -Wno-sign-conversion -Wno-unused-variable \
            -Wno-unused-function -Wno-unused-but-set-variable

# Realtek source list (generated from phl/phl.mk)
include realtek/sources.mk

RTL_OBJS := $(patsubst %.c,$(BUILD)/rtl/%.o,$(RTL_SRCS))

# macOS C files built with the Realtek settings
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

# Command-line tool (user space)
$(BUILD)/rtlctl: tools/rtlctl.c
	@mkdir -p $(BUILD)
	xcrun clang -O2 -Wall -Wextra -mmacosx-version-min=12.0 -framework IOKit -framework CoreFoundation $< -o $@

rtlctl: $(BUILD)/rtlctl

# Menu-bar app (user space)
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

# Installer: the app in /Applications and rtlctl in /usr/local/bin.
# The kext is not in it: it goes into EFI/OC/Kexts (see the README).
PKG := $(BUILD)/RTL-WiFi-$(VERSION).pkg

pkg: app rtlctl
	rm -rf $(BUILD)/pkgroot $(BUILD)/RTLWiFi-component.pkg "$(PKG)"
	mkdir -p $(BUILD)/pkgroot/Applications $(BUILD)/pkgroot/usr/local/bin
	cp -R "$(APP)" $(BUILD)/pkgroot/Applications/
	cp $(BUILD)/rtlctl $(BUILD)/pkgroot/usr/local/bin/
	pkgbuild --analyze --root $(BUILD)/pkgroot $(BUILD)/components.plist
	plutil -replace 0.BundleIsRelocatable -bool NO $(BUILD)/components.plist
	pkgbuild --root $(BUILD)/pkgroot --identifier io.github.ozzylac.RTLWiFi.pkg \
		--component-plist $(BUILD)/components.plist \
		--version $(VERSION) --install-location / --scripts tools/pkg/scripts \
		$(BUILD)/RTLWiFi-component.pkg
	productbuild --package $(BUILD)/RTLWiFi-component.pkg "$(PKG)"
	rm -rf $(BUILD)/pkgroot $(BUILD)/RTLWiFi-component.pkg $(BUILD)/components.plist

.PHONY: app rtlctl pkg
