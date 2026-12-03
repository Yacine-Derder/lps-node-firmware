/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mul_adaptive_plan.h"
#include <assert.h>
#include <string.h>

static void rehash(uint8_t *wire,size_t size) {
 uint32_t crc=mulScheduleCrc(wire,size-4);
 for(unsigned i=0;i<4;i++)wire[size-4+i]=(uint8_t)(crc>>(8*i));
}

int main(void) {
 mulRangingPlan_t base={
  .broadcast={.revision=1,.slotMs=5,.periodMs=100,.count=4,.profile=MUL_PROFILE_EXPERIMENTAL,
   .ids={132,134,133,135},.txLeadUs=1000,.rxBudgetUs=2000,.airtimeUs=1000,.guard100us=1},
  .kalmanBudgetMs=10,.twrWindowMs=30,.rlrCount=2,.rlrs={141,142},.enabled=7,.replyMs=5,.policy=MUL_PLAN_TDMA
 };
 static const uint8_t golden[]={
  0x4d,0x33,0x41,0x52,1,8,0,0,0x83,0x3f,0x30,0xcd,1,0,0,0,0,0,0,0,14,0,0,0,2,0,0,0,
  132,141,132,142,133,141,133,142,134,141,134,142,135,141,135,142,0xfb,0x95,0xad,0x1f
 };
 assert(mulRangingPlanFingerprint(&base)==0xcd303f83);
 mulAdaptivePlan_t plan;
 assert(!mulAdaptivePlanDecode(golden,sizeof(golden),&base,&plan));
 assert(plan.startCycle==14&&plan.stopCycle==28&&plan.fingerprint==0x1fad95fb);
 mulAdaptiveStage_t stage={0};
 assert(mulAdaptiveStage(&stage,&base,golden,sizeof(golden),2,0));
 assert(mulAdaptiveStage(&stage,&base,golden,sizeof(golden),1,12));
 assert(!mulAdaptiveStage(&stage,&base,golden,sizeof(golden),1,0));
 assert(!mulAdaptiveStage(&stage,&base,golden,sizeof(golden),1,12));
 uint8_t other[sizeof(golden)];
 memcpy(other,golden,sizeof(other));
 other[28]=other[29]=0;
 rehash(other,sizeof(other));
 assert(!mulAdaptivePlanDecode(other,sizeof(other),&base,&plan));
 assert(mulAdaptiveStage(&stage,&base,other,sizeof(other),1,4));
 assert(mulAdaptiveStageFresh(&stage,1,13));
 assert(!mulAdaptiveStageFresh(&stage,1,14));
 assert(!mulAdaptiveStage(&stage,&base,other,sizeof(other),1,1));
 assert(!mulAdaptiveStageFresh(&stage,2,4));
 other[29]=132;
 rehash(other,sizeof(other));
 assert(mulAdaptivePlanDecode(other,sizeof(other),&base,&plan));
 memcpy(other,golden,sizeof(other));other[20]=15;rehash(other,sizeof(other));
 assert(mulAdaptivePlanDecode(other,sizeof(other),&base,&plan));
 memcpy(other,golden,sizeof(other));other[4]=2;rehash(other,sizeof(other));
 assert(mulAdaptivePlanDecode(other,sizeof(other),&base,&plan));
 assert(mulAdaptivePlanDecode(golden,sizeof(golden)-1,&base,&plan));
 base.rlrs[1]=0;base.rlrCount=1;
 assert(mulRangingPlanFingerprint(&base)==0xec2b4b2a);
 assert(mulAdaptivePlanDecode(golden,sizeof(golden),&base,&plan));
 return 0;
}
