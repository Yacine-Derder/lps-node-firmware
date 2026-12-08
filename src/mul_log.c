/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mul_log.h"
#include <string.h>
static volatile uint8_t level=mulLogNormal;
static const char *const names[]={"quiet","normal","debug"};
unsigned mulLogLevel(void){return level;}
void mulLogSetLevel(unsigned value){if(value<=mulLogDebug)level=value;}
const char *mulLogName(unsigned value){return value<=mulLogDebug?names[value]:"unknown";}
bool mulLogParse(const char *name,uint8_t *value){
 for(unsigned i=0;i<3;i++)if(!strcmp(name,names[i])){*value=i;return true;}
 return false;
}

#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>
#include <inttypes.h>
enum {offered,queued,emitted,dropped,used,peak,formatError,retry};
static mulLogRecord_t records[mulLogMr1Capacity+mulLogDiagCapacity];
static uint8_t head[2],tail[2],part,active;
static volatile uint32_t counters[logCount];
void mulLogCount(unsigned c){if(c<logCount){taskENTER_CRITICAL();counters[c]++;taskEXIT_CRITICAL();}}
uint32_t mulLogCounter(unsigned c){return c<logCount?counters[c]:0;}
void mulLogTimingCount(unsigned event,unsigned why){
 if(event==2)mulLogCount(why?logTxFail:logTxOk);
 if(event==3&&why<=2)mulLogCount(logKalman+why);
 if((event==5||event==6)&&why)mulLogCount(logPrepFail);
}
static bool wanted(const mulLogRecord_t *r){
#if MUL_RANGING_AUDIT
 if(r->event==8||r->event==9)return false;
#endif
 return r->event==9||r->event==11||level>=((r->event==8||r->event==10)?mulLogNormal:mulLogDebug);}
void mulLogPush(const mulLogRecord_t *r){
 if(!wanted(r))return;
 unsigned q=r->event<10,base=q?logSl1Offered:logMr1Offered;
 unsigned capacity=q?mulLogDiagCapacity:mulLogMr1Capacity;
 bool tracked=r->event<8||!q;
 taskENTER_CRITICAL();
 if(tracked)counters[base+offered]++;
 if(counters[base+used]==capacity) {
  counters[logDropped]++;
  if(tracked)counters[base+dropped]++;
 }else {
  records[head[q]+q*mulLogMr1Capacity]=*r;
  head[q]=(head[q]+1)&(capacity-1);
  if(tracked)counters[base+queued]++;
  uint32_t depth=++counters[base+used];
  if(depth>counters[base+peak])counters[base+peak]=depth;
 }
 taskEXIT_CRITICAL();
}

void mulLogStatus(unsigned page,char *line,unsigned capacity){
 static const char *const names[]={
  "tx_ok","tx_fail","slot_miss","kalman","postpone","backlog","overrun","prep_fail",
  "twr_ok","twr_fail","dropped","filtered","mr1_offered","mr1_queued","mr1_emitted",
  "mr1_dropped","mr1_used","mr1_peak","mr1_format","mr1_retry","sl1_offered","sl1_queued",
  "sl1_emitted","sl1_dropped","diag_used","diag_peak","sl1_format","sl1_retry",
  "other_format","other_retry"
 };
 if(page<logCount)snprintf(line,capacity,"LOG %s=%" PRIu32,names[page],mulLogCounter(page));
}
static __attribute__((noinline)) uint32_t rangeMm(uint64_t dtu) {
 return (dtu*UINT64_C(299792458000)+UINT64_C(31948800000))/UINT64_C(63897600000);
}
__attribute__((noinline)) void mulLogPoll(bool (*write)(const char *,unsigned)){
 static TickType_t last;
 static uint8_t summary;
 char line[128]; // Existing 127-byte wire bound, plus NUL.
 if(!write)return;

 // A started record owns the serializer. After a refused first line,
 // select again so an unstarted diagnostic cannot hold up a measurement.
 taskENTER_CRITICAL();
 unsigned q=part?active:!counters[logMr1Used];
 unsigned base=q?logSl1Offered:logMr1Offered;
 bool empty=!counters[base+used];
 taskEXIT_CRITICAL();
 if(empty){
  TickType_t now=xTaskGetTickCount();
  if(level==mulLogQuiet||(TickType_t)(now-last)<5000/portTICK_PERIOD_MS)return;
  mulLogStatus(summary,line,sizeof(line)-2);
  unsigned length=strlen(line);
  line[length++]='\r';line[length++]='\n';
  if(!write(line,length))mulLogCount(logOtherRetry);
  else if(++summary==logMr1Offered){summary=0;last=now;}
  return;
 }

 // Only main retires the front. The producer cannot overwrite it until
 // then, so serialization reads the slot in place with interrupts enabled.
 const mulLogRecord_t *r=&records[tail[q]+q*mulLogMr1Capacity];
 bool tracked=r->event<8||!q;
 bool filtered=q&&!part&&!wanted(r);
 bool invalid=false;
 if(!filtered) {
  int n=0;
  unsigned parts=r->event>=10?(MUL_RANGING_AUDIT?1:2):r->event>=8?1:4;
  if(r->event>=10&&(part||MUL_RANGING_AUDIT)) {
   uint64_t stamp=r->t[2],epoch=r->t[3];bool ok=r->event==10;
   n=snprintf(line,sizeof(line),"MR1 c=%" PRIu32 " i=%u j=%u l=%u t=%02X%08" PRIX32 " e=%08" PRIX32 "%08" PRIX32 " p=%08" PRIX32 " b=%u s=%u",
    r->cycle,r->initiator,r->responder,r->local,(unsigned)(stamp>>32),(uint32_t)stamp,
    (uint32_t)(epoch>>32),(uint32_t)epoch,(uint32_t)r->t[4],(unsigned)r->t[5],!ok);
   if(n>0&&(unsigned)n<sizeof(line)) {
    if(ok)n+=snprintf(line+n,sizeof(line)-n," mm=%" PRIu32 " raw=%" PRIu32 " q=%u why=ok\r\n",rangeMm(r->t[0]),rangeMm(r->t[1]),r->why);
    else n+=snprintf(line+n,sizeof(line)-n," why=%s\r\n",r->reason);
   }
  }
#if !MUL_RANGING_AUDIT
  else if(r->event==9||r->event==11)n=snprintf(line,sizeof(line),"MUL TWR: id=%" PRIu32 " result=FAILED reason=%s\r\n",r->cycle,r->reason);
  else if(r->event==8||r->event==10){
   uint32_t mm=rangeMm(r->t[0]);
   uint32_t raw=rangeMm(r->t[1]);
   n=snprintf(line,sizeof(line),"MUL TWR: id=%" PRIu32 " role=%s ref=0x%02X fol=0x%02X result=OK tof_dtu=%" PRIu32 " distance_m=%" PRIu32 ".%03" PRIu32 " power=%s raw_mm=%" PRIu32 "\r\n",
    r->cycle,(r->event==10?r->local!=r->initiator:r->local)?"RESP":"INIT",r->initiator,r->responder,(uint32_t)r->t[0],mm/1000,mm%1000,r->why?"APPLIED":"UNAVAILABLE",raw);
  }
#endif
  else{
   uint64_t a=r->t[2*part],b=r->t[2*part+1];
   n=snprintf(line,sizeof(line),"SL1 c=%" PRIu32 " l=%02X e=%u i=%u j=%u k=%u a=%02X%08" PRIX32 " b=%02X%08" PRIX32 " w=%u z=%" PRIu32 "\r\n",
    r->cycle,r->local,r->event,r->initiator,r->responder,part,(unsigned)(a>>32),(uint32_t)a,(unsigned)(b>>32),(uint32_t)b,r->why,mulLogCounter(logDropped));
  }
  invalid=n<=0||(unsigned)n>=sizeof(line);
  // A failed human-readable prefix must not suppress the MR1 behind it.
  bool legacy=r->event>=8&&q;
#if !MUL_RANGING_AUDIT
  legacy|=!q&&!part;
#endif
  if(invalid)mulLogCount(legacy?logOtherFormat:base+formatError);
  else if(!write(line,(unsigned)n)) {
   mulLogCount(legacy?logOtherRetry:base+retry);
   return;
  }
  if((!invalid||legacy)&&++part<parts) {
   active=q;
   return;
  }
 }
 part=0;
 taskENTER_CRITICAL();
 if(filtered)counters[logFiltered]++;
 if(tracked)counters[base+(filtered||invalid?dropped:emitted)]++;
 tail[q]=(tail[q]+1)&((q?mulLogDiagCapacity:mulLogMr1Capacity)-1);
 counters[base+used]--;
 taskEXIT_CRITICAL();
}
