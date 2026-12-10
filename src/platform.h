/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_PLATFORM_H
#define MINIMAP_PLATFORM_H
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef SRWLOCK PlatformRwLock;
#define PLATFORM_RWLOCK_INIT SRWLOCK_INIT
static inline void platform_rwlock_read(PlatformRwLock *lock) { AcquireSRWLockShared(lock); }
static inline void platform_rwlock_read_unlock(PlatformRwLock *lock) { ReleaseSRWLockShared(lock); }
static inline void platform_rwlock_write(PlatformRwLock *lock) { AcquireSRWLockExclusive(lock); }
static inline void platform_rwlock_write_unlock(PlatformRwLock *lock) { ReleaseSRWLockExclusive(lock); }
static inline void platform_yield(void) { SwitchToThread(); }
#else
#include <pthread.h>
#include <sched.h>

typedef pthread_rwlock_t PlatformRwLock;
#define PLATFORM_RWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
static inline void platform_rwlock_read(PlatformRwLock *lock) { pthread_rwlock_rdlock(lock); }
static inline void platform_rwlock_read_unlock(PlatformRwLock *lock) { pthread_rwlock_unlock(lock); }
static inline void platform_rwlock_write(PlatformRwLock *lock) { pthread_rwlock_wrlock(lock); }
static inline void platform_rwlock_write_unlock(PlatformRwLock *lock) { pthread_rwlock_unlock(lock); }
static inline void platform_yield(void) { sched_yield(); }
#endif
#endif
