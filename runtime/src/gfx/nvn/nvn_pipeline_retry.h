// SPDX-License-Identifier: GPL-3.0-or-later
// nvn_pipeline_retry.h: pipelines that failed because memory was short are built again. The caches keep a failed pipeline as null, so
// that one the driver refuses costs one attempt; a shortage passes, and without a retry whatever used it stayed missing until a restart.
// An entry keeps the round it failed in; once a later round began, the next draw or dispatch that asks for it builds it again.
#pragma once
#include <cstdint>

#include <volk.h>

namespace nxrt::nvn::be::gpu {

// Any thread, with the result of every pipeline creation: a shortage of memory makes a later round begin.
void pipeline_result(VkResult r);
// The present round. A new one begins kFirstWait presents after a shortage, twice that after each further one, kRounds times in all: a
// driver that reports a shader it cannot compile as a shortage does not cost an attempt for ever.
uint32_t pipeline_retry_round();

}  // namespace nxrt::nvn::be::gpu
