/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_PLATFORM_H
#define MINIMAP_PLATFORM_H
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static inline void platform_yield(void) { SwitchToThread(); }
#else
#include <sched.h>
static inline void platform_yield(void) { sched_yield(); }
#endif
#endif
