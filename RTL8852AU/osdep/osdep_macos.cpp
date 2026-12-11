//
//  osdep_macos.cpp
//  RTL8852AU-macOS
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "osdep_macos.h"
#include "rtw_macos_log.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <os/log.h>

#include "../RtlUsbIo.hpp"

// --- Mémoire -------------------------------------------------------------------

// Le code Realtek passe une taille à free() que Linux ignore (kfree). Sous
// macOS, IOFree() avec une mauvaise taille peut faire paniquer le noyau : on
// garde la vraie taille dans un en-tête devant le bloc.
struct AllocHeader {
    uint64_t magic;
    uint64_t size;   // taille totale allouée, en-tête compris
};
static const uint64_t kAllocMagic = 0x52544c3838353241ULL; // "RTL8852A"

void *rtw_macos_malloc(uint32_t size)
{
    if (size == 0)
        return nullptr;
    uint64_t total = sizeof(AllocHeader) + static_cast<uint64_t>(size);
    AllocHeader *hdr = static_cast<AllocHeader *>(IOMallocZero(total));
    if (hdr == nullptr)
        return nullptr;
    hdr->magic = kAllocMagic;
    hdr->size = total;
    return hdr + 1;
}

void rtw_macos_free(void *buf, uint32_t size)
{
    if (buf == nullptr)
        return;
    AllocHeader *hdr = static_cast<AllocHeader *>(buf) - 1;
    if (hdr->magic != kAllocMagic) {
        // Pas un bloc à nous : on préfère une fuite à une panique.
        rtw_macos_log("free: bloc %p inconnu (taille %u), ignoré", buf, size);
        return;
    }
    hdr->magic = 0;
    IOFree(hdr, hdr->size);
}

// --- Temps ---------------------------------------------------------------------

void rtw_macos_delay_us(uint32_t us)
{
    IODelay(us);
}

void rtw_macos_sleep_ms(uint32_t ms)
{
    IOSleep(ms);
}

uint64_t rtw_macos_time_us(void)
{
    uint64_t abs, ns;
    clock_get_uptime(&abs);
    absolutetime_to_nanoseconds(abs, &ns);
    return ns / 1000;
}

// --- Verrous -------------------------------------------------------------------

void *rtw_macos_mutex_alloc(void)
{
    return IOLockAlloc();
}

void rtw_macos_mutex_free(void *m)
{
    if (m != nullptr)
        IOLockFree(static_cast<IOLock *>(m));
}

void rtw_macos_mutex_lock(void *m)
{
    if (m != nullptr)
        IOLockLock(static_cast<IOLock *>(m));
}

void rtw_macos_mutex_unlock(void *m)
{
    if (m != nullptr)
        IOLockUnlock(static_cast<IOLock *>(m));
}

void *rtw_macos_spinlock_alloc(void)
{
    return IOSimpleLockAlloc();
}

void rtw_macos_spinlock_free(void *l)
{
    if (l != nullptr)
        IOSimpleLockFree(static_cast<IOSimpleLock *>(l));
}

void rtw_macos_spinlock_lock(void *l)
{
    if (l != nullptr)
        IOSimpleLockLock(static_cast<IOSimpleLock *>(l));
}

void rtw_macos_spinlock_unlock(void *l)
{
    if (l != nullptr)
        IOSimpleLockUnlock(static_cast<IOSimpleLock *>(l));
}

// --- Messages ------------------------------------------------------------------
// Les messages du kext n'apparaissent pas dans `log show` : on garde les
// derniers dans un tampon circulaire que le driver publie dans ioreg.

static char logRing[RTW_LOG_LINES][RTW_LOG_LINE_LEN];
static uint32_t logNext;    // prochaine case à écrire
static uint32_t logCount;   // nombre total de messages reçus
static IOSimpleLock *logLock;

void rtw_macos_log_init(void)
{
    if (logLock == nullptr)
        logLock = IOSimpleLockAlloc();
    logNext = 0;
    logCount = 0;
}

void rtw_macos_log_fini(void)
{
    if (logLock != nullptr) {
        IOSimpleLockFree(logLock);
        logLock = nullptr;
    }
}

void rtw_macos_vlog(const char *fmt, va_list ap)
{
    char line[RTW_LOG_LINE_LEN];
    vsnprintf(line, sizeof(line), fmt, ap);

    // Le code Realtek termine souvent ses messages par \n.
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        line[--len] = '\0';

    os_log(OS_LOG_DEFAULT, "RTL8852AU: %{public}s", line);

    if (logLock == nullptr)
        return;
    IOSimpleLockLock(logLock);
    strlcpy(logRing[logNext], line, RTW_LOG_LINE_LEN);
    logNext = (logNext + 1) % RTW_LOG_LINES;
    logCount++;
    IOSimpleLockUnlock(logLock);
}

void rtw_macos_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    rtw_macos_vlog(fmt, ap);
    va_end(ap);
}

uint32_t rtw_macos_log_copy(char (*out)[RTW_LOG_LINE_LEN], uint32_t max)
{
    if (logLock == nullptr)
        return 0;

    IOSimpleLockLock(logLock);
    uint32_t n = logCount < RTW_LOG_LINES ? logCount : RTW_LOG_LINES;
    if (n > max)
        n = max;
    // Du plus ancien au plus récent.
    uint32_t first = (logNext + RTW_LOG_LINES - n) % RTW_LOG_LINES;
    for (uint32_t i = 0; i < n; i++)
        memcpy(out[i], logRing[(first + i) % RTW_LOG_LINES], RTW_LOG_LINE_LEN);
    IOSimpleLockUnlock(logLock);
    return n;
}

// --- Registres ------------------------------------------------------------------

volatile uint32_t rtw_macos_io_errors;
volatile uint32_t rtw_macos_io_last_error;
volatile uint32_t rtw_macos_io_last_addr;

static inline void ioCheck(IOReturn ret, uint32_t addr)
{
    if (ret != kIOReturnSuccess) {
        rtw_macos_io_errors++;
        rtw_macos_io_last_error = ret;
        rtw_macos_io_last_addr = addr;
    }
}

uint8_t rtw_macos_reg_r8(void *h, uint32_t addr)
{
    uint8_t val = 0;
    IOReturn ret = static_cast<RtlUsbIo *>(h)->read8(addr, &val);
    ioCheck(ret, addr);
    return ret == kIOReturnSuccess ? val : 0;
}

uint16_t rtw_macos_reg_r16(void *h, uint32_t addr)
{
    uint16_t val = 0;
    IOReturn ret = static_cast<RtlUsbIo *>(h)->read16(addr, &val);
    ioCheck(ret, addr);
    return ret == kIOReturnSuccess ? val : 0;
}

uint32_t rtw_macos_reg_r32(void *h, uint32_t addr)
{
    uint32_t val = 0;
    IOReturn ret = static_cast<RtlUsbIo *>(h)->read32(addr, &val);
    ioCheck(ret, addr);
    return ret == kIOReturnSuccess ? val : 0;
}

void rtw_macos_reg_w8(void *h, uint32_t addr, uint8_t val)
{
    ioCheck(static_cast<RtlUsbIo *>(h)->write8(addr, val), addr);
}

void rtw_macos_reg_w16(void *h, uint32_t addr, uint16_t val)
{
    ioCheck(static_cast<RtlUsbIo *>(h)->write16(addr, val), addr);
}

void rtw_macos_reg_w32(void *h, uint32_t addr, uint32_t val)
{
    ioCheck(static_cast<RtlUsbIo *>(h)->write32(addr, val), addr);
}

// --- USB -----------------------------------------------------------------------
// h est le drv_priv donné au code Realtek : notre RtlUsbIo.

uint32_t rtw_macos_usbctrl_vendorreq(void *h, uint8_t request, uint16_t value,
                                     uint16_t index, void *pdata, uint16_t len,
                                     uint8_t requesttype)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    uint32_t addr = (static_cast<uint32_t>(index) << 16) | value;

    // usbctrl_vendorreq() : requesttype 0x01 = lecture, sinon écriture.
    // Toutes les requêtes du code Realtek utilisent bRequest 0x05.
    if (io == nullptr || request != REALTEK_USB_VENQT_CMD_REQ)
        return 0;

    IOReturn ret = (requesttype == 0x01) ? io->readRaw(addr, pdata, len)
                                         : io->writeMem(addr, pdata, len);
    // Comme rtw_usb_control_msg() : nombre d'octets transférés.
    return ret == kIOReturnSuccess ? len : 0;
}

int rtw_macos_usb_tx(void *h, uint8_t *tx_buf_ptr, uint8_t bulk_id, uint32_t len,
                     uint8_t *pkt_data_buf)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    if (io == nullptr)
        return 0;

    IOReturn ret = io->bulkWrite(bulk_id, pkt_data_buf, len);
    if (ret != kIOReturnSuccess) {
        rtw_macos_log("bulk OUT %u (ep 0x%02x), %u octets : erreur 0x%x",
                      bulk_id, io->bulkOutAddress(bulk_id), len, ret);
        return 0;
    }
    return 1;
}
