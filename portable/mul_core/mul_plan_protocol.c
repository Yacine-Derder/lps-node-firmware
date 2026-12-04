/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mul_plan_protocol.h"
#include <string.h>
static uint32_t hash(const uint8_t *b){return (uint32_t)b[0]|((uint32_t)b[1]<<8)|((uint32_t)b[2]<<16)|((uint32_t)b[3]<<24);}
static void putHash(uint8_t *b,uint32_t n){for(unsigned i=0;i<4;i++)b[i]=(uint8_t)(n>>(8*i));}
bool mulPlanRadioBind(mulPlanRadio_t *radio,const mulRangingPlan_t *p) {
 *radio=(mulPlanRadio_t){0};
 if(mulRangingPlanValidate(p,NULL))return false;
 *radio=(mulPlanRadio_t){.plan=p,.fingerprint=mulRangingPlanFingerprint(p)};
 return true;
}
size_t mulPlanBroadcastEncodeBound(uint8_t *out,size_t capacity,const mulPlanRadio_t *radio,
 unsigned slot,uint32_t cycle,uint64_t tx,const mulRelation_t *r) {
 if(!radio->plan)return 0;
 return mulMultiBroadcastEncodeIdentity(out,capacity,&radio->plan->broadcast,slot,cycle,tx,r,
  MUL_PLAN_RADIO_VERSION,radio->fingerprint);
}
bool mulPlanBroadcastDecodeBound(const mulPlanRadio_t *radio,const uint8_t *frame,size_t n,mulMultiBroadcast_t *out) {
 return radio->plan&&mulMultiBroadcastDecodeIdentity(&radio->plan->broadcast,frame,n,out,
  MUL_PLAN_RADIO_VERSION,radio->fingerprint);
}
size_t mulPlanBroadcastEncode(uint8_t *out,size_t capacity,const mulRangingPlan_t *p,unsigned slot,uint32_t cycle,uint64_t tx,const mulRelation_t *r) {
 mulPlanRadio_t radio;
 return mulPlanRadioBind(&radio,p)?mulPlanBroadcastEncodeBound(out,capacity,&radio,slot,cycle,tx,r):0;
}
bool mulPlanBroadcastDecode(const mulRangingPlan_t *p,const uint8_t *frame,size_t n,mulMultiBroadcast_t *out) {
 mulPlanRadio_t radio;
 return mulPlanRadioBind(&radio,p)&&mulPlanBroadcastDecodeBound(&radio,frame,n,out);
}
bool mulPlanOperationNetwork(const mulRangingPlan_t *p,uint32_t cycle,unsigned index,mulNetwork_t *network) {
 mulRangingOperation_t op;if(!network||!mulRangingPlanOperation(p,cycle,index,&op))return false;
 if(!mulNetworkInit(network,op.initiator,op.responder))return false;
 network->slotMs=p->broadcast.slotMs;return true;
}
bool mulPlanTwrBind(mulPlanTwrBinding_t *b,const mulRangingPlan_t *p,uint32_t cycle,unsigned index) {
 if(!b||!mulPlanOperationNetwork(p,cycle,index,&b->network))return false;
 b->fingerprint=mulRangingPlanFingerprint(p);b->cycle=cycle;b->operation=(uint8_t)index;return true;
}
bool mulPlanTwrEncodeBound(uint8_t out[MUL_MULTI_TWR_BYTES],const mulPlanTwrBinding_t *b,const mulTwrPacket_t *packet) {
 if(!out||!b||!packet||packet->id!=b->cycle||!mulTwrEncodeNetwork(&b->network,out,packet))return false;
 out[24]+=8;out[84]=MUL_PLAN_RADIO_VERSION;out[85]=b->operation;putHash(out+86,b->fingerprint);return true;
}
bool mulPlanTwrDecodeBound(const mulPlanTwrBinding_t *b,const uint8_t *frame,size_t n,mulTwrPacket_t *out) {
 if(!b||!frame||!out||n!=MUL_MULTI_TWR_BYTES||frame[84]!=MUL_PLAN_RADIO_VERSION||frame[85]!=b->operation||frame[24]<0x18||frame[24]>0x1c||hash(frame+86)!=b->fingerprint)return false;
 uint8_t base[MUL_TWR_FRAME_LENGTH];memcpy(base,frame,sizeof(base));base[24]-=8;mulTwrPacket_t packet;
 if(!mulTwrDecodeNetwork(&b->network,base,sizeof(base),&packet)||packet.id!=b->cycle)return false;
 *out=packet;return true;
}
bool mulPlanTwrEncode(uint8_t out[MUL_MULTI_TWR_BYTES],const mulRangingPlan_t *p,unsigned index,const mulTwrPacket_t *packet) {
 mulNetwork_t network;if(!out||!packet||!mulPlanOperationNetwork(p,packet->id,index,&network)||!mulTwrEncodeNetwork(&network,out,packet))return false;
 out[24]+=8;out[84]=MUL_PLAN_RADIO_VERSION;out[85]=(uint8_t)index;putHash(out+86,mulRangingPlanFingerprint(p));return true;
}
bool mulPlanTwrDecode(const mulRangingPlan_t *p,uint32_t cycle,unsigned index,const uint8_t *frame,size_t n,mulTwrPacket_t *out) {
 if(!frame||!out||n!=MUL_MULTI_TWR_BYTES||frame[84]!=MUL_PLAN_RADIO_VERSION||frame[85]!=index||frame[24]<0x18||frame[24]>0x1c||hash(frame+86)!=mulRangingPlanFingerprint(p))return false;
 mulNetwork_t network;if(!mulPlanOperationNetwork(p,cycle,index,&network))return false;
 uint8_t base[MUL_TWR_FRAME_LENGTH];memcpy(base,frame,sizeof(base));base[24]-=8;mulTwrPacket_t packet;
 if(!mulTwrDecodeNetwork(&network,base,sizeof(base),&packet)||packet.id!=cycle)return false;
 *out=packet;return true;
}
