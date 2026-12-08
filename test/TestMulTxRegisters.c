#include "mul_log.h"
#include "mul_antenna.h"
#include "mul_pose.h"
#include "mul_geometry.h"
#include "mul_ranging_plan.h"
#include "mul_plan_protocol.h"
#include "mul_clock_workspace.h"
#include "mul_clock_fit.h"
#include "mul_clock.h"
/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "unity.h"
#include "mul_timing.h"
#include "mul_alr.h"
#include "mul_rx.h"
#include "uwb_irq.h"
#include "task.h"
#include "mul_common.h"
#include "mul_twr.h"
#include "mul_schedule.h"
#include "mul_multi_protocol.h"
#include "mul_relation.h"
#include "mul_role_state.h"
#include "mul_downlink.h"
#include "mul_observation.h"
#include "mul_power.h"

#include <string.h>

// Exercise the real driver and its SPI header encoding, not a fake that assumes
// dwSetTxRxTime() and packet timestamps agree. Only the SPI device is simulated.
#include "../vendor/libdw1000/src/libdw1000.c"
#include "../vendor/libdw1000/src/libdw1000Spi.c"

// Include the LDE sub-register address range used by normal RX configuration.
static uint8_t registers[64][0x3000];
static uint8_t transmitted[MUL_TWR_FRAME_LENGTH];
static dwDevice_t radio;
static uwbConfig_t nodeConfig;
static uint64_t systemTime;
static uint64_t spiCostDtu,frameCostDtu;
static bool badDx,txWarning;
static unsigned spiReads,spiWrites,systemReads,preDxReads;
static TickType_t fakeTicks;
TickType_t xTaskGetTickCount(void) { return fakeTicks; }

static bool started;
static unsigned int completionCount;
static unsigned int receiveCount;
static unsigned rxOffWrites;
static mulTwr_t *directTwr;
static uint64_t directOrigin;
static uint64_t directReferenceOrigin;
static uint64_t directEpoch;
static mulAlrRole_t directRole;

static unsigned int spiOffset(const uint8_t *header, size_t length) {
  unsigned int offset = length > 1 ? header[1] & 0x7f : 0;
  if (length > 2) offset |= (unsigned int)header[2] << 7;
  return offset;
}

static void radioRead(dwDevice_t *device, const void *header, size_t headerLength,
                      void *data, size_t length) {
  (void)device;
  const uint8_t *bytes = header;
  unsigned int reg = bytes[0] & 0x3f;
  unsigned int offset = spiOffset(bytes, headerLength);
  TEST_ASSERT_TRUE(offset + length <= sizeof(registers[reg]));
  spiReads++;systemTime=mulTimestampMask(systemTime+spiCostDtu);
  if (reg == SYS_TIME) {systemReads++;mulEncodeTimestamp(registers[reg], systemTime);}
  memcpy(data, registers[reg] + offset, length);
  if(badDx&&reg==DX_TIME)((uint8_t *)data)[1]^=2;
}

static void radioWrite(dwDevice_t *device, const void *header, size_t headerLength,
                       const void *data, size_t length) {
  (void)device;
  const uint8_t *bytes = header;
  unsigned int reg = bytes[0] & 0x3f;
  unsigned int offset = spiOffset(bytes, headerLength);
  TEST_ASSERT_TRUE(offset + length <= sizeof(registers[reg]));
  if(reg==DX_TIME)preDxReads=systemReads;
  spiWrites++;systemTime=mulTimestampMask(systemTime+spiCostDtu+(reg==TX_BUFFER?frameCostDtu:0));
  if (reg == SYS_STATUS) {
    for (size_t i = 0; i < length; i++)
      registers[reg][offset + i] &= ~((const uint8_t *)data)[i];
    return;
  }
  if(reg==SYS_CTRL&&(((const uint8_t *)data)[0]&(1u<<TRXOFF_BIT)))rxOffWrites++;
  memcpy(registers[reg] + offset, data, length);
  if (reg == SYS_CTRL && (registers[reg][0] & (1 << TXSTRT_BIT))) {
    TEST_ASSERT_BITS_HIGH(1 << TXDLYS_BIT, registers[reg][0]);
    uint64_t raw = mulDecodeTimestamp(registers[DX_TIME]) & ~UINT64_C(511);
    uint16_t antenna = registers[TX_ANTD][0] | (uint16_t)registers[TX_ANTD][1] << 8;
    // The DW1000 reports the RMARKER raw target plus TX_ANTD; no preamble offset.
    mulEncodeTimestamp(registers[TX_TIME], raw + antenna);
    memcpy(transmitted, registers[TX_BUFFER], sizeof(transmitted));
    started = true;
    if(txWarning)registers[SYS_STATUS][3]|=8;
  }
}

static void sentCallback(dwDevice_t *device) {
  completionCount++;
  if (directTwr) mulTwrOnEvent(directTwr,device,eventPacketSent,directRole,5,directOrigin,directReferenceOrigin,directEpoch,0);
  else mulAlrAlgorithm.onEvent(device, eventPacketSent);
}

static void receivedCallback(dwDevice_t *device) {
  receiveCount++;
  if (directTwr) mulTwrOnEvent(directTwr,device,eventPacketReceived,directRole,5,directOrigin,directReferenceOrigin,directEpoch,0);
  else mulAlrAlgorithm.onEvent(device, eventPacketReceived);
}

static dwOps_t radioOps = {.spiRead = radioRead, .spiWrite = radioWrite};

void setUp(void) {
  mulLogSetLevel(mulLogDebug);
  mulAntennaSelect(MUL_ANTENNA_TX_DTU,MUL_ANTENNA_RX_DTU);
  memset(registers, 0, sizeof(registers));
  memset(&radio, 0, sizeof(radio));
  memset(&nodeConfig, 0, sizeof(nodeConfig));
  nodeConfig.address[0] = 0x84;
  nodeConfig.address[6] = 0xcf;
  nodeConfig.address[7] = 0xbc;
  systemTime = 0; fakeTicks=0;spiCostDtu=frameCostDtu=0;badDx=txWarning=false;spiReads=spiWrites=0;
  started = false;
  completionCount = 0;
  receiveCount = 0;rxOffWrites=0;
  directTwr = NULL;
  directRole = mulAlrReference; directEpoch = 0; directReferenceOrigin = 0;
  dwInit(&radio, &radioOps);
  dwAttachSentHandler(&radio, sentCallback);
  dwAttachReceivedHandler(&radio, receivedCallback);
}
void tearDown(void) {}

static void checkTimestamp(uint64_t expectedRaw, uint16_t antenna) {
  mulAntennaSelect(antenna,MUL_ANTENNA_RX_DTU);
  registers[TX_ANTD][0] = antenna;
  registers[TX_ANTD][1] = antenna >> 8;
  systemTime = mulTimestampMask(expectedRaw - UINT64_C(1277952000)); // 20 ms
  mulAlrAlgorithm.init(&nodeConfig, &radio);
  TEST_ASSERT_EQUAL_UINT32(100, mulAlrAlgorithm.onEvent(&radio, eventTimeout));
  TEST_ASSERT_TRUE(started);
  mulTestPacket_t decoded;
  TEST_ASSERT_TRUE(mulDecodeTestPacket(transmitted, MUL_TEST_FRAME_LENGTH, &decoded));
  TEST_ASSERT_EQUAL_UINT32(0, decoded.sequence);
  TEST_ASSERT_EQUAL_UINT8(0x84, decoded.source[0]);
  TEST_ASSERT_EQUAL_UINT64(expectedRaw, mulDecodeTimestamp(registers[DX_TIME]));
  dwTime_t actual = {.full = 0};
  dwGetTransmitTimestamp(&radio, &actual);
  TEST_ASSERT_EQUAL_UINT64(mulTimestampMask(expectedRaw + antenna), actual.full);
  TEST_ASSERT_EQUAL_UINT64(actual.full, decoded.txTimestamp);
  registers[SYS_STATUS][0] |= 1 << TXFRS_BIT;
  dwHandleInterrupt(&radio);
  TEST_ASSERT_EQUAL_UINT(1, completionCount);
}

void test_mulPacketThroughRealDriverMatchesReportedHardwareTimestamp(void) {
  checkTimestamp(UINT64_C(0x07eb1d0200), 0);
}

void test_mulPacketThroughRealDriverIncludesAntennaDelayAcrossWrap(void) {
  checkTimestamp(MUL_TIMESTAMP_MASK & ~UINT64_C(511), 0x4321);
}

void test_mulFollowerRealDriverTurnsRxIntoDelayedTxAndBack(void) {
  nodeConfig.address[0] = 0x85;
  mulAlrAlgorithm.init(&nodeConfig, &radio);
  TEST_ASSERT_EQUAL_UINT(RX_MODE, radio.deviceMode);
  TEST_ASSERT_FALSE(started);
  const uint8_t reference[8] = {0x84,0,0,0,0,0,0xcf,0xbc};
  mulEncodeTestPacket(registers[RX_BUFFER], reference, 42, UINT64_C(0x0123456789));
  registers[RX_FINFO][0] = MUL_TEST_FRAME_LENGTH + 2; // Hardware length includes FCS.
  const uint64_t rx = UINT64_C(0xfedcba9876);
  mulEncodeTimestamp(registers[RX_TIME], rx);
  systemTime = mulTimestampMask(rx + 2 * UINT64_C(63897600));
  registers[SYS_STATUS][1] = 1 << (RXFCG_BIT - 8);
  dwHandleInterrupt(&radio);
  TEST_ASSERT_EQUAL_UINT(1, receiveCount);
  TEST_ASSERT_EQUAL_UINT(IDLE_MODE, radio.deviceMode); // Driver caches IDLE while delayed TX waits.
  TEST_ASSERT_TRUE(started);
  mulTestPacket_t packet;
  mulRelation_t relation;
  TEST_ASSERT_TRUE(mulBroadcastDecode(transmitted,MUL_RELATION_FRAME_LENGTH,&packet,&relation));
  TEST_ASSERT_FALSE(relation.available);
  TEST_ASSERT_EQUAL_UINT8(0x85, packet.source[0]);
  TEST_ASSERT_EQUAL_UINT32(0, packet.sequence);
  int64_t slot = mulTimestampDifference(packet.txTimestamp, rx);
  TEST_ASSERT_TRUE(slot >= (int64_t)MUL_FOLLOWER_SLOT_DTU && slot < (int64_t)(MUL_FOLLOWER_SLOT_DTU+512));
  TEST_ASSERT_EQUAL_UINT64(mulDecodeTimestamp(registers[TX_TIME]), packet.txTimestamp);
  TEST_ASSERT_EQUAL_UINT(0, completionCount);
  systemTime = mulTimestampMask(packet.txTimestamp + UINT64_C(63897600));
  registers[SYS_STATUS][0] = 1 << TXFRS_BIT;
  dwHandleInterrupt(&radio);
  TEST_ASSERT_EQUAL_UINT(1, completionCount);
  TEST_ASSERT_EQUAL_UINT(RX_MODE, radio.deviceMode);
  started = false;
  // A valid interrupt with an oversized frame must also return to RX, never TX.
  registers[RX_FINFO][0] = 0xff;
  registers[RX_FINFO][1] = 3;
  registers[SYS_STATUS][1] = 1 << (RXFCG_BIT - 8);
  dwHandleInterrupt(&radio);
  TEST_ASSERT_EQUAL_UINT(2, receiveCount);
  TEST_ASSERT_EQUAL_UINT(RX_MODE, radio.deviceMode);
  TEST_ASSERT_FALSE(started);
}

void test_mulRxSetupPreservesLiveAntennaCalibrationRegisters(void) {
  registers[TX_ANTD][0]=0x34; registers[TX_ANTD][1]=0x12;
  registers[LDE_IF][LDE_RXANTD_SUB]=0x78; registers[LDE_IF][LDE_RXANTD_SUB+1]=0x56;
  mulRxInit(&radio);
  TEST_ASSERT_EQUAL_HEX16(0x1234,dwSpiRead16(&radio,TX_ANTD,NO_SUB));
  TEST_ASSERT_EQUAL_HEX16(0x5678,dwSpiRead16(&radio,LDE_IF,LDE_RXANTD_SUB));
  TEST_ASSERT_EQUAL_UINT(RX_MODE,radio.deviceMode);
}

static void twrRealTxComplete(void) {
  mulTwrPacket_t packet;
  TEST_ASSERT_TRUE(mulTwrDecode(transmitted,MUL_TWR_FRAME_LENGTH,&packet));
  TEST_ASSERT_EQUAL_UINT64(mulDecodeTimestamp(registers[TX_TIME]),packet.txTimestamp);
  systemTime=mulTimestampMask(packet.txTimestamp+UINT64_C(63897600));
  registers[SYS_STATUS][0] |= 1 << TXFRS_BIT;
  dwHandleInterrupt(&radio);
  TEST_ASSERT_EQUAL_UINT(RX_MODE,radio.deviceMode);
}

static void twrRealRx(mulTwrPacket_t *packet, uint64_t arrival) {
  mulTwrEncode(registers[RX_BUFFER],packet);
  registers[RX_FINFO][0]=MUL_TWR_FRAME_LENGTH+2;
  mulEncodeTimestamp(registers[RX_TIME],arrival);
  systemTime=mulTimestampMask(arrival+UINT64_C(63897600));
  registers[SYS_STATUS][1] |= 1 << (RXFCG_BIT-8);
  dwHandleInterrupt(&radio);
}

void test_mulTwrRealDriverPollFinalResultTimestampsAndRxTransitions(void) {
  const uint64_t ms=UINT64_C(63897600);
  const uint64_t tof=1000;
  mulTwr_t context; mulTwrInit(&context); directTwr=&context;
  directOrigin=MUL_TIMESTAMP_MASK-640*ms;
  directReferenceOrigin=directOrigin;
  systemTime=mulTimestampMask(directOrigin+630*ms);
  mulAntennaConfigure(&radio);
  mulRxInit(&radio);
  TEST_ASSERT_TRUE(mulTwrStart(&context,&radio,5,directOrigin));
  uint64_t p1=context.stamps[0]; twrRealTxComplete();
  mulTwrPacket_t response={.type=mulTwrResponse,.id=5};
  response.stamps[0]=p1; response.stamps[1]=UINT64_C(0xfedcba9876);
  response.stamps[2]=mulTimestampMask(response.stamps[1]+20*ms);
  response.txTimestamp=response.stamps[2];
  twrRealRx(&response,mulTimestampMask(p1+20*ms+2*tof));
  TEST_ASSERT_TRUE(context.txPending); TEST_ASSERT_EQUAL_INT(mulTwrFinal,context.stage);
  twrRealTxComplete();
  mulTwrPacket_t report={.type=mulTwrReport,.id=5};
  memcpy(report.stamps,context.stamps,sizeof(report.stamps));
  memcpy(report.power,context.power,sizeof(report.power));
  report.stamps[5]=mulTimestampMask(response.stamps[1]+mulTimestampDifference(context.stamps[4],p1));
  report.txTimestamp=mulTimestampMask(report.stamps[5]+20*ms);
  twrRealRx(&report,mulTimestampMask(context.stamps[4]+20*ms+2*tof));
  TEST_ASSERT_TRUE(context.txPending); TEST_ASSERT_EQUAL_INT(mulTwrResult,context.stage);
  TEST_ASSERT_EQUAL_UINT32(tof,context.candidateTof);
  twrRealTxComplete();
  TEST_ASSERT_FALSE(context.active); TEST_ASSERT_EQUAL_UINT(3,completionCount);
  TEST_ASSERT_EQUAL_UINT(2,receiveCount); directTwr=NULL;
}

void test_mulTwrRealDriverResponseReportAndResultAcceptance(void) {
  const uint64_t ms=UINT64_C(63897600), tof=2131;
  mulTwr_t context; mulTwrInit(&context); directTwr=&context;
  directRole=mulAlrFollower; directEpoch=7;
  directOrigin=MUL_TIMESTAMP_MASK-680*ms;
  directReferenceOrigin=UINT64_C(0x123456789a);
  mulAntennaConfigure(&radio);
  mulRxInit(&radio);
  mulTwrPacket_t poll={.type=mulTwrPoll,.id=5};
  poll.stamps[0]=mulTimestampMask(directReferenceOrigin+650*ms); poll.txTimestamp=poll.stamps[0];
  uint64_t p2=mulTimestampMask(directOrigin+650*ms);
  twrRealRx(&poll,p2);
  TEST_ASSERT_TRUE(context.txPending); TEST_ASSERT_EQUAL_INT(mulTwrResponse,context.stage);
  twrRealTxComplete();
  mulTwrPacket_t final={.type=mulTwrFinal,.id=5};
  memcpy(final.stamps,context.stamps,sizeof(final.stamps));
  memcpy(final.power,context.power,sizeof(final.power));
  uint64_t db=(uint64_t)mulTimestampDifference(context.stamps[2],p2);
  final.stamps[3]=mulTimestampMask(final.stamps[0]+db+2*tof);
  final.stamps[4]=mulTimestampMask(final.stamps[3]+20*ms); final.txTimestamp=final.stamps[4];
  twrRealRx(&final,mulTimestampMask(context.stamps[2]+20*ms+2*tof));
  TEST_ASSERT_TRUE(context.txPending); TEST_ASSERT_EQUAL_INT(mulTwrReport,context.stage);
  twrRealTxComplete(); TEST_ASSERT_FALSE(context.delayValid);
  mulTwrPacket_t result={.type=mulTwrResult,.id=5,.tof=tof};
  memcpy(result.stamps,context.stamps,sizeof(result.stamps));
  memcpy(result.power,context.power,sizeof(result.power));
  result.txTimestamp=mulTimestampMask(context.stamps[4]+40*ms);
  twrRealRx(&result,mulTimestampMask(context.stamps[5]+40*ms));
  TEST_ASSERT_TRUE(context.delayValid); TEST_ASSERT_FALSE(context.active);
  TEST_ASSERT_EQUAL_UINT32(tof,context.candidateTof); TEST_ASSERT_EQUAL_UINT64(7,context.epoch);
  TEST_ASSERT_EQUAL_UINT(2,completionCount); TEST_ASSERT_EQUAL_UINT(3,receiveCount);
  TEST_ASSERT_EQUAL_UINT(RX_MODE,radio.deviceMode); directTwr=NULL;
}

void test_mulAntennaInitializesMissingZeroAndMismatchedRegistersWithoutPhyChange(void) {
  TEST_ASSERT_EQUAL_UINT32((uint32_t)(154.6 * 63897600000.0 / 299792458.0 + 0.5),
                          MUL_ANTENNA_TX_DTU + MUL_ANTENNA_RX_DTU);
  // Reproduce uwbInit: the legacy zero cache is committed to both directions.
  radio.antennaDelay.full=0;
  dwNewConfiguration(&radio); dwSetDefaults(&radio); dwCommitConfiguration(&radio);
  TEST_ASSERT_FALSE(mulAntennaValid(&radio));
  uint8_t channel[LEN_CHAN_CTRL]; memcpy(channel,registers[CHAN_CTRL],sizeof(channel));
  const uint16_t bad[]={0,1,0xffff};
  for (unsigned int i=0;i<3;i++) {
    const uint8_t tx[]={bad[i] & 0xff,bad[i] >> 8};
    const uint8_t rx[]={bad[2-i] & 0xff,bad[2-i] >> 8};
    dwSpiWrite(&radio,TX_ANTD,NO_SUB,tx,sizeof(tx));
    dwSpiWrite(&radio,LDE_IF,LDE_RXANTD_SUB,rx,sizeof(rx));
    mulAntennaConfigure(&radio);
    TEST_ASSERT_TRUE(mulAntennaValid(&radio));
    TEST_ASSERT_EQUAL_UINT16(14498,dwSpiRead16(&radio,TX_ANTD,NO_SUB));
    TEST_ASSERT_EQUAL_UINT16(18453,dwSpiRead16(&radio,LDE_IF,LDE_RXANTD_SUB));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(channel,registers[CHAN_CTRL],sizeof(channel));
    mulRxInit(&radio); dwNewTransmit(&radio); dwSetDefaults(&radio); mulRxRearm(&radio);
    TEST_ASSERT_TRUE(mulAntennaValid(&radio));
  }
}

void test_mulAntennaDetectsCacheMismatchAndFullCommitOverwrite(void) {
  mulAntennaConfigure(&radio);
  radio.antennaDelay.full=0;
  TEST_ASSERT_FALSE(mulAntennaValid(&radio));
  mulAntennaConfigure(&radio);
  dwNewConfiguration(&radio); dwCommitConfiguration(&radio);
  // This driver only has one cached delay; full commit writes TX into RX.
  TEST_ASSERT_FALSE(mulAntennaValid(&radio));
  mulTwr_t twr; mulTwrInit(&twr);
  TEST_ASSERT_FALSE(mulTwrStart(&twr,&radio,5,systemTime));
  TEST_ASSERT_FALSE(twr.active); TEST_ASSERT_FALSE(twr.delayValid); TEST_ASSERT_FALSE(started);
  mulAntennaConfigure(&radio); TEST_ASSERT_TRUE(mulAntennaValid(&radio));
}

// Set frozen DW1000 diagnostic registers for a chosen RSL, through the REAL
// power estimator. Quantization is deliberate; reference correction uses that RSL.
static void powerAt(float dbm, uint8_t prf) {
  radio.channel=CHANNEL_2; radio.pulseFrequency=prf;
  const unsigned int n=dbm > -78 ? 100 : 1000;
  float a=prf==TX_PULSE_FREQ_16MHZ ? 113.77f : 121.74f;
  float fac=prf==TX_PULSE_FREQ_16MHZ ? 2.3334f : 1.1667f;
  float estimated=dbm <= -88 ? dbm : (dbm-88*fac)/(1+fac);
  uint16_t c=(uint16_t)lroundf(powf(10,(estimated+a)/10)*n*n/131072);
  registers[RX_FINFO][2]=(n & 15)<<4; registers[RX_FINFO][3]=n>>4;
  registers[RX_FQUAL][CIR_PWR_SUB]=c; registers[RX_FQUAL][CIR_PWR_SUB+1]=c>>8;
}

void test_mulPowerReusesBitcrazeInterpolationSignAndKeepsRawAtWrap(void) {
  const float powers[]={-94,-90,-80,-79,-78,-76,-75,-64,-62};
  for (unsigned int prf=1;prf<=2;prf++) for (unsigned int i=0;i<9;i++) {
    powerAt(powers[i],prf);
    dwTime_t reference={.full=0}; dwCorrectTimestamp(&radio,&reference);
    mulPowerRx_t result=mulPowerCapture(&radio,0);
    TEST_ASSERT_EQUAL_INT(mulPowerApplied,result.power.status);
    TEST_ASSERT_EQUAL_UINT(prf,result.power.table);
    TEST_ASSERT_EQUAL_UINT64(0,result.raw);
    TEST_ASSERT_EQUAL_UINT64(mulTimestampMask(reference.full),result.corrected);
    TEST_ASSERT_EQUAL_INT64(mulTimestampDifference(reference.full,0),result.power.deltaDtu);
    if (powers[i] <= -83 || (prf == 2 && powers[i] <= -80)) { TEST_ASSERT_TRUE(result.power.deltaDtu<0); }
    if (powers[i] >= -75) { TEST_ASSERT_TRUE(result.power.deltaDtu>0); }
  }
  powerAt(-80,TX_PULSE_FREQ_64MHZ);
  float base=-(dwGetReceivePower(&radio)+61)*0.5f;
  int expected=-(int)((21+(base-9)*14)*DISTANCE_OF_RADIO_INV*0.001f);
  TEST_ASSERT_EQUAL_INT(expected,mulPowerCapture(&radio,0).power.deltaDtu);
  TEST_ASSERT_EQUAL_INT(-5,expected); // About +28 mm range bias: RX moves earlier.
}

void test_mulPowerUnavailableDoesNotAlterTimestamp(void) {
  const float outside[]={-100,-96,-60,-50};
  for (unsigned int i=0;i<4;i++) {
    powerAt(outside[i],TX_PULSE_FREQ_64MHZ);
    mulPowerRx_t result=mulPowerCapture(&radio,MUL_TIMESTAMP_MASK);
    TEST_ASSERT_EQUAL_INT(mulPowerOutOfRange,result.power.status);
    TEST_ASSERT_EQUAL_UINT64(MUL_TIMESTAMP_MASK,result.raw);
    TEST_ASSERT_EQUAL_UINT64(result.raw,result.corrected);
    TEST_ASSERT_EQUAL_INT(0,result.power.deltaDtu);
  }
  memset(registers[RX_FINFO],0,LEN_RX_FINFO);
  memset(registers[RX_FQUAL],0,LEN_RX_FQUAL);
  TEST_ASSERT_EQUAL_INT(mulPowerInvalid,mulPowerCapture(&radio,123).power.status);
  powerAt(-80,TX_PULSE_FREQ_64MHZ);
  radio.channel=CHANNEL_4;
  TEST_ASSERT_EQUAL_INT(mulPowerUnsupported,mulPowerCapture(&radio,123).power.status);
  radio.channel=0;
  TEST_ASSERT_EQUAL_INT(mulPowerUnsupported,mulPowerCapture(&radio,123).power.status);
  radio.channel=CHANNEL_2; radio.pulseFrequency=0;
  TEST_ASSERT_EQUAL_INT(mulPowerUnsupported,mulPowerCapture(&radio,123).power.status);
}

void test_mulRelationRealDriverPublishesFreshTxBoundOriginsThenExpiresAcrossWrap(void) {
  nodeConfig.address[0]=0x85; mulAntennaConfigure(&radio);
  mulAlrAlgorithm.init(&nodeConfig,&radio);
  const uint8_t ref[8]={0x84,0,0,0,0,0,0xcf,0xbc};
  const uint64_t ms=UINT64_C(63897600), refBase=MUL_TIMESTAMP_MASK-6200*ms;
  const uint64_t folBase=MUL_TIMESTAMP_MASK-6100*ms, tof=2131;
  uint64_t epoch=0;
  for (unsigned int i=0;i<8;i++) {
    if (i==6) {
      // Seed a confirmed delay producer; the existing real-driver TWR tests
      // separately exercise all five messages. This tests its publication contract.
      mulRoleScratch.twr.delayValid=true; mulRoleScratch.twr.epoch=epoch;
      mulRoleScratch.twr.tof=tof; mulRoleScratch.twr.id=5; mulRoleScratch.twr.estimateId=5;
      mulRoleScratch.twr.measuredMs=5650; mulRoleScratch.twr.powerCorrected=true;
    }
    uint64_t tx=mulTimestampMask(refBase+i*1000*ms),rx=mulTimestampMask(folBase+i*1000*ms+tof);
    mulEncodeTestPacket(registers[RX_BUFFER],ref,i,tx);
    registers[RX_FINFO][0]=MUL_TEST_FRAME_LENGTH+2;
    mulEncodeTimestamp(registers[RX_TIME],rx); systemTime=mulTimestampMask(rx+ms); fakeTicks=i*1000+1;
    registers[SYS_STATUS][1]=1 << (RXFCG_BIT-8); dwHandleInterrupt(&radio);
    mulTestPacket_t p; mulRelation_t r;
    TEST_ASSERT_TRUE(mulBroadcastDecode(transmitted,MUL_RELATION_FRAME_LENGTH,&p,&r));
    TEST_ASSERT_EQUAL_UINT64(mulDecodeTimestamp(registers[TX_TIME]),p.txTimestamp);
    TEST_ASSERT_EQUAL_UINT32(i,p.sequence); epoch=r.epoch;
    if (i==6 || (i==7 && MUL_PROP_MAX_AGE_MS>1000)) {
      TEST_ASSERT_TRUE(r.available); TEST_ASSERT_EQUAL_UINT32(i,r.referenceSequence);
      TEST_ASSERT_EQUAL_UINT32(5,r.twrSequence); TEST_ASSERT_EQUAL_UINT64(tx,r.referenceOrigin);
      TEST_ASSERT_EQUAL_UINT64(mulTimestampMask(rx-tof),r.followerOrigin);
      uint64_t converted; TEST_ASSERT_TRUE(mulRelationInverse(&r,p.txTimestamp,1,&converted));
    } else { TEST_ASSERT_FALSE(r.available); }
    systemTime=mulTimestampMask(p.txTimestamp+ms); fakeTicks=i*1000+MUL_FOLLOWER_SLOT_MS+1;
    registers[SYS_STATUS][0]=1 << TXFRS_BIT; dwHandleInterrupt(&radio);
    TEST_ASSERT_EQUAL_UINT(RX_MODE,radio.deviceMode);
  }
}

void test_mulRuntimeSlotsControlActualDelayedTxAndMismatchSkips(void) {
 const unsigned slots[]={10,50,500};
 for(unsigned i=0;i<3;i++) {
  setUp();nodeConfig.address[0]=0x85;nodeConfig.mulConfigured=true;nodeConfig.mulRole=mulAlrFollower;
  TEST_ASSERT_TRUE(mulNetworkInit(&nodeConfig.mulNetwork,0x84,0x85));nodeConfig.mulNetwork.slotMs=slots[i];
  mulAlrAlgorithm.init(&nodeConfig,&radio);
  uint64_t rx=UINT64_C(0xfedcba9876);
  TEST_ASSERT_TRUE(mulEncodeScheduledPacket(registers[RX_BUFFER],nodeConfig.mulNetwork.addresses[0],42,123456,slots[(i+1)%3]));
  registers[RX_FINFO][0]=MUL_TEST_FRAME_LENGTH+2;mulEncodeTimestamp(registers[RX_TIME],rx);
  systemTime=mulTimestampMask(rx+2*UINT64_C(63897600));registers[SYS_STATUS][1]=1<<(RXFCG_BIT-8);dwHandleInterrupt(&radio);
  TEST_ASSERT_FALSE(started);
  TEST_ASSERT_TRUE(mulEncodeScheduledPacket(registers[RX_BUFFER],nodeConfig.mulNetwork.addresses[0],43,123456,slots[i]));
  registers[SYS_STATUS][1]=1<<(RXFCG_BIT-8);dwHandleInterrupt(&radio);TEST_ASSERT_TRUE(started);
  mulTestPacket_t packet;mulRelation_t relation;
  TEST_ASSERT_TRUE(mulBroadcastDecode(transmitted,MUL_RELATION_FRAME_LENGTH,&packet,&relation));
  TEST_ASSERT_EQUAL(slots[i],packet.slotMs);
  int64_t actual=mulTimestampDifference(packet.txTimestamp,rx),target=slots[i]*INT64_C(63897600);
  TEST_ASSERT_TRUE(actual>=target&&actual<target+512);
 }
}

void vPortEnterCritical(void){}
void vPortExitCritical(void){}

static unsigned observedFailureCallbacks;
static void checkPreclearFailure(dwDevice_t *device) {
 observedFailureCallbacks++;
 TEST_ASSERT_TRUE(device->sysstatus[1]&(1u<<(RXFCE_BIT-8)));
 TEST_ASSERT_EQUAL(0,registers[SYS_STATUS][1]&(1u<<(RXFCE_BIT-8)));
 mulRxDiagEvent(device,eventReceiveFailed); // Retained driver snapshot, no SPI read.
}
void test_rxDiagnosticsUseDriverPreclearStatusAfterExistingReset(void) {
 observedFailureCallbacks=0;dwAttachReceiveFailedHandler(&radio,checkPreclearFailure);
 registers[SYS_STATUS][1]=1u<<(RXFCE_BIT-8);dwHandleInterrupt(&radio);
 TEST_ASSERT_EQUAL(1,observedFailureCallbacks);
}

static void generatedFollowerReady(mulRangingPlan_t *p,uint32_t cycle) {
 memset(p,0,sizeof(*p));p->replyMs=20;p->maxUtilization=70;p->enabled=3;
 p->aaMilliHz=1000;p->arMilliHz=50;p->rlrCount=1;p->rlrs[0]=141;
 mulScheduleLegacy(&p->broadcast,132,133,10);mulScheduleExperimental(&p->broadcast);
 p->broadcast.rangingFlags=0;p->broadcast.txLeadUs=1000;p->broadcast.rxBudgetUs=5000;
 TEST_ASSERT_EQUAL_HEX32(0x856ab19d,mulRangingPlanFingerprint(p));
 nodeConfig.address[0]=133;nodeConfig.mulConfigured=true;nodeConfig.mulRole=mulAlrFollower;
 nodeConfig.mulSchedule=p->broadcast;nodeConfig.mulPlan=p;
 TEST_ASSERT_TRUE(mulNetworkInit(&nodeConfig.mulNetwork,132,133));
 mulAntennaConfigure(&radio);mulAlrAlgorithm.init(&nodeConfig,&radio);
 unsigned n=mulPlanBroadcastEncode(registers[RX_BUFFER],sizeof(registers[RX_BUFFER]),p,0,cycle,0,NULL);
 TEST_ASSERT_EQUAL(40,n);registers[RX_FINFO][0]=n+2;
 mulEncodeTimestamp(registers[RX_TIME],0);systemTime=63897600;
 registers[SYS_STATUS][1]=1<<(RXFCG_BIT-8);dwHandleInterrupt(&radio);
 TEST_ASSERT_EQUAL(1,receiveCount);TEST_ASSERT_TRUE(started);
 systemTime=mulTimestampMask(mulDecodeTimestamp(registers[TX_TIME])+63897600);
 registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
 TEST_ASSERT_EQUAL(1,completionCount);started=false;
}
void test_generatedFollowerSoftwareWakePreservesPendingPollAtEitherOperation(void) {
 for(unsigned index=0;index<2;index++) {
  setUp();mulRangingPlan_t p;generatedFollowerReady(&p,9);
  mulRangingOperation_t op;TEST_ASSERT_TRUE(mulRangingPlanOperation(&p,9,index,&op));TEST_ASSERT_EQUAL(MUL_PLAN_AA,op.kind);
  uint64_t pollAt=(uint64_t)op.pollUs*638976/10;
  unsigned stops=rxOffWrites;
  systemTime=pollAt-63897600;registers[SYS_STATUS][1]=1u<<(RXPRD_BIT-8);
  mulAlrAlgorithm.onEvent(&radio,eventTimeout);
  TEST_ASSERT_EQUAL(stops,rxOffWrites); // Do not reset a receiver finding a preamble.
  TEST_ASSERT_BITS_HIGH(1u<<(RXPRD_BIT-8),registers[SYS_STATUS][1]);
  mulTwrPacket_t packet={.type=mulTwrPoll,.id=9,.txTimestamp=pollAt};packet.stamps[0]=pollAt;
  TEST_ASSERT_TRUE(mulPlanTwrEncode(registers[RX_BUFFER],&p,index,&packet));
  registers[RX_FINFO][0]=MUL_MULTI_TWR_BYTES+2;mulEncodeTimestamp(registers[RX_TIME],pollAt);
  systemTime=pollAt+63897600; // Frame completes after semaphore wait returned false.
  registers[SYS_STATUS][1]=(1<<(RXDFR_BIT-8))|(1<<(RXFCG_BIT-8));
  mulAlrAlgorithm.onEvent(&radio,eventTimeout);
  TEST_ASSERT_BITS_HIGH(1<<(RXFCG_BIT-8),registers[SYS_STATUS][1]);
  TEST_ASSERT_EQUAL(1,receiveCount); // Still pending, not fabricated delivery.
  dwHandleInterrupt(&radio);
  TEST_ASSERT_EQUAL(2,receiveCount);TEST_ASSERT_TRUE(started); // Real POLL produced RESPONSE.
 }
}

static bool testRfRequested,extraRxEvent,stopOnReceive;
static bool irqAsserted(void) {return (registers[SYS_STATUS][1]&(1u<<(RXFCG_BIT-8)))||
                                    (registers[SYS_STATUS][0]&(1u<<TXFRS_BIT));}
static bool rfRequested(void){return testRfRequested;}
static void queuedReceive(dwDevice_t *device) {
 (void)device;receiveCount++;
 if(extraRxEvent){extraRxEvent=false;registers[SYS_STATUS][1]|=1u<<(RXFCG_BIT-8);}
 if(stopOnReceive)testRfRequested=false;
}
void test_irqLevelIsDrainedWithoutSemaphoreTokenAndCoalescedEventsAreNotCounted(void) {
 dwAttachReceivedHandler(&radio,queuedReceive);testRfRequested=true;stopOnReceive=false;extraRxEvent=true;
 registers[SYS_STATUS][1]=1u<<(RXFCG_BIT-8);
 // No token: IRQ was asserted while the owner was handling another event.
 TEST_ASSERT_TRUE(uwbServiceIrq(&radio,false,irqAsserted,rfRequested));
 TEST_ASSERT_EQUAL(2,receiveCount);TEST_ASSERT_FALSE(irqAsserted());
 // A stale/coalesced notification with no pending event must not invent RX.
 TEST_ASSERT_TRUE(uwbServiceIrq(&radio,true,irqAsserted,rfRequested));TEST_ASSERT_EQUAL(2,receiveCount);
 TEST_ASSERT_FALSE(uwbServiceIrq(&radio,false,irqAsserted,rfRequested));
}
void test_irqDrainHonorsRfOffBeforeAndBetweenCallbacks(void) {
 dwAttachReceivedHandler(&radio,queuedReceive);testRfRequested=false;stopOnReceive=true;extraRxEvent=true;
 registers[SYS_STATUS][1]=1u<<(RXFCG_BIT-8);
 TEST_ASSERT_FALSE(uwbServiceIrq(&radio,true,irqAsserted,rfRequested));TEST_ASSERT_EQUAL(0,receiveCount);
 testRfRequested=true;TEST_ASSERT_TRUE(uwbServiceIrq(&radio,true,irqAsserted,rfRequested));
 TEST_ASSERT_EQUAL(1,receiveCount);TEST_ASSERT_TRUE(irqAsserted());TEST_ASSERT_FALSE(testRfRequested);
}

static void generatedRx(const mulRangingPlan_t *p,unsigned index,const mulTwrPacket_t *packet,uint64_t arrival) {
 TEST_ASSERT_TRUE(mulPlanTwrEncode(registers[RX_BUFFER],p,index,packet));
 registers[RX_FINFO][0]=MUL_MULTI_TWR_BYTES+2;mulEncodeTimestamp(registers[RX_TIME],arrival);
 systemTime=mulTimestampMask(arrival+63897600);registers[SYS_STATUS][1]=1<<(RXFCG_BIT-8);
 dwHandleInterrupt(&radio);
}
static mulTwrPacket_t generatedTxComplete(const mulRangingPlan_t *p,unsigned index,unsigned type) {
 mulTwrPacket_t packet;
 TEST_ASSERT_TRUE(mulPlanTwrDecode(p,9,index,registers[TX_BUFFER],MUL_MULTI_TWR_BYTES,&packet));
 TEST_ASSERT_EQUAL(type,packet.type);TEST_ASSERT_EQUAL_UINT64(packet.txTimestamp,mulDecodeTimestamp(registers[TX_TIME]));
 systemTime=mulTimestampMask(packet.txTimestamp+63897600);registers[SYS_STATUS][0]=1<<TXFRS_BIT;
 dwHandleInterrupt(&radio);return packet;
}
void test_generatedFollowerCompletesBothCycleNineOperationsWithoutRemoteContextMutation(void) {
 mulRangingPlan_t p;generatedFollowerReady(&p,9);
 const uint64_t ms=63897600,tof=2131;
 for(unsigned index=0;index<2;index++) {
  mulRangingOperation_t op;TEST_ASSERT_TRUE(mulRangingPlanOperation(&p,9,index,&op));TEST_ASSERT_EQUAL(MUL_PLAN_AA,op.kind);
  systemTime=(uint64_t)op.startUs*638976/10;mulAlrAlgorithm.onEvent(&radio,eventTimeout);
  mulTwrPacket_t packet={.type=mulTwrPoll,.id=9};packet.stamps[0]=(uint64_t)op.pollUs*638976/10;
  packet.txTimestamp=packet.stamps[0];generatedRx(&p,index,&packet,packet.txTimestamp+tof);
  packet=generatedTxComplete(&p,index,mulTwrResponse);
  uint64_t p2=packet.stamps[1],p3=packet.stamps[2];
  packet.type=mulTwrFinal;
  packet.stamps[3]=mulTimestampMask(packet.stamps[0]+mulTimestampDifference(p3,p2)+2*tof);
  packet.stamps[4]=mulTimestampMask(packet.stamps[3]+20*ms);packet.txTimestamp=packet.stamps[4];
  generatedRx(&p,index,&packet,mulTimestampMask(p3+20*ms+2*tof));
  packet=generatedTxComplete(&p,index,mulTwrReport);uint32_t measured;
  TEST_ASSERT_TRUE(mulTwrCalculate(packet.stamps,&measured));TEST_ASSERT_EQUAL(tof,measured);
  packet.type=mulTwrResult;packet.tof=tof;packet.txTimestamp=mulTimestampMask(packet.stamps[4]+40*ms);
  generatedRx(&p,index,&packet,mulTimestampMask(packet.stamps[5]+40*ms));
  TEST_ASSERT_EQUAL(RX_MODE,radio.deviceMode);
 }
 TEST_ASSERT_EQUAL(7,receiveCount);TEST_ASSERT_EQUAL(5,completionCount);
}

static unsigned simultaneousTimeouts;
static void timeoutBeforeGoodRx(dwDevice_t *device) {
 simultaneousTimeouts++;
 TEST_ASSERT_TRUE(device->sysstatus[1]&(1u<<(RXFCG_BIT-8)));
 TEST_ASSERT_TRUE(device->sysstatus[2]&(1u<<(RXRFTO_BIT-16)));
 mulRxRearm(device);
}
void test_driverKeepsExistingErrorTimeoutPrecedenceOverSimultaneousGoodRx(void) {
 simultaneousTimeouts=0;dwAttachReceiveTimeoutHandler(&radio,timeoutBeforeGoodRx);
 registers[SYS_STATUS][1]=(1u<<(RXDFR_BIT-8))|(1u<<(RXFCG_BIT-8));
 registers[SYS_STATUS][2]=1u<<(RXRFTO_BIT-16);
 dwHandleInterrupt(&radio);
 TEST_ASSERT_EQUAL(1,simultaneousTimeouts);TEST_ASSERT_EQUAL(0,receiveCount);
 TEST_ASSERT_EQUAL(0,registers[SYS_STATUS][1]&(1u<<(RXFCG_BIT-8)));
 // The driver cannot identify which frame simultaneous sticky flags describe.
 // Do not silently prefer GOOD and weaken its error/timeout recovery contract.
}

void test_savedAntennaDirectionsReachHardwareAndValidation(void){
 mulAntennaSelect(15123,19234);mulAntennaConfigure(&radio);
 TEST_ASSERT_EQUAL_UINT16(15123,dwSpiRead16(&radio,TX_ANTD,NO_SUB));
 TEST_ASSERT_EQUAL_UINT16(19234,dwSpiRead16(&radio,LDE_IF,LDE_RXANTD_SUB));
 TEST_ASSERT_EQUAL_UINT64(15123,radio.antennaDelay.full);TEST_ASSERT_TRUE(mulAntennaValid(&radio));
 radio.antennaDelay.full=14498;TEST_ASSERT_FALSE(mulAntennaValid(&radio));
 mulAlrAlgorithm.init(&nodeConfig,&radio);TEST_ASSERT_TRUE(mulAntennaValid(&radio));
}

#if MUL_SLOT_TRACE
static char slotLines[4096];static bool slotWritable=true;
static bool slotSink(const char *s,unsigned n) {
 TEST_ASSERT_TRUE(n<128);if(!slotWritable)return false;
 TEST_ASSERT_TRUE(strlen(slotLines)+n<sizeof(slotLines));strncat(slotLines,s,n);return true;
}
static void slotDrain(void){for(unsigned i=0;i<24;i++)mulAlrSlotPoll(slotSink);}
static bool slotWhy(unsigned why) {
 char needle[20];snprintf(needle,sizeof(needle)," w=%u ",why);
 for(const char *p=slotLines;*p;) {
  const char *end=strchr(p,'\n'),*event=strstr(p," e=1 "),*reason=strstr(p,needle);
  if(event&&reason&&(!end||(event<end&&reason<end)))return true;
  if(!end)break;
  p=end+1;
 }
 return false;
}
#endif
static void slotPlan(mulRangingPlan_t *p,unsigned slotMs,unsigned id) {
#if MUL_SLOT_TRACE
 slotWritable=true;slotLines[0]=0;slotDrain();
#endif
 memset(p,0,sizeof(*p));p->replyMs=20;p->maxUtilization=70;p->enabled=3;
 p->aaMilliHz=p->arMilliHz=1000;p->rlrCount=1;p->rlrs[0]=141;p->aaStartDelayUs=50000;
 mulScheduleLegacy(&p->broadcast,132,id,slotMs);mulScheduleExperimental(&p->broadcast);
 p->broadcast.count=3;p->broadcast.ids[2]=id==133?134:133;
 p->broadcast.rangingFlags=0;p->broadcast.txLeadUs=1000;p->broadcast.rxBudgetUs=2000;
 TEST_ASSERT_NULL(mulRangingPlanValidate(p,NULL));
 nodeConfig.address[0]=id;nodeConfig.mulConfigured=true;nodeConfig.mulRole=mulAlrFollower;
 nodeConfig.mulSchedule=p->broadcast;nodeConfig.mulPlan=p;
 mulClockFitDefaults(&nodeConfig.mulClockConfig);nodeConfig.mulClockConfig.estimator=mulClockEstimatorKalman;
 TEST_ASSERT_TRUE(mulNetworkInit(&nodeConfig.mulNetwork,132,id));
 mulAlrAlgorithm.init(&nodeConfig,&radio);
}
static void slotReference(const mulRangingPlan_t *p,uint32_t cycle,uint64_t rx,uint64_t latency) {
 unsigned n=mulPlanBroadcastEncode(registers[RX_BUFFER],sizeof(registers[RX_BUFFER]),p,0,cycle,
   mulTimestampMask((uint64_t)cycle*p->broadcast.periodMs*63897600),NULL);
 TEST_ASSERT_EQUAL(40,n);registers[RX_FINFO][0]=n+2;mulEncodeTimestamp(registers[RX_TIME],rx);
 systemTime=mulTimestampMask(rx+latency);started=false;systemReads=preDxReads=0;
 registers[SYS_STATUS][1]=1<<(RXFCG_BIT-8);dwHandleInterrupt(&radio);
}
void test_generatedFirstFollowerShortSlotsKeepGuardsAcrossRosterAndWrap(void) {
 for(unsigned slot=5;slot<=10;slot+=5)for(unsigned id=133;id<=134;id++) {
  setUp();mulRangingPlan_t p;slotPlan(&p,slot,id);
  // Transfer latency includes IRQ/driver reads and TX setup; no zero-cost SPI.
  spiCostDtu=50*638976/10;
  for(unsigned cycle=0;cycle<12;cycle++) {
   uint64_t rx=mulTimestampMask(MUL_TIMESTAMP_MASK-500*63897600ULL+
     (uint64_t)cycle*1000*63897600+cycle*300000); // drift, native40 wrap
   fakeTicks=cycle*1000;slotReference(&p,cycle,rx,1000*63897600ULL/1000);
   TEST_ASSERT_TRUE(started);
   // No old-cycle reservation walk before the reference-to-broadcast turn.
   TEST_ASSERT_EQUAL_UINT(2+2*MUL_SLOT_TRACE,preDxReads);
   mulMultiBroadcast_t decoded;TEST_ASSERT_TRUE(mulPlanBroadcastDecode(&p,transmitted,80,&decoded));
   TEST_ASSERT_EQUAL(id,decoded.packet.source[0]);TEST_ASSERT_EQUAL(cycle,decoded.packet.sequence);
   int64_t offset=mulTimestampDifference(decoded.packet.txTimestamp,rx);
   TEST_ASSERT_TRUE(offset>=(int64_t)slot*63897600&&offset<(int64_t)slot*63897600+512);
   TEST_ASSERT_TRUE(mulTimestampDifference(mulDecodeTimestamp(registers[DX_TIME]),systemTime)>=63897600);
   systemTime=mulTimestampMask(decoded.packet.txTimestamp+63897600);
   registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
   systemTime=mulTimestampMask(rx+40*63897600ULL);fakeTicks=cycle*1000+40;
   mulAlrAlgorithm.onEvent(&radio,eventTimeout); // Missing other broadcast still permits deferred service.
#if MUL_SLOT_TRACE
   slotLines[0]=0;slotDrain();TEST_ASSERT_TRUE(slotWhy(0));
#endif
  }
 }
}
void test_generatedLatencyFailureFollowsFirstSlotRatherThanNodeIdentity(void) {
 for(unsigned first=133;first<=134;first++)for(unsigned position=1;position<=2;position++) {
  setUp();mulRangingPlan_t p;slotPlan(&p,5,first);
  if(position==2){nodeConfig.address[0]=first==133?134:133;mulAlrAlgorithm.init(&nodeConfig,&radio);}
  slotReference(&p,0,0,4500*63897600ULL/1000);
  TEST_ASSERT_EQUAL(position==2,started);
#if MUL_SLOT_TRACE
  slotLines[0]=0;slotDrain();TEST_ASSERT_TRUE(slotWhy(position==2?0:1));
#endif
 }
}
void test_generatedShortSlotMissedDeadlinesAndHardwareFailuresStayFailClosed(void) {
 for(unsigned fault=0;fault<6;fault++) {
  setUp();mulRangingPlan_t p;slotPlan(&p,5,133);
  uint64_t latency=(fault==0?4500:fault==1?16000:1000)*63897600ULL/1000;
  if(fault==2)frameCostDtu=4000*63897600ULL/1000;
  if(fault==3)badDx=true;
  if(fault==4)txWarning=true;
  if(fault==5)spiCostDtu=400*63897600ULL/1000;
  slotReference(&p,0,100*63897600ULL,latency);
  if(fault!=4){TEST_ASSERT_FALSE(started);}
  TEST_ASSERT_EQUAL(RX_MODE,radio.deviceMode);
#if MUL_SLOT_TRACE
  const unsigned reasons[]={1,7,5,3,6,1};slotLines[0]=0;slotDrain();
  TEST_ASSERT_TRUE(slotWhy(reasons[fault]));
#endif
  badDx=txWarning=false;spiCostDtu=frameCostDtu=0;
  systemTime=140*63897600ULL;mulAlrAlgorithm.onEvent(&radio,eventTimeout);
  // A missed slot is never moved/retried; a subsequent fresh reference recovers.
  slotReference(&p,1,1100*63897600ULL,63897600);TEST_ASSERT_TRUE(started);
#if MUL_SLOT_TRACE
  slotLines[0]=0;slotDrain();
#endif
 }
}
void test_threeMsExperimentalSlotRequiresFeasibleBudgetAndEnoughActualLead(void) {
 setUp();mulRangingPlan_t p;slotPlan(&p,5,133);
 p.broadcast.slotMs=3;TEST_ASSERT_NOT_NULL(mulRangingPlanValidate(&p,NULL));
 p.broadcast.rxBudgetUs=500;TEST_ASSERT_NULL(mulRangingPlanValidate(&p,NULL));
 nodeConfig.mulSchedule=p.broadcast;mulAlrAlgorithm.init(&nodeConfig,&radio);
 slotReference(&p,0,0,63897600);TEST_ASSERT_TRUE(started);
#if MUL_SLOT_TRACE
 slotLines[0]=0;slotDrain();
#endif
 systemTime=4*63897600ULL;registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
 systemTime=40*63897600ULL;mulAlrAlgorithm.onEvent(&radio,eventTimeout);
 slotReference(&p,1,1000*63897600ULL,2500*63897600ULL/1000);TEST_ASSERT_FALSE(started);
#if MUL_SLOT_TRACE
 slotLines[0]=0;slotDrain();TEST_ASSERT_TRUE(slotWhy(1));
#endif
}
void test_slotTraceBackpressureNeverBlocksOrOverwritesPartialRecord(void) {
#if MUL_SLOT_TRACE
 setUp();slotLines[0]=0;slotWritable=true;slotDrain();
 mulRangingPlan_t p;slotPlan(&p,5,133);slotReference(&p,10,0,63897600);
 slotWritable=false;mulAlrSlotPoll(slotSink);TEST_ASSERT_EQUAL_STRING("",slotLines);
 slotWritable=true;mulAlrSlotPoll(slotSink);TEST_ASSERT_NOT_NULL(strstr(slotLines,"c=10"));
 systemTime=6*63897600ULL;registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
 slotReference(&p,11,1000*63897600ULL,63897600);
 for(unsigned i=0;i<3;i++)mulAlrSlotPoll(slotSink);
 TEST_ASSERT_NULL(strstr(slotLines,"c=11 "));TEST_ASSERT_NOT_NULL(strstr(slotLines,"k=3"));
 slotDrain();TEST_ASSERT_NOT_NULL(strstr(slotLines,"c=11 ")); // FIFO preserves the next record too.
#endif
}

void test_timingRingOverflowPreservesFifoAndRadioState(void) {
#if MUL_SLOT_TRACE
 setUp();slotDrain();slotLines[0]=0;
 bool wasStarted=started;unsigned mode=radio.deviceMode;
 for(unsigned i=0;i<6;i++)mulAlrTiming(5,100+i,132,133,0,i,i+1,0,0);
 TEST_ASSERT_EQUAL(wasStarted,started);TEST_ASSERT_EQUAL(mode,radio.deviceMode);
 slotDrain();TEST_ASSERT_NOT_NULL(strstr(slotLines,"c=100 "));TEST_ASSERT_NOT_NULL(strstr(slotLines,"c=103 "));
 TEST_ASSERT_NULL(strstr(slotLines,"c=104 "));TEST_ASSERT_NULL(strstr(slotLines,"c=105 "));
#endif
}

void test_tdmaRealDriverBothFollowerPositionsKeepFiveMsLeadAndRearmAt200ms(void) {
 for(unsigned spacing=5;spacing<=10;spacing+=5)for(unsigned position=1;position<=2;position++) {
  setUp();mulRangingPlan_t p;slotPlan(&p,spacing,134);mulRangingPlanTdma(&p);p.broadcast.periodMs=200;
  nodeConfig.mulSchedule=p.broadcast;nodeConfig.address[0]=position==1?134:133;
  TEST_ASSERT_NULL(mulRangingPlanValidate(&p,NULL));mulAlrAlgorithm.init(&nodeConfig,&radio);
  spiCostDtu=50*638976/10;
  for(unsigned cycle=0;cycle<15;cycle++) {
   uint64_t rx=mulTimestampMask(MUL_TIMESTAMP_MASK-50*63897600ULL+(uint64_t)cycle*200*63897600ULL);
   fakeTicks=cycle*200;slotReference(&p,cycle,rx,63897600);
   TEST_ASSERT_TRUE(started);mulMultiBroadcast_t decoded;
   TEST_ASSERT_TRUE(mulPlanBroadcastDecode(&p,transmitted,80,&decoded));
   TEST_ASSERT_EQUAL(nodeConfig.address[0],decoded.packet.source[0]);TEST_ASSERT_EQUAL(cycle,decoded.packet.sequence);
   TEST_ASSERT_TRUE(mulTimestampDifference(decoded.packet.txTimestamp,rx)>=(int64_t)position*spacing*63897600);
   TEST_ASSERT_TRUE(mulTimestampDifference(mulDecodeTimestamp(registers[DX_TIME]),systemTime)>=63897600);
   systemTime=mulTimestampMask(decoded.packet.txTimestamp+63897600);
   registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
   TEST_ASSERT_EQUAL(RX_MODE,radio.deviceMode);
#if MUL_SLOT_TRACE
   slotLines[0]=0;slotDrain();TEST_ASSERT_TRUE(slotWhy(0));
#endif
  }
 }
}

void test_codec6FirstFollowerTurnsAtFiveMsAndRebindsOnRadioInit(void) {
 setUp();
 mulRangingPlan_t plans[2];
 slotPlan(&plans[0],5,134);
 mulRangingPlanTdma(&plans[0]);
 plans[0].broadcast.count=4;plans[0].broadcast.ids[3]=135;
 plans[0].broadcast.periodMs=100;plans[0].replyMs=5;plans[0].twrWindowMs=30;
 plans[0].enabled|=MUL_PLAN_FF;
 plans[1]=plans[0];plans[1].rlrCount=2;plans[1].rlrs[1]=142;
 TEST_ASSERT_EQUAL_HEX32(0xec2b4b2a,mulRangingPlanFingerprint(&plans[0]));
 TEST_ASSERT_EQUAL_HEX32(0xcd303f83,mulRangingPlanFingerprint(&plans[1]));
 nodeConfig.mulSchedule=plans[0].broadcast;
 spiCostDtu=50*638976/10;
 for(unsigned run=0;run<4;run++) {
  unsigned plan=run==1?1:0;
  // Apply the same radio init that OFF/ON or boot invokes. Run 2 has a
  // selected plan but an invalid RLR roster and must clear the old binding.
  mulRangingPlan_t selected=plans[plan];
  if(run==2)selected.rlrs[0]=134;
  nodeConfig.mulPlan=&selected;mulAlrAlgorithm.init(&nodeConfig,&radio);
  slotReference(&plans[1-plan],0,0,63897600);
  TEST_ASSERT_FALSE(started);
  for(unsigned cycle=0;cycle<(run==2?1:14);cycle++) {
   uint64_t rx=(uint64_t)cycle*100*63897600;
   fakeTicks=cycle*100;slotReference(&plans[plan],cycle,rx,63897600);
   TEST_ASSERT_EQUAL(run!=2,started);
   if(!started)continue;
   mulMultiBroadcast_t decoded;
   TEST_ASSERT_TRUE(mulPlanBroadcastDecode(&plans[plan],transmitted,80,&decoded));
   TEST_ASSERT_FALSE(mulPlanBroadcastDecode(&plans[1-plan],transmitted,80,&decoded));
   TEST_ASSERT_EQUAL_UINT(134,decoded.packet.source[0]);
   TEST_ASSERT_EQUAL_UINT(cycle,decoded.packet.sequence);
   int64_t offset=mulTimestampDifference(decoded.packet.txTimestamp,rx);
   TEST_ASSERT_TRUE(offset>=5*63897600&&offset<5*63897600+512);
   TEST_ASSERT_TRUE(mulTimestampDifference(mulDecodeTimestamp(registers[DX_TIME]),systemTime)>=63897600);
   systemTime=mulTimestampMask(decoded.packet.txTimestamp+63897600);
   registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
   systemTime=rx+65*63897600ULL;fakeTicks+=65;
   mulAlrAlgorithm.onEvent(&radio,eventTimeout);
#if MUL_SLOT_TRACE
   slotLines[0]=0;slotDrain();
#endif
  }
 }
}

void test_rangingAuditCapturesTheAcceptedPollBeforeReply(void) {
#if MUL_RANGING_AUDIT
 mulRangingPlan_t plan;
 slotPlan(&plan,5,135);
 mulRangingPlanTdma(&plan);
 plan.broadcast.count=4;
 plan.broadcast.ids[1]=134;plan.broadcast.ids[2]=133;plan.broadcast.ids[3]=135;
 plan.broadcast.periodMs=100;plan.replyMs=5;plan.twrWindowMs=30;
 plan.enabled|=MUL_PLAN_FF;plan.rlrCount=2;plan.rlrs[1]=142;
 nodeConfig.mulSchedule=plan.broadcast;nodeConfig.mulPlan=&plan;
 TEST_ASSERT_EQUAL_HEX32(0xcd303f83,mulRangingPlanFingerprint(&plan));
 mulAlrAlgorithm.init(&nodeConfig,&radio);
 mulLogSetLevel(mulLogDebug);
 uint64_t ref=2*100*63897600ULL;
 slotReference(&plan,2,ref,63897600);
 TEST_ASSERT_TRUE(started);
 systemTime=mulDecodeTimestamp(registers[TX_TIME])+63897600;
 registers[SYS_STATUS][0]=1<<TXFRS_BIT;dwHandleInterrupt(&radio);
 slotDrain();slotLines[0]=0;
 mulRangingOperation_t op;
 TEST_ASSERT_TRUE(mulRangingPlanOperation(&plan,2,0,&op));
 uint64_t poll=ref+(uint64_t)op.pollUs*638976/10;
 mulTwrPacket_t packet={.type=mulTwrPoll,.id=2,.txTimestamp=poll};
 packet.stamps[0]=poll;
 TEST_ASSERT_TRUE(mulPlanTwrEncode(registers[RX_BUFFER],&plan,0,&packet));
 registers[RX_FINFO][0]=MUL_MULTI_TWR_BYTES+2;
 mulEncodeTimestamp(registers[RX_TIME],poll+1024);
 registers[RX_TIME][5]=0x34;registers[RX_TIME][6]=0x12;
 registers[RX_TIME][7]=0x78;registers[RX_TIME][8]=0x56;
 systemTime=poll+63897600;
 registers[SYS_STATUS][1]=(1<<(RXFCG_BIT-8))|(1<<(LDEDONE_BIT-8));
 dwHandleInterrupt(&radio);
 TEST_ASSERT_TRUE(started);
 mulTwrPacket_t response;
 TEST_ASSERT_TRUE(mulPlanTwrDecode(&plan,2,0,registers[TX_BUFFER],MUL_MULTI_TWR_BYTES,&response));
 TEST_ASSERT_EQUAL(mulTwrResponse,response.type);
 slotDrain();
 TEST_ASSERT_NOT_NULL(strstr(slotLines,"e=4 i=132 j=135 k=0"));
 TEST_ASSERT_NOT_NULL(strstr(slotLines,"b=0000004400 w=4"));
 TEST_ASSERT_NOT_NULL(strstr(slotLines,"a=0056781234 b=0000000010 w=4"));
 mulLogSetLevel(mulLogNormal);
#endif
}
