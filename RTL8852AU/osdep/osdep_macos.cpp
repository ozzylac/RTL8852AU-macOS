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

// Les « spinlocks » Realtek deviennent des IOLock : sous macOS, allouer ou
// dormir en tenant un vrai spinlock fait paniquer le noyau, et la PHL le fait
// parfois (le noyau Linux le tolère en GFP_ATOMIC).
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

// --- Envoi : synchrone, puis recyclage différé du tampon --------------------
// Sous Linux, la fin d'URB appelle rtw_phl_recycle_tx_buf() puis
// rtw_phl_tx_req_notify() (usb_write_port_complete). Ici l'envoi est
// synchrone ; on rend le tampon depuis une tâche différée pour ne pas
// rentrer dans la PHL pendant qu'elle est dans phl_trx_*.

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
    return 0;
}

void rtw_macos_usb_set_phl(void *phl)
{
    g_phl = phl;
}

// Après rtw_phl_stop(), avant rtw_phl_trx_free() : plus de lecture en cours,
// et les tampons TX déjà envoyés sont rendus pendant que la PHL existe encore.
void rtw_macos_usb_quiesce(void)
{
    if (g_io != nullptr)
        g_io->cancelIn();
    if (g_txWork != nullptr) {
        void *w = g_txWork;
        g_txWork = nullptr;
        rtw_macos_work_free(w);   // attend la fin de la tâche
    }
    if (g_txLock != nullptr)
        txRecycleWork(nullptr);
    g_phl = nullptr;
}

void rtw_macos_usb_detach(void)
{
    rtw_macos_usb_quiesce();
    if (g_io != nullptr)
        g_io->setRxDone(nullptr, nullptr);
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

    IOReturn ret = io->bulkWrite(bulk_id, pkt_data_buf, len);
    if (ret != kIOReturnSuccess) {
        rtw_macos_tx_errors++;
        rtw_macos_log("bulk OUT %u (ep 0x%02x), %u octets : erreur 0x%x",
                      bulk_id, io->bulkOutAddress(bulk_id), len, ret);
        return 1;   // RTW_PHL_STATUS_FAILURE : la PHL reprend le tampon
    }
    rtw_macos_tx_count++;

    if (tx_buf_ptr != nullptr && g_txLock != nullptr) {
        IOLockLock(g_txLock);
        uint32_t next = (g_txHead + 1) % TX_RECYCLE_RING;
        bool full = next == g_txTail;
        if (!full) {
            g_txRing[g_txHead] = tx_buf_ptr;
            g_txHead = next;
        }
        IOLockUnlock(g_txLock);
        if (full)
            rtw_macos_log("file de recyclage TX pleine");
        void *w = g_txWork;
        if (w != nullptr)
            rtw_macos_work_schedule(w);
    }
    return 0;       // RTW_PHL_STATUS_SUCCESS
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
        rtw_macos_log("bulk IN %u : erreur 0x%x", pipe_idx, ret);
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
