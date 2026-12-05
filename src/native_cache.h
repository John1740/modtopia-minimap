/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_NATIVE_CACHE_H
#define MINIMAP_NATIVE_CACHE_H
#include <modtopia/modtopia.h>
#include <stdbool.h>
int native_cache_init(const MtHost *, MtMod *, uint64_t);
void native_cache_frame(uint64_t);
void native_cache_dump(const char *);
void native_cache_bind(MtHookCtx *);
void native_cache_reset(uint64_t, bool);
void native_cache_forget(uint64_t);
#endif
