// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace Common {

void* GetXmmPointer(void* ctx, u8 index);

void* GetRip(void* ctx);

/// The registers an SRT walker reads tables into (srt_walkers.h)
enum class WalkerRegister { Rdi, R10, Xmm0 };
/// Goes on @length bytes behind the instruction that faulted, with 0 in @reg. Nothing where
/// code is not x86-64.
void SkipRead(void* ctx, WalkerRegister reg, u64 length);

void IncrementRip(void* ctx, u64 length);

bool IsWriteError(void* ctx);
bool IsExecuteError(void* ctx);

} // namespace Common