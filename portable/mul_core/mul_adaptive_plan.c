/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mul_adaptive_plan.h"
#include <string.h>

static uint64_t readLe(const uint8_t *wire,unsigned bytes) {
 uint64_t value=0;
 for(unsigned i=0;i<bytes;i++)value|=(uint64_t)wire[i]<<(8*i);
 return value;
}

const char *mulAdaptivePlanDecode(const uint8_t *wire,size_t size,
                                 const mulRangingPlan_t *base,mulAdaptivePlan_t *out) {
 mulRangingBudget_t budget;
 if(!out||mulRangingPlanValidate(base,&budget)||mulRangingPlanVersion(base)!=MUL_PLAN_FF_VERSION||
    base->enabled!=(MUL_PLAN_AA|MUL_PLAN_AR|MUL_PLAN_FF)||base->broadcast.count!=4||
    base->broadcast.periodMs!=100||base->broadcast.slotMs!=5||base->replyMs!=5||
    base->kalmanBudgetMs!=10||base->twrWindowMs!=30||base->broadcast.txLeadUs!=1000||
    base->broadcast.rxBudgetUs!=2000||base->broadcast.airtimeUs!=1000||base->broadcast.guard100us!=1)
  return "unsupported codec 6 baseline";
 for(unsigned i=0;i<base->broadcast.count;i++)if(!base->broadcast.ids[i])return "adaptive ALR roster";
 for(unsigned i=0;i<base->rlrCount;i++)if(!base->rlrs[i])return "adaptive RLR roster";
 if(!wire||size!=32u+2u*budget.arPairs||memcmp(wire,"M3AR",4)||
    wire[4]!=MUL_ADAPTIVE_VERSION||wire[5]!=budget.arPairs||wire[6]||wire[7])
  return "adaptive header/length";
 mulAdaptivePlan_t plan={
  .baselineFingerprint=(uint32_t)readLe(wire+8,4),.referenceSession=readLe(wire+12,8),
  .startCycle=(uint32_t)readLe(wire+20,4),.revision=(uint32_t)readLe(wire+24,4),
  .fingerprint=(uint32_t)readLe(wire+size-4,4),.count=wire[5]
 };
 if(plan.baselineFingerprint!=mulRangingPlanFingerprint(base)||plan.fingerprint!=mulScheduleCrc(wire,size-4))
  return "adaptive CRC/baseline";
 unsigned rotation=budget.aaPairs+budget.ffPairs+budget.arPairs;
 if(!plan.referenceSession||!plan.revision||!plan.startCycle||plan.startCycle%rotation||
    plan.startCycle>UINT32_MAX-rotation)return "adaptive activation boundary";
 plan.stopCycle=plan.startCycle+rotation;
 for(unsigned i=0;i<plan.count;i++) {
  uint8_t anchor=wire[28+2*i],receiver=wire[29+2*i];
  if(!anchor&&!receiver)continue;
  if(!anchor||!receiver||mulScheduleIndex(&base->broadcast,anchor)<0)return "adaptive ALR";
  bool found=false;
  for(unsigned r=0;r<base->rlrCount;r++)if(base->rlrs[r]==receiver)found=true;
  if(!found)return "adaptive RLR";
  plan.pair[i][0]=anchor;
  plan.pair[i][1]=receiver;
 }
 *out=plan;
 return NULL;
}

bool mulAdaptiveStageFresh(mulAdaptiveStage_t *stage,uint64_t session,uint32_t cycle) {
 if(!stage||!stage->staged)return false;
 if(stage->plan.referenceSession!=session||cycle>=stage->plan.startCycle) {
  stage->staged=false;
  return false;
 }
 return true;
}

const char *mulAdaptiveStage(mulAdaptiveStage_t *stage,const mulRangingPlan_t *base,
                            const uint8_t *wire,size_t size,uint64_t session,uint32_t cycle) {
 if(!stage)return "missing stage";
 mulAdaptivePlan_t plan;
 const char *error=mulAdaptivePlanDecode(wire,size,base,&plan);
 if(error)return error;
 if(plan.referenceSession!=session||cycle>=plan.startCycle)return "stale adaptive candidate";
 if(mulAdaptiveStageFresh(stage,session,cycle)) {
  if(stage->plan.fingerprint==plan.fingerprint&&stage->plan.baselineFingerprint==plan.baselineFingerprint&&
     stage->plan.startCycle==plan.startCycle&&stage->plan.revision==plan.revision&&
     stage->plan.count==plan.count&&!memcmp(stage->plan.pair,plan.pair,sizeof(plan.pair)))return NULL;
  return "conflicting staged candidate";
 }
 if(plan.startCycle-cycle<MUL_ADAPTIVE_LEAD_CYCLES||
    plan.startCycle-cycle>plan.stopCycle-plan.startCycle+MUL_ADAPTIVE_LEAD_CYCLES-1)
  return "adaptive candidate outside staging horizon";
 stage->plan=plan;
 stage->staged=true;
 return NULL;
}
