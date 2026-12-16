// POSIX unnamed semaphores
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "time.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t value;
    uint32_t waiters;
} sem_t;

#define SEM_VALUE_MAX 0x7FFFFFFF

int sem_init(sem_t* sem, int shared, unsigned value); // shared ones are not supported (ENOSYS)
int sem_destroy(sem_t* sem);
int sem_wait(sem_t* sem);
int sem_trywait(sem_t* sem);
int sem_timedwait(sem_t* sem, const struct timespec* until);
int sem_post(sem_t* sem);
int sem_getvalue(sem_t* sem, int* value);

#ifdef __cplusplus
}
#endif
