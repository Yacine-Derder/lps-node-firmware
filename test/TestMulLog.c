/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mul_log.h"
#include "unity.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>
static TickType_t tick;
static char output[8192];static bool writable;
static uint32_t baseline[logCount];
TickType_t xTaskGetTickCount(void){return tick;}
void vPortEnterCritical(void){}
void vPortExitCritical(void){}
static bool sink(const char *s,unsigned n){TEST_ASSERT_TRUE(n<=128);if(!writable)return false;TEST_ASSERT_TRUE(strlen(output)+n<sizeof(output));strncat(output,s,n);return true;}
static void drain(void){for(unsigned i=0;i<40;i++)mulLogPoll(sink);}
void setUp(void){
 tick=0;writable=true;mulLogSetLevel(mulLogDebug);drain();output[0]=0;
 for(unsigned i=0;i<logCount;i++)baseline[i]=mulLogCounter(i);
}
void tearDown(void){}
static uint32_t delta(unsigned counter){return mulLogCounter(counter)-baseline[counter];}
void test_quietAndNormalDoNotProduceTimingRecordsButKeepCountersAndErrors(void){
 for(unsigned level=0;level<2;level++){
  mulLogSetLevel(level);uint32_t before=mulLogCounter(logKalman);
  mulLogTimingCount(3,0);mulLogRecord_t r={.event=3,.cycle=123};mulLogPush(&r);
  TEST_ASSERT_EQUAL(before+1,mulLogCounter(logKalman));drain();TEST_ASSERT_EQUAL_STRING("",output);
  r.event=8;r.t[0]=120;r.t[1]=103;r.initiator=132;r.responder=141;mulLogPush(&r);drain();
  TEST_ASSERT_EQUAL(level!=0&&!MUL_RANGING_AUDIT,strstr(output,"result=OK")!=NULL);output[0]=0;
  r.event=9;r.reason="late_setup";mulLogPush(&r);drain();TEST_ASSERT_EQUAL(!MUL_RANGING_AUDIT,strstr(output,"late_setup")!=NULL);output[0]=0;
 }
}
void test_backpressureOverflowAndLevelChangePreserveLossAccounting(void){
 mulLogRecord_t r={.event=3,.cycle=42};mulLogPush(&r);writable=false;mulLogPoll(sink);
 TEST_ASSERT_EQUAL_STRING("",output);uint32_t before=mulLogCounter(logDropped);
 for(unsigned i=0;i<7;i++){r.cycle=50+i;mulLogPush(&r);}TEST_ASSERT_EQUAL(before+4,mulLogCounter(logDropped));
 writable=true;mulLogPoll(sink);TEST_ASSERT_NOT_NULL(strstr(output,"c=42"));
 uint32_t filtered=mulLogCounter(logFiltered);mulLogSetLevel(mulLogQuiet);output[0]=0;drain();
 TEST_ASSERT_NOT_NULL(strstr(output,"k=3"));
 TEST_ASSERT_NULL(strstr(output,"c=50 "));
 TEST_ASSERT_EQUAL(filtered+3,mulLogCounter(logFiltered));
 TEST_ASSERT_EQUAL(before+4,mulLogCounter(logDropped));
 TEST_ASSERT_EQUAL_UINT32(8,delta(logSl1Offered));
 TEST_ASSERT_EQUAL_UINT32(4,delta(logSl1Queued));
 TEST_ASSERT_EQUAL_UINT32(1,delta(logSl1Emitted));
 TEST_ASSERT_EQUAL_UINT32(7,delta(logSl1Dropped));
 TEST_ASSERT_EQUAL_UINT32(1,delta(logSl1Retry));
 TEST_ASSERT_EQUAL_UINT32(0,mulLogCounter(logDiagUsed));
 char line[48];mulLogStatus(logDropped,line,sizeof(line));TEST_ASSERT_NOT_NULL(strstr(line,"LOG dropped="));
}
void test_normalSummariesAndMaximumTwrRecordFitAtomicUsbWrites(void){
 mulLogSetLevel(mulLogNormal);tick=5000/portTICK_PERIOD_MS;drain();TEST_ASSERT_NOT_NULL(strstr(output,"LOG tx_ok="));TEST_ASSERT_NOT_NULL(strstr(output,"LOG filtered="));
 output[0]=0;mulLogRecord_t r={.event=8,.cycle=UINT32_MAX,.t={65535,65535},.local=1,.initiator=254,.responder=253};
 mulLogPush(&r);drain();TEST_ASSERT_EQUAL(MUL_RANGING_AUDIT?0:127,strlen(output));
 TEST_ASSERT_EQUAL(!MUL_RANGING_AUDIT,strstr(output,"distance_m=307.475")!=NULL);
}
void test_geometryRangesCarryBoundedMachineMetadataAndPreserveHumanLogs(void) {
 mulLogSetLevel(mulLogNormal);
 mulLogRecord_t r={.event=10,.cycle=UINT32_MAX,.local=254,.initiator=254,.responder=253,
   .why=1,.t={65535,65535,UINT64_C(0xffffffffff),UINT64_MAX,UINT32_MAX,4}};
 mulLogPush(&r);writable=false;mulLogPoll(sink);TEST_ASSERT_EQUAL_STRING("",output);
 writable=true;drain();TEST_ASSERT_EQUAL(!MUL_RANGING_AUDIT,strstr(output,"result=OK")!=NULL);
 TEST_ASSERT_NOT_NULL(strstr(output,"MR1 c=4294967295 i=254 j=253 l=254 t=FFFFFFFFFF e=FFFFFFFFFFFFFFFF p=FFFFFFFF b=4 s=0"));
 TEST_ASSERT_NOT_NULL(strstr(output,"s=0 mm=307475 raw=307475 q=1 why=ok"));
 output[0]=0;r.event=11;r.reason="reservation_turnaround";mulLogPush(&r);drain();
 TEST_ASSERT_NOT_NULL(strstr(output,"s=1"));TEST_ASSERT_NOT_NULL(strstr(output,"s=1 why=reservation_turnaround"));
}

void test_sl1BurstAndCompletionTraceCannotDisplaceEitherMr1Outcome(void) {
 mulLogRecord_t trace={.event=4,.initiator=132,.responder=135};
 for(unsigned i=0;i<3;i++){trace.cycle=i;mulLogPush(&trace);}
 trace.cycle=42;
 mulLogPush(&trace); // The completion SL1 takes the last slot in the old ring.
 mulLogRecord_t result={.event=10,.cycle=42,.local=132,.initiator=132,.responder=135};
 mulLogPush(&result);
 trace.cycle=56;trace.why=2;
 mulLogPush(&trace); // Cancellation also submits SL1 first.
 result.event=11;result.cycle=56;result.reason="timeout";
 mulLogPush(&result);
 drain();
 TEST_ASSERT_NOT_NULL(strstr(output,"MR1 c=42 "));
 TEST_ASSERT_NOT_NULL(strstr(output,"MR1 c=56 "));
}

void test_priorityCanOvertakeARefusedFirstLineButFinishesStartedSl1InOrder(void) {
 mulLogRecord_t trace={.event=4,.cycle=40};
 mulLogRecord_t result={.event=11,.cycle=50,.reason="timeout"};
 mulLogPush(&trace);
 writable=false;
 mulLogPoll(sink);
 mulLogPush(&result);
 writable=true;
 for(unsigned i=0;i<(MUL_RANGING_AUDIT?1:2);i++)mulLogPoll(sink);
 TEST_ASSERT_NOT_NULL(strstr(output,"MR1 c=50 "));
 TEST_ASSERT_NULL(strstr(output,"SL1"));

 mulLogPoll(sink); // Start SL1 part 0.
 result.cycle=51;
 mulLogPush(&result);
 writable=false;
 mulLogPoll(sink); // Refuse SL1 part 1.
 TEST_ASSERT_EQUAL_UINT32(1,mulLogCounter(logDiagUsed));
 TEST_ASSERT_EQUAL_UINT32(1,mulLogCounter(logMr1Used));
 TEST_ASSERT_NULL(strstr(output,"c=51 "));
 writable=true;
 drain();

 const char *suffix=strstr(output,"SL1");
 TEST_ASSERT_NOT_NULL(suffix);
 const char *fields[]={"k=0 ","k=1 ","k=2 ","k=3 ","MR1 c=51 "};
 for(unsigned i=0;i<sizeof(fields)/sizeof(*fields);i++) {
  suffix=strstr(suffix,fields[i]);
  TEST_ASSERT_NOT_NULL(suffix);
 }
 TEST_ASSERT_EQUAL_UINT32(2,delta(logSl1Retry));
 TEST_ASSERT_EQUAL_UINT32(1,delta(logSl1Emitted));
 TEST_ASSERT_EQUAL_UINT32(2,delta(logMr1Emitted));
}

void test_mr1OverflowIsCountedAndBothFifosRecoverAcrossWrap(void) {
 for(unsigned burst=0;burst<100;burst++){
  mulLogRecord_t trace={.event=4,.cycle=200};
  mulLogRecord_t result={.event=11,.reason="timeout"};
  for(unsigned i=0;i<mulLogMr1Capacity+2;i++){
   mulLogPush(&trace);
   result.cycle=100+i;
   mulLogPush(&result);
  }
  TEST_ASSERT_EQUAL_UINT32(mulLogMr1Capacity,mulLogCounter(logMr1Used));
  TEST_ASSERT_EQUAL_UINT32(mulLogDiagCapacity,mulLogCounter(logDiagUsed));
  writable=false;
  mulLogPoll(sink);
  writable=true;
  drain();
  const char *suffix=output;
  for(unsigned i=0;i<mulLogMr1Capacity;i++){
   char prefix[]="MR1 c=100 ";
   prefix[8]+=(char)i;
   suffix=strstr(suffix,prefix);
   TEST_ASSERT_NOT_NULL(suffix);
  }
  TEST_ASSERT_NOT_NULL(strstr(suffix,"SL1 c=200 "));
  TEST_ASSERT_NULL(strstr(output,"MR1 c=108 "));
  TEST_ASSERT_NULL(strstr(output,"MR1 c=109 "));
  TEST_ASSERT_EQUAL_UINT32(0,mulLogCounter(logMr1Used));
  TEST_ASSERT_EQUAL_UINT32(0,mulLogCounter(logDiagUsed));
  output[0]=0;
 }
 TEST_ASSERT_EQUAL_UINT32(mulLogMr1Capacity,mulLogCounter(logMr1Peak));
 TEST_ASSERT_EQUAL_UINT32(mulLogDiagCapacity,mulLogCounter(logDiagPeak));
 TEST_ASSERT_EQUAL_UINT32(1000,delta(logMr1Offered));
 TEST_ASSERT_EQUAL_UINT32(800,delta(logMr1Queued));
 TEST_ASSERT_EQUAL_UINT32(800,delta(logMr1Emitted));
 TEST_ASSERT_EQUAL_UINT32(200,delta(logMr1Dropped));
 TEST_ASSERT_EQUAL_UINT32(1000,delta(logSl1Offered));
 TEST_ASSERT_EQUAL_UINT32(400,delta(logSl1Queued));
 TEST_ASSERT_EQUAL_UINT32(400,delta(logSl1Emitted));
 TEST_ASSERT_EQUAL_UINT32(600,delta(logSl1Dropped));
 TEST_ASSERT_EQUAL_UINT32(800,delta(logDropped));
}

void test_sustainedDebugOverloadLeavesMeasurementCapacityAndMakesTraceProgress(void) {
 mulLogRecord_t trace={.event=4};
 mulLogRecord_t result={.event=10,.initiator=132,.responder=135};
 for(unsigned cycle=0;cycle<1000;cycle++){
  trace.cycle=result.cycle=cycle;
  for(unsigned i=0;i<6;i++)mulLogPush(&trace);
  mulLogPush(&result);
  // Fewer polls than the offered trace demand, but enough for MR1 plus
  // occasional SL1 progress. Start some cycles with a partial SL1.
  for(unsigned i=0;i<5;i++)mulLogPoll(sink);
  output[0]=0;
 }
 drain();
 TEST_ASSERT_EQUAL_UINT32(1000,delta(logMr1Offered));
 TEST_ASSERT_EQUAL_UINT32(1000,delta(logMr1Queued));
 TEST_ASSERT_EQUAL_UINT32(1000,delta(logMr1Emitted));
 TEST_ASSERT_EQUAL_UINT32(0,delta(logMr1Dropped));
 TEST_ASSERT_EQUAL_UINT32(6000,delta(logSl1Offered));
 TEST_ASSERT_EQUAL_UINT32(delta(logSl1Queued),delta(logSl1Emitted));
 TEST_ASSERT_EQUAL_UINT32(6000-delta(logSl1Emitted),delta(logSl1Dropped));
 TEST_ASSERT_TRUE(delta(logSl1Emitted)>0);
}

void test_unserializableResultIsCountedOnceAndNextMeasurementStillEmits(void) {
 char tooLong[140];
 memset(tooLong,'x',sizeof(tooLong)-1);
 tooLong[sizeof(tooLong)-1]=0;
 mulLogRecord_t result={.event=11,.cycle=99,.reason=tooLong};
 mulLogPush(&result);
 result.cycle=100;result.reason="timeout";
 mulLogPush(&result);
 drain();
 TEST_ASSERT_NULL(strstr(output,"c=99 "));
 TEST_ASSERT_NOT_NULL(strstr(output,"MR1 c=100 "));
 TEST_ASSERT_EQUAL_UINT32(2,delta(logMr1Queued));
 TEST_ASSERT_EQUAL_UINT32(1,delta(logMr1Format));
 TEST_ASSERT_EQUAL_UINT32(1,delta(logMr1Dropped));
 TEST_ASSERT_EQUAL_UINT32(1,delta(logMr1Emitted));
 TEST_ASSERT_EQUAL_UINT32(0,mulLogCounter(logMr1Used));
}
