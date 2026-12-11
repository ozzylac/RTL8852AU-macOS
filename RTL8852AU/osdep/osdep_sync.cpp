//
//  osdep_sync.cpp
//  RTL8852AU-macOS
//
//  Primitives d'exécution attendues par la PHL Realtek, avec la même
//  sémantique que leurs équivalents Linux (pltfm_ops_linux.h) :
//  timer_list, semaphore, completion, tasklet / work_struct, kthread.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "osdep_macos.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <mach/thread_act.h>

template <typename T>
static T *allocObject()
{
    return static_cast<T *>(IOMallocZero(sizeof(T)));
}

template <typename T>
static void freeObject(T *obj)
{
    IOFree(obj, sizeof(T));
}

static uint64_t deadlineFromMs(uint32_t ms)
{
    uint64_t deadline = 0;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    return deadline;
}

// --- thread_call ------------------------------------------------------------------
// Sans THREAD_CALL_OPTIONS_ONCE, relancer un thread_call pendant qu'il tourne
// démarre un nouveau thread. La tâche d'envoi USB, relancée à chaque paquet
// pendant qu'elle bloque, a ainsi rempli le groupe « high » (500 threads) :
// panique « thread_call group 'high' reached max thread cap ». Avec ONCE,
// la relance attend la fin de l'exécution en cours.

thread_call_t rtw_macos_call_alloc(thread_call_func_t fn, thread_call_param_t p0)
{
    return thread_call_allocate_with_options(fn, p0, THREAD_CALL_PRIORITY_KERNEL,
                                             THREAD_CALL_OPTIONS_ONCE);
}

// --- Minuteurs -------------------------------------------------------------------
// Un timer Linux annulé depuis son propre rappel ne doit pas s'attendre
// lui-même : thread_call_cancel_wait() paniquerait. On retient donc le thread
// qui exécute le rappel.

struct RtwTimer {
    thread_call_t call;
    void (*fn)(void *);
    void *ctx;
    thread_t running;
};

static void timerFire(thread_call_param_t p0, thread_call_param_t)
{
    RtwTimer *t = static_cast<RtwTimer *>(p0);
    t->running = current_thread();
    t->fn(t->ctx);
    t->running = nullptr;
}

void *rtw_macos_timer_alloc(void (*fn)(void *), void *ctx)
{
    RtwTimer *t = allocObject<RtwTimer>();
    if (t == nullptr)
        return nullptr;
    t->fn = fn;
    t->ctx = ctx;
    t->call = rtw_macos_call_alloc(timerFire, t);
    if (t->call == nullptr) {
        freeObject(t);
        return nullptr;
    }
    return t;
}

void rtw_macos_timer_set(void *p, uint32_t ms)
{
    RtwTimer *t = static_cast<RtwTimer *>(p);
    if (t == nullptr)
        return;
    // Comme mod_timer() : remplace une échéance déjà programmée.
    thread_call_enter_delayed(t->call, deadlineFromMs(ms));
}

void rtw_macos_timer_cancel(void *p, int wait)
{
    RtwTimer *t = static_cast<RtwTimer *>(p);
    if (t == nullptr)
        return;
    if (wait && t->running != current_thread())
        thread_call_cancel_wait(t->call);
    else
        thread_call_cancel(t->call);
}

void rtw_macos_timer_free(void *p)
{
    RtwTimer *t = static_cast<RtwTimer *>(p);
    if (t == nullptr)
        return;
    rtw_macos_timer_cancel(t, 1);
    if (t->running == current_thread()) {
        // Libéré depuis son propre rappel : on laisse fuir plutôt que paniquer.
        rtw_macos_log("timer %p libéré depuis son rappel, ignoré", t);
        return;
    }
    thread_call_free(t->call);
    freeObject(t);
}

// --- Sémaphores ---------------------------------------------------------------------

struct RtwSema {
    IOLock *lock;
    int count;
};

void *rtw_macos_sema_alloc(int count)
{
    RtwSema *s = allocObject<RtwSema>();
    if (s == nullptr)
        return nullptr;
    s->lock = IOLockAlloc();
    if (s->lock == nullptr) {
        freeObject(s);
        return nullptr;
    }
    s->count = count;
    return s;
}

void rtw_macos_sema_free(void *p)
{
    RtwSema *s = static_cast<RtwSema *>(p);
    if (s == nullptr)
        return;
    IOLockFree(s->lock);
    freeObject(s);
}

void rtw_macos_sema_up(void *p)
{
    RtwSema *s = static_cast<RtwSema *>(p);
    if (s == nullptr)
        return;
    IOLockLock(s->lock);
    s->count++;
    IOLockWakeup(s->lock, &s->count, true);
    IOLockUnlock(s->lock);
}

void rtw_macos_sema_down(void *p)
{
    RtwSema *s = static_cast<RtwSema *>(p);
    if (s == nullptr)
        return;
    IOLockLock(s->lock);
    while (s->count <= 0)
        IOLockSleep(s->lock, &s->count, THREAD_UNINT);
    s->count--;
    IOLockUnlock(s->lock);
}

// --- Événements (completion) -------------------------------------------------------

struct RtwEvent {
    IOLock *lock;
    int done;
};

void *rtw_macos_event_alloc(void)
{
    RtwEvent *e = allocObject<RtwEvent>();
    if (e == nullptr)
        return nullptr;
    e->lock = IOLockAlloc();
    if (e->lock == nullptr) {
        freeObject(e);
        return nullptr;
    }
    return e;
}

void rtw_macos_event_free(void *p)
{
    RtwEvent *e = static_cast<RtwEvent *>(p);
    if (e == nullptr)
        return;
    IOLockFree(e->lock);
    freeObject(e);
}

void rtw_macos_event_set(void *p)
{
    RtwEvent *e = static_cast<RtwEvent *>(p);
    if (e == nullptr)
        return;
    IOLockLock(e->lock);
    e->done++;
    IOLockWakeup(e->lock, &e->done, true);
    IOLockUnlock(e->lock);
}

void rtw_macos_event_reset(void *p)
{
    RtwEvent *e = static_cast<RtwEvent *>(p);
    if (e == nullptr)
        return;
    IOLockLock(e->lock);
    e->done = 0;
    IOLockUnlock(e->lock);
}

int rtw_macos_event_wait(void *p, uint32_t ms)
{
    RtwEvent *e = static_cast<RtwEvent *>(p);
    if (e == nullptr)
        return 0;

    int ok = 0;
    IOLockLock(e->lock);
    if (ms == 0) {
        while (e->done == 0)
            IOLockSleep(e->lock, &e->done, THREAD_UNINT);
    } else {
        uint64_t deadline = deadlineFromMs(ms);
        while (e->done == 0) {
            int r = IOLockSleepDeadline(e->lock, &e->done, deadline, THREAD_UNINT);
            if (r == THREAD_TIMED_OUT)
                break;
        }
    }
    if (e->done > 0) {
        e->done--;
        ok = 1;
    }
    IOLockUnlock(e->lock);
    return ok;
}

// --- Tâches différées (tasklet, work_struct) ----------------------------------------
// Un tasklet Linux ne tourne jamais en parallèle de lui-même : l'option ONCE
// (rtw_macos_call_alloc) l'assure ; runLock reste par sécurité.

struct RtwWork {
    thread_call_t call;
    void (*fn)(void *);
    void *arg;
    IOLock *runLock;
    thread_t running;
};

static void workFire(thread_call_param_t p0, thread_call_param_t)
{
    RtwWork *w = static_cast<RtwWork *>(p0);
    IOLockLock(w->runLock);
    w->running = current_thread();
    w->fn(w->arg);
    w->running = nullptr;
    IOLockUnlock(w->runLock);
}

void *rtw_macos_work_alloc(void (*fn)(void *), void *arg)
{
    RtwWork *w = allocObject<RtwWork>();
    if (w == nullptr)
        return nullptr;
    w->fn = fn;
    w->arg = arg;
    w->runLock = IOLockAlloc();
    w->call = rtw_macos_call_alloc(workFire, w);
    if (w->runLock == nullptr || w->call == nullptr) {
        if (w->call != nullptr)
            thread_call_free(w->call);
        if (w->runLock != nullptr)
            IOLockFree(w->runLock);
        freeObject(w);
        return nullptr;
    }
    return w;
}

void rtw_macos_work_schedule(void *p)
{
    RtwWork *w = static_cast<RtwWork *>(p);
    if (w != nullptr)
        thread_call_enter(w->call);   // déjà en attente : pas de doublon
}

void rtw_macos_work_free(void *p)
{
    RtwWork *w = static_cast<RtwWork *>(p);
    if (w == nullptr)
        return;
    if (w->running == current_thread()) {
        rtw_macos_log("tâche %p libérée depuis elle-même, ignorée", w);
        return;
    }
    thread_call_cancel_wait(w->call);
    thread_call_free(w->call);
    IOLockFree(w->runLock);
    freeObject(w);
}

// --- Threads (kthread) ---------------------------------------------------------------
// _os_thread_stop() lève le drapeau d'arrêt ; le thread finit par
// _os_thread_wait_stop(), qui attend _os_thread_deinit() (kthread_stop).

struct RtwThread {
    int (*fn)(void *);
    void *ctx;
    IOLock *lock;
    volatile bool stop;
    bool deinit;
    bool done;
};

static void threadMain(void *param, wait_result_t)
{
    RtwThread *t = static_cast<RtwThread *>(param);
    t->fn(t->ctx);

    IOLockLock(t->lock);
    t->done = true;
    IOLockWakeup(t->lock, &t->done, false);
    IOLockUnlock(t->lock);
    // t peut être libéré dès ici par rtw_macos_thread_deinit().

    thread_terminate(current_thread());
}

void *rtw_macos_thread_start(int (*fn)(void *), void *ctx, const char *name)
{
    RtwThread *t = allocObject<RtwThread>();
    if (t == nullptr)
        return nullptr;
    t->fn = fn;
    t->ctx = ctx;
    t->lock = IOLockAlloc();
    if (t->lock == nullptr) {
        freeObject(t);
        return nullptr;
    }

    thread_t th = nullptr;
    if (kernel_thread_start(threadMain, t, &th) != KERN_SUCCESS) {
        IOLockFree(t->lock);
        freeObject(t);
        return nullptr;
    }
    if (name != nullptr)
        thread_set_thread_name(th, name);
    thread_deallocate(th);
    return t;
}

void rtw_macos_thread_stop(void *p)
{
    RtwThread *t = static_cast<RtwThread *>(p);
    if (t != nullptr)
        t->stop = true;
}

int rtw_macos_thread_check_stop(void *p)
{
    RtwThread *t = static_cast<RtwThread *>(p);
    return t == nullptr || t->stop;
}

void rtw_macos_thread_wait_stop(void *p)
{
    RtwThread *t = static_cast<RtwThread *>(p);
    if (t == nullptr)
        return;
    IOLockLock(t->lock);
    while (!t->deinit)
        IOLockSleep(t->lock, &t->deinit, THREAD_UNINT);
    IOLockUnlock(t->lock);
}

void rtw_macos_thread_deinit(void *p)
{
    RtwThread *t = static_cast<RtwThread *>(p);
    if (t == nullptr)
        return;
    IOLockLock(t->lock);
    t->stop = true;
    t->deinit = true;
    IOLockWakeup(t->lock, &t->deinit, false);
    while (!t->done)
        IOLockSleep(t->lock, &t->done, THREAD_UNINT);
    IOLockUnlock(t->lock);

    IOLockFree(t->lock);
    freeObject(t);
}
