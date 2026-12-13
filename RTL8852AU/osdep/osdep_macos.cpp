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

// --- Memory --------------------------------------------------------------------

// The Realtek code passes a size to free() that Linux ignores (kfree). On
// macOS, IOFree() with a wrong size can panic the kernel: keep the real
// size in a header in front of the block.
struct AllocHeader {
    uint64_t magic;
    uint64_t size;   // total allocated size, header included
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
        // Not one of our blocks: a leak is better than a panic.
        rtw_macos_log("free: unknown block %p (size %u), ignored", buf, size);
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

// Realtek "spinlocks" become IOLocks: on macOS, allocating or sleeping
// while holding a real spinlock panics the kernel, and the PHL sometimes
// does it (Linux tolerates it with GFP_ATOMIC).
void *rtw_macos_spinlock_alloc(void)
{
    return IOLockAlloc();
}

void rtw_macos_spinlock_free(void *l)
{
    if (l != nullptr)
        IOLockFree(static_cast<IOLock *>(l));
}

void rtw_macos_spinlock_lock(void *l)
{
    if (l != nullptr)
        IOLockLock(static_cast<IOLock *>(l));
}

void rtw_macos_spinlock_unlock(void *l)
{
    if (l != nullptr)
        IOLockUnlock(static_cast<IOLock *>(l));
}

// --- Messages ------------------------------------------------------------------
// Kext messages don't show up in `log show`: keep the latest ones in a
// ring buffer that the driver publishes in ioreg.

static char logRing[RTW_LOG_LINES][RTW_LOG_LINE_LEN];
static uint32_t logNext;    // next slot to write
static uint32_t logCount;   // total number of messages received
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

    // The Realtek code often ends its messages with \n.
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
    // Oldest to newest.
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
// h is the drv_priv given to the Realtek code: our RtlUsbIo.

uint32_t rtw_macos_usbctrl_vendorreq(void *h, uint8_t request, uint16_t value,
                                     uint16_t index, void *pdata, uint16_t len,
                                     uint8_t requesttype)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    uint32_t addr = (static_cast<uint32_t>(index) << 16) | value;

    // usbctrl_vendorreq(): requesttype 0x01 = read, otherwise write.
    // All Realtek requests use bRequest 0x05.
    if (io == nullptr || request != REALTEK_USB_VENQT_CMD_REQ)
        return 0;

    IOReturn ret = (requesttype == 0x01) ? io->readRaw(addr, pdata, len)
                                         : io->writeMem(addr, pdata, len);
    // Like rtw_usb_control_msg(): number of bytes transferred.
    return ret == kIOReturnSuccess ? len : 0;
}

// --- Send: synchronous, then deferred buffer recycling ----------------------
// On Linux, URB completion calls rtw_phl_recycle_tx_buf() then
// rtw_phl_tx_req_notify() (usb_write_port_complete). Here the send is
// synchronous; the buffer is returned from deferred work so we don't
// re-enter the PHL while it is inside phl_trx_*.

extern "C" {
int rtw_phl_recycle_tx_buf(void *phl, uint8_t *tx_buf_ptr);
int rtw_phl_tx_req_notify(void *phl);
void rtw_phl_post_in_complete(void *phl, void *rxobj, uint32_t inbuf_len,
                              uint8_t status_code);
}

#define TX_RECYCLE_RING 512

static void *g_phl;
static RtlUsbIo *g_io;
static IOLock *g_txLock;
static void *g_txWork;
static uint8_t *g_txRing[TX_RECYCLE_RING];
static uint32_t g_txHead, g_txTail;
volatile uint32_t rtw_macos_tx_count;
volatile uint32_t rtw_macos_tx_errors;

static void txRecycleWork(void *)
{
    void *phl = g_phl;
    bool any = false;

    for (;;) {
        IOLockLock(g_txLock);
        if (g_txHead == g_txTail) {
            IOLockUnlock(g_txLock);
            break;
        }
        uint8_t *buf = g_txRing[g_txTail];
        g_txTail = (g_txTail + 1) % TX_RECYCLE_RING;
        IOLockUnlock(g_txLock);

        if (phl != nullptr && buf != nullptr) {
            rtw_phl_recycle_tx_buf(phl, buf);
            any = true;
        }
    }
    if (any && phl != nullptr)
        rtw_phl_tx_req_notify(phl);
}

static void txQueueRecycle(uint8_t *tx_buf_ptr)
{
    if (tx_buf_ptr == nullptr || g_txLock == nullptr)
        return;
    IOLockLock(g_txLock);
    uint32_t next = (g_txHead + 1) % TX_RECYCLE_RING;
    bool full = next == g_txTail;
    if (!full) {
        g_txRing[g_txHead] = tx_buf_ptr;
        g_txHead = next;
    }
    IOLockUnlock(g_txLock);
    if (full)
        rtw_macos_log("TX recycle queue full");
    void *w = g_txWork;
    if (w != nullptr)
        rtw_macos_work_schedule(w);
}

static void txDone(void *ctx, void *txbuf, bool ok)
{
    if (!ok)
        rtw_macos_tx_errors++;
    txQueueRecycle(static_cast<uint8_t *>(txbuf));
}

static void rxDone(void *ctx, void *rxobj, uint32_t len, bool ok)
{
    void *phl = g_phl;
    if (phl != nullptr)
        rtw_phl_post_in_complete(phl, rxobj, len, ok ? 0 : 1);
}

int rtw_macos_usb_attach(void *h)
{
    g_io = static_cast<RtlUsbIo *>(h);
    g_txHead = g_txTail = 0;
    if (g_txLock == nullptr)
        g_txLock = IOLockAlloc();
    if (g_txWork == nullptr)
        g_txWork = rtw_macos_work_alloc(txRecycleWork, nullptr);
    if (g_txLock == nullptr || g_txWork == nullptr)
        return -1;
    g_io->setRxDone(rxDone, nullptr);
    g_io->setTxDone(txDone, nullptr);
    return 0;
}

void rtw_macos_usb_set_phl(void *phl)
{
    g_phl = phl;
}

// After rtw_phl_stop(), before rtw_phl_trx_free(): no read in progress,
// and already-sent TX buffers are returned while the PHL still exists.
void rtw_macos_usb_quiesce(void)
{
    if (g_io != nullptr) {
        g_io->cancelIn();
        g_io->cancelOut();    // in-flight TX buffers come back first
    }
    if (g_txWork != nullptr) {
        void *w = g_txWork;
        g_txWork = nullptr;
        rtw_macos_work_free(w);   // waits for the task to finish
    }
    if (g_txLock != nullptr)
        txRecycleWork(nullptr);
    g_phl = nullptr;
}

void rtw_macos_usb_detach(void)
{
    rtw_macos_usb_quiesce();
    if (g_io != nullptr) {
        g_io->setRxDone(nullptr, nullptr);
        g_io->setTxDone(nullptr, nullptr);
    }
    if (g_txLock != nullptr) {
        IOLockFree(g_txLock);
        g_txLock = nullptr;
    }
    g_io = nullptr;
}

int rtw_macos_usb_tx(void *h, uint8_t *tx_buf_ptr, uint8_t bulk_id, uint32_t len,
                     uint8_t *pkt_data_buf)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    if (io == nullptr)
        return 1;

    // Without a PHL buffer to give back, stay synchronous.
    IOReturn ret = tx_buf_ptr != nullptr
        ? io->bulkWriteAsync(bulk_id, pkt_data_buf, len, tx_buf_ptr)
        : io->bulkWrite(bulk_id, pkt_data_buf, len);
    if (ret != kIOReturnSuccess) {
        rtw_macos_tx_errors++;
        rtw_macos_log("bulk OUT %u (ep 0x%02x), %u bytes: error 0x%x",
                      bulk_id, io->bulkOutAddress(bulk_id), len, ret);
        return 1;   // RTW_PHL_STATUS_FAILURE: the PHL takes the buffer back
    }
    rtw_macos_tx_count++;
    return 0;       // RTW_PHL_STATUS_SUCCESS; recycled when the transfer ends
}

void rtw_macos_usb_cancel_out(void *h)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    if (io != nullptr)
        io->cancelOut();
}

uint8_t rtw_macos_usb_read_port(void *h, void *rxobj, uint8_t *inbuf,
                                uint32_t inbuf_len, uint8_t pipe_idx, uint8_t min_len)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    if (io == nullptr)
        return 1;
    IOReturn ret = io->readAsync(pipe_idx, rxobj, inbuf, inbuf_len);
    if (ret != kIOReturnSuccess) {
        rtw_macos_log("bulk IN %u: error 0x%x", pipe_idx, ret);
        return 1;
    }
    return 0;
}

void rtw_macos_usb_cancel_in(void *h)
{
    RtlUsbIo *io = static_cast<RtlUsbIo *>(h);
    if (io != nullptr)
        io->cancelIn();
}
