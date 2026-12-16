// POSIX threads
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "sched.h"
#include "time.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct __krnl_thread* pthread_t;
typedef uint32_t pthread_key_t;

typedef struct {
    size_t stack_size;
    size_t guard_size;
    void*  stack; // lowest address, NULL = allocated
    int    detached;
} pthread_attr_t;

typedef struct { uint32_t state; } pthread_once_t;
typedef struct { int kind; } pthread_mutexattr_t;
typedef struct { clockid_t clock; } pthread_condattr_t;
typedef struct { int unused; } pthread_rwlockattr_t;
typedef struct { int unused; } pthread_barrierattr_t;

typedef struct {
    uint32_t  word;
    int       kind;
    pthread_t owner; // of the recursive and error checking kinds
    uint32_t  depth;
} pthread_mutex_t;

typedef struct {
    uint32_t  sequence;
    uint32_t  waiters;
    clockid_t clock;
} pthread_cond_t;

typedef struct {
    uint32_t state; // readers, or all bits set for a writer
    uint32_t waiters;
} pthread_rwlock_t;

typedef struct {
    pthread_mutex_t lock;
    uint32_t        count, arrived, round, inside;
} pthread_barrier_t;

typedef struct { uint32_t word; } pthread_spinlock_t;

#define PTHREAD_CREATE_JOINABLE  0
#define PTHREAD_CREATE_DETACHED  1
#define PTHREAD_MUTEX_NORMAL     0
#define PTHREAD_MUTEX_RECURSIVE  1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT    PTHREAD_MUTEX_NORMAL
#define PTHREAD_PROCESS_PRIVATE  0
#define PTHREAD_PROCESS_SHARED   1
#define PTHREAD_BARRIER_SERIAL_THREAD (-1)
#define PTHREAD_STACK_MIN        16384
#define PTHREAD_DESTRUCTOR_ITERATIONS 4

#define PTHREAD_ONCE_INIT        { 0 }
#define PTHREAD_MUTEX_INITIALIZER { 0, PTHREAD_MUTEX_NORMAL, NULL, 0 }
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP { 0, PTHREAD_MUTEX_RECURSIVE, NULL, 0 }
#define PTHREAD_COND_INITIALIZER { 0, 0, CLOCK_REALTIME }
#define PTHREAD_RWLOCK_INITIALIZER { 0, 0 }

int       pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*entry)(void*), void* arg);
void      pthread_exit(void* result) __attribute__((noreturn));
int       pthread_join(pthread_t thread, void** result);
int       pthread_detach(pthread_t thread);
pthread_t pthread_self(void);
int       pthread_equal(pthread_t a, pthread_t b);
int       pthread_kill(pthread_t thread, int sig);
int       pthread_once(pthread_once_t* once, void (*init)(void));
int       pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void));

int pthread_attr_init(pthread_attr_t* attr);
int pthread_attr_destroy(pthread_attr_t* attr);
int pthread_attr_setdetachstate(pthread_attr_t* attr, int state);
int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* state);
int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size);
int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* size);
int pthread_attr_setguardsize(pthread_attr_t* attr, size_t size);
int pthread_attr_getguardsize(const pthread_attr_t* attr, size_t* size);
int pthread_attr_setstack(pthread_attr_t* attr, void* stack, size_t size);
int pthread_attr_getstack(const pthread_attr_t* attr, void** stack, size_t* size);

int pthread_mutexattr_init(pthread_mutexattr_t* attr);
int pthread_mutexattr_destroy(pthread_mutexattr_t* attr);
int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int kind);
int pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* kind);
int pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int shared); // ENOTSUP for shared ones
int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr);
int pthread_mutex_destroy(pthread_mutex_t* mutex);
int pthread_mutex_lock(pthread_mutex_t* mutex);
int pthread_mutex_trylock(pthread_mutex_t* mutex);
int pthread_mutex_timedlock(pthread_mutex_t* mutex, const struct timespec* until);
int pthread_mutex_unlock(pthread_mutex_t* mutex);

int pthread_condattr_init(pthread_condattr_t* attr);
int pthread_condattr_destroy(pthread_condattr_t* attr);
int pthread_condattr_setclock(pthread_condattr_t* attr, clockid_t clock);
int pthread_condattr_getclock(const pthread_condattr_t* attr, clockid_t* clock);
int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr);
int pthread_cond_destroy(pthread_cond_t* cond);
int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex);
int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex, const struct timespec* until);
int pthread_cond_signal(pthread_cond_t* cond);
int pthread_cond_broadcast(pthread_cond_t* cond);

int pthread_rwlock_init(pthread_rwlock_t* lock, const pthread_rwlockattr_t* attr);
int pthread_rwlock_destroy(pthread_rwlock_t* lock);
int pthread_rwlock_rdlock(pthread_rwlock_t* lock);
int pthread_rwlock_tryrdlock(pthread_rwlock_t* lock);
int pthread_rwlock_wrlock(pthread_rwlock_t* lock);
int pthread_rwlock_trywrlock(pthread_rwlock_t* lock);
int pthread_rwlock_unlock(pthread_rwlock_t* lock);

int pthread_barrier_init(pthread_barrier_t* barrier, const pthread_barrierattr_t* attr, unsigned count);
int pthread_barrier_destroy(pthread_barrier_t* barrier);
int pthread_barrier_wait(pthread_barrier_t* barrier);

int pthread_spin_init(pthread_spinlock_t* lock, int shared);
int pthread_spin_destroy(pthread_spinlock_t* lock);
int pthread_spin_lock(pthread_spinlock_t* lock);
int pthread_spin_trylock(pthread_spinlock_t* lock);
int pthread_spin_unlock(pthread_spinlock_t* lock);

int   pthread_key_create(pthread_key_t* key, void (*destructor)(void*));
int   pthread_key_delete(pthread_key_t key);
void* pthread_getspecific(pthread_key_t key);
int   pthread_setspecific(pthread_key_t key, const void* value);

struct __pthread_cleanup {
    void (*fn)(void*);
    void* arg;
    struct __pthread_cleanup* next;
};
void __pthread_cleanup_push(struct __pthread_cleanup* c);
void __pthread_cleanup_pop(struct __pthread_cleanup* c, int run);
#define pthread_cleanup_push(f, a) do { struct __pthread_cleanup __c = {(f), (a), NULL}; __pthread_cleanup_push(&__c)
#define pthread_cleanup_pop(run) __pthread_cleanup_pop(&__c, (run)); } while (0)

#ifdef __cplusplus
}
#endif
