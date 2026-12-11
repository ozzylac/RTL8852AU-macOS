//
//  kmod_info.c
//  RTL8852AU-macOS
//
//  Équivalent du fichier généré par Xcode pour les kexts (_info.c).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include <mach/mach_types.h>

extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);

__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(io.github.ozzylac.RTL8852AU, MODULE_VERSION, _start, _stop)

__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
