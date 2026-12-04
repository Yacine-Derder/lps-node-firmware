#include "mul_plan_protocol.h"
#include <string.h>
volatile unsigned failure;
__attribute__((noinline,noclone)) void costBegin(unsigned n){__asm volatile(""::"r"(n):"memory");}
__attribute__((noinline,noclone)) void costEnd(void){__asm volatile("":::"memory");}
__attribute__((noinline,noclone)) void costDone(void){__asm volatile("":::"memory");}
void _start(void){
 for(unsigned n=3;n<=4;n++)for(unsigned ff=0;ff<=1;ff++){
  mulRangingPlan_t p={0};mulScheduleLegacy(&p.broadcast,132,134,5);mulScheduleExperimental(&p.broadcast);
  p.broadcast.count=n;p.broadcast.ids[2]=133;if(n==4)p.broadcast.ids[3]=135;
  p.broadcast.periodMs=100;p.broadcast.txLeadUs=1000;p.broadcast.rxBudgetUs=2000;p.broadcast.rangingFlags=0;
  p.rlrCount=1;p.rlrs[0]=141;p.replyMs=5;mulRangingPlanTdma(&p);p.twrWindowMs=30;if(ff)p.enabled|=MUL_PLAN_FF;
  unsigned key=(n-3)*2+ff;mulTwrPacket_t packet={.type=mulTwrPoll,.id=0,.txTimestamp=123,.stamps={123}},out;uint8_t frame[90];
  static const uint32_t expected[]={0x2aed8a85,0x8f209da3,0x617ae520,0xec2b4b2a};
  costBegin(key*10);if(mulRangingPlanFingerprint(&p)!=expected[key])failure++;costEnd();
  costBegin(key*10+1);if(!mulPlanTwrEncode(frame,&p,0,&packet))failure++;costEnd();
  costBegin(key*10+2);if(!mulPlanTwrDecode(&p,0,0,frame,90,&out))failure++;costEnd();
#ifdef MUL_PLAN_TWR_BINDING
  mulPlanTwrBinding_t binding;uint8_t fast[90];
  costBegin(key*10+3);if(!mulPlanTwrBind(&binding,&p,0,0))failure++;costEnd();
  costBegin(key*10+4);if(!mulPlanTwrEncodeBound(fast,&binding,&packet))failure++;costEnd();
  costBegin(key*10+5);if(!mulPlanTwrDecodeBound(&binding,fast,90,&out))failure++;costEnd();
  if(memcmp(frame,fast,90))failure++;
#endif
 }
 /* Physical codec-6 configurations, including the 134 follower at slot 1. */
 for(unsigned count=1;count<=2;count++){
  mulRangingPlan_t p={
   .broadcast={.revision=1,.slotMs=5,.periodMs=100,.count=4,.profile=MUL_PROFILE_EXPERIMENTAL,
    .ids={132,134,133,135},.txLeadUs=1000,.rxBudgetUs=2000,.airtimeUs=1000,.guard100us=1},
   .kalmanBudgetMs=10,.twrWindowMs=30,.rlrCount=count,.rlrs={141,count==2?142:0},
   .enabled=MUL_PLAN_AA|MUL_PLAN_FF|MUL_PLAN_AR,.replyMs=5,.policy=MUL_PLAN_TDMA
  };
  static const uint8_t initiators[]={132,132,132,133,133,134,132,132,133,133,134,134,135,135};
  static const uint8_t responders[]={133,134,135,134,135,135,141,142,141,142,141,142,141,142};
  for(unsigned cycle=0;cycle<6+4*count;cycle++){
   mulRangingOperation_t op;
   unsigned pair=cycle<6?cycle:6+(cycle-6)*2/count;
   if(mulRangingPlanCount(&p,cycle)!=1||!mulRangingPlanOperation(&p,cycle,0,&op)||
      op.initiator!=initiators[pair]||op.responder!=responders[pair]||
      op.kind!=(cycle<3?MUL_PLAN_AA:cycle<6?MUL_PLAN_FF:MUL_PLAN_AR)||
      op.startUs!=29100||op.pollUs!=33100||op.endUs!=59100)failure++;
  }
  unsigned key=40+(count-1)*10;
  uint32_t expected=count==1?0xec2b4b2a:0xcd303f83;
  uint8_t reference[80],follower[80];
  mulMultiBroadcast_t decoded;
  mulRelation_t relation={.version=2,.maxAgeMs=1000,.epoch=1,.referenceSequence=7,.period10ms=10};
  costBegin(key);if(mulRangingPlanFingerprint(&p)!=expected)failure++;costEnd();
  if(mulPlanBroadcastEncode(reference,sizeof(reference),&p,0,7,123,NULL)!=40)failure++;
  costBegin(key+1);if(!mulPlanBroadcastDecode(&p,reference,40,&decoded))failure++;costEnd();
  if(decoded.slot!=0||decoded.packet.sequence!=7||decoded.packet.source[0]!=132)failure++;
  costBegin(key+2);if(mulPlanBroadcastEncode(follower,sizeof(follower),&p,1,7,319488123,&relation)!=80)failure++;costEnd();
#ifdef MUL_PLAN_RADIO_BINDING
  mulPlanRadio_t radio;
  uint8_t fast[80];
  costBegin(key+3);if(!mulPlanRadioBind(&radio,&p)||radio.fingerprint!=expected)failure++;costEnd();
  costBegin(key+4);if(!mulPlanBroadcastDecodeBound(&radio,reference,40,&decoded))failure++;costEnd();
  costBegin(key+5);if(mulPlanBroadcastEncodeBound(fast,sizeof(fast),&radio,1,7,319488123,&relation)!=80)failure++;costEnd();
  if(memcmp(follower,fast,80))failure++;
  if(mulPlanRadioBind(&radio,NULL)||mulPlanBroadcastDecodeBound(&radio,reference,40,&decoded))failure++;
#endif
  if(!mulPlanBroadcastDecode(&p,follower,80,&decoded)||decoded.slot!=1||
     decoded.packet.source[0]!=134||decoded.packet.txTimestamp!=319488123)failure++;
 }
 costDone();for(;;){}
}
