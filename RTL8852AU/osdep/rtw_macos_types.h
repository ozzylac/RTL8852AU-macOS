//
//  rtw_macos_types.h
//  RTL8852AU-macOS
//
//  Types de base attendus par le code Realtek (phl), pour le noyau macOS.
//  Injecté en tête de chaque fichier Realtek par le Makefile (-include).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_MACOS_TYPES_H
#define RTW_MACOS_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <sys/types.h>
#include <libkern/libkern.h>

typedef uint8_t  u8;
typedef int8_t   s8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint32_t u32;
typedef int32_t  s32;
typedef uint64_t u64;
typedef int64_t  s64;

#define __LITTLE_ENDIAN 1234

#include "rtw_basic_types.h"

/* Macro de log du cœur Linux, utilisée telle quelle dans fwdl.c */
#include "osdep_macos.h"
#define RTW_INFO(fmt, ...) rtw_macos_log(fmt, ##__VA_ARGS__)

/* include/linux/compiler_attributes.h */
#define fallthrough __attribute__((__fallthrough__))

#endif /* RTW_MACOS_TYPES_H */
