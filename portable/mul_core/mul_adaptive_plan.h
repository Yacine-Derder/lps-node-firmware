/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef MUL_ADAPTIVE_PLAN_H
#define MUL_ADAPTIVE_PLAN_H
#include "mul_ranging_plan.h"

#define MUL_ADAPTIVE_VERSION 1u
#define MUL_ADAPTIVE_LEAD_CYCLES 5u
#define MUL_ADAPTIVE_MAX_BYTES (32u + 2u * 4u * MUL_MAX_RLRS)

typedef struct {
 uint64_t referenceSession;
 uint32_t startCycle,stopCycle,revision,fingerprint,baselineFingerprint;
 uint8_t count,pair[4u*MUL_MAX_RLRS][2];
} mulAdaptivePlan_t;

typedef struct {
 bool staged;
 mulAdaptivePlan_t plan;
} mulAdaptiveStage_t;

/* Offline/staging API. No radio ownership, activation, persistence or transport. */
const char *mulAdaptivePlanDecode(const uint8_t *wire,size_t size,
                                 const mulRangingPlan_t *baseline,mulAdaptivePlan_t *out);
const char *mulAdaptiveStage(mulAdaptiveStage_t *stage,const mulRangingPlan_t *baseline,
                            const uint8_t *wire,size_t size,uint64_t session,uint32_t cycle);
bool mulAdaptiveStageFresh(mulAdaptiveStage_t *stage,uint64_t session,uint32_t cycle);
#endif
