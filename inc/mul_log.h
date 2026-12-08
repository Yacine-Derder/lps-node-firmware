/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef MUL_LOG_H
#define MUL_LOG_H
#include <stdbool.h>
#include <stdint.h>
#ifndef MUL_RANGING_AUDIT
#define MUL_RANGING_AUDIT 0
#endif
enum {mulLogQuiet=0,mulLogNormal=1,mulLogDebug=2};
unsigned mulLogLevel(void);
void mulLogSetLevel(unsigned level);
const char *mulLogName(unsigned level);
bool mulLogParse(const char *name,uint8_t *level);
/* Bounded producer queues; all text formatting belongs to main. */
typedef struct {uint64_t t[8];uint32_t cycle;uint8_t local,why,event,initiator,responder;
 const char *reason;} mulLogRecord_t;
enum {logTxOk,logTxFail,logMiss,logKalman,logPostpone,logBacklog,logOverrun,
 logPrepFail,logTwrOk,logTwrFail,logDropped,logFiltered,
 logMr1Offered,logMr1Queued,logMr1Emitted,logMr1Dropped,logMr1Used,logMr1Peak,
 logMr1Format,logMr1Retry,
 logSl1Offered,logSl1Queued,logSl1Emitted,logSl1Dropped,logDiagUsed,logDiagPeak,
 logSl1Format,logSl1Retry,logOtherFormat,logOtherRetry,logCount};
enum {mulLogMr1Capacity=8,mulLogDiagCapacity=4};
void mulLogCount(unsigned counter);
uint32_t mulLogCounter(unsigned counter);
void mulLogTimingCount(unsigned event,unsigned why);
void mulLogPush(const mulLogRecord_t *record);
void mulLogStatus(unsigned page,char *line,unsigned capacity);
/* Writer accepts all bytes in a line or none. Poll runs only in main. */
void mulLogPoll(bool (*write)(const char *,unsigned));
#endif
