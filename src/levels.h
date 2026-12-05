/* SPDX-License-Identifier: MIT */
#pragma once
#include <modtopia/modtopia.h>
#include <stdbool.h>
void levels_init(const MtHost *,MtMod *,uint64_t);
void levels_actor(MtHookCtx *,uint64_t,uint16_t,bool);
void levels_entry(MtHookCtx *);
int levels_hook(MtHookCtx *,void *);
void levels_dump(void);

void levels_health(void);
