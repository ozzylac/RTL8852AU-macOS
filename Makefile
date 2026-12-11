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
CXXFLAGS := $(COMMON) -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -nostdinc++
LDFLAGS  := $(ARCH) -nostdlib -Xlinker -kext -Xlinker -export_dynamic \
            -L$(SDK_DIR)/Library/x86_64 -lkmod -lcc_kext

OBJS     := $(BUILD)/obj/RTL8852AU.o $(BUILD)/obj/RtlUsbIo.o $(BUILD)/obj/RtlPower.o $(BUILD)/obj/kmod_info.o
BUNDLE   := $(BUILD)/$(KEXT).kext

.PHONY: all clean

all: $(BUNDLE)

$(BUILD)/obj/%.o: $(SRC_DIR)/%.cpp $(SRC_DIR)/*.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUNDLE): $(OBJS) $(SRC_DIR)/Info.plist
	@rm -rf $@
	@mkdir -p $@/Contents/MacOS
	$(CXX) $(LDFLAGS) $(OBJS) -o $@/Contents/MacOS/$(KEXT)
	sed 's/@VERSION@/$(VERSION)/g' $(SRC_DIR)/Info.plist > $@/Contents/Info.plist
	plutil -lint $@/Contents/Info.plist
	codesign --force --sign - $@

clean:
	rm -rf $(BUILD)
