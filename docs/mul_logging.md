# Runtime verbosity and November 3 validation

The timing correction is recorded in [mul_tdma.md](mul_tdma.md#deadline-aware-follower-ar-preparation).
Plan codec5, policy2 and fingerprint **55ADA235** are unchanged. No RF packet,
clock mathematics, antenna calibration, reply time or roster is changed.
Offline timing simulations demonstrate additional preparation margin; they do
not demonstrate physical ranging reliability or measured board WCET.

## Commands and durability

On each LPS node, use newline-terminated USB commands:

```
:cfg set verbosity quiet
:cfg set verbosity normal
:cfg set verbosity debug
:cfg show
:diag
```

On STM32 use the same commands without the colon, plus `hybrid status`,
`hybrid diag`, `hybrid ar`, `clock show` and `tlm status` for counters.
STM32 retains `summary`=normal and `full`=debug aliases and numeric0/1/2.
Factory/legacy-unset LPS defaults and new STM32 factory defaults are normal.
Existing STM32 saved0/1/2 values retain their meaning; saved2 stays debug.

Changes while RF runs are immediate **RAM-only** and report `ACTIVE verbosity;
OFF to persist`. They do not stop/restart the radio, change epochs, clear machine
telemetry queues or write nonvolatile storage. Returning to the saved level
cancels the pending save. To persist, request OFF and wait for acknowledged radio
stop. LPS main then commits and reports `SAVED verbosity`; inspect `:cfg show`
(`pending=0`). STM32 OFF commits the active configuration through its existing
journal; inspect `cfg show saved`. A reset before persistence restores the old
saved level. Flash programming during a radio deadline is deliberately avoided.
Repeated already-saved requests do not write again. Storage uncertainty never
reports successful persistence or bypasses RF-OFF gates.

LPS reuses the existing24-byte, two-slot antenna journal (384/416,32-byte
stride). Version1 means normal; version2 uses its formerly reserved byte5 for
quiet/debug. CRC, generation ordering, inactive-slot commit and full readback
remain intact. TX/RX values are copied unchanged; the legacy TLV, plan slots,
geometry source and clock configuration are untouched. Boot does not migrate or
write. Interrupted-byte and lost-commit-ack tests retain an old or new complete
record. **Before downgrading LPS firmware, save normal while OFF**: this writes a
version1 record readable by the old implementation. Old firmware cannot decode
version2 and could otherwise select an older antenna record. Never erase EEPROM
as a logging migration step. STM32 uses its existing verbosity field and schema;
no duplicate field or configuration-sector migration is introduced.

## Output policy and accounting

| Level | LPS | STM32 RLR |
|---|---|---|
|quiet|No SL1 production or successful TWR text; errors/control replies retained; `:diag` counters|No optional human packet traces/summaries; on-demand reception/clock/AR/transport counters|
|normal|MR1 plus concise TWR text (MR1 only in the audit build), idle counter summary every 5 seconds, and no SL1|Periodic reception summary in safe idle phase; concise standalone TWR results; no legacy per-packet OBS text|
|debug|SL1 e1..7 including preparation, mapping, radio arm and actual POLL; normal results/counters|Detailed legacy OBS outside RX dispatch; existing on-demand frame/clock diagnostics; all structured records|

Errors can still be lost under output pressure. Absence of a printed error is
never evidence of absence of failures. LPS `LOG` counters are boot-cumulative:
`tx_ok`, `tx_fail`, `slot_miss` (accepted reference whose follower TX could not
arm), `kalman` (completed worker), `postpone` (once per deferred observation),
`backlog`, `overrun` (worker exceeds configured allowance), `prep_fail`, `twr_ok`,
`twr_fail`, `dropped` (overflow across both queues), and `filtered` (queued
diagnostic or legacy text discarded after a level reduction). SL1 `z` retains
the same aggregate overflow meaning. The timing fields and four-part envelope
remain compatible with `analyze_mul_timing.py`.

At revision `1eeb373`, a burst of three queued traces followed by the completion
SL1 could fill the shared four-record ring before the MR1 from the same callback.
Both the successful completion and cancellation paths submit their SL1 ahead of
MR1. The ring discarded the incoming record on overflow. The queue regression
reproduces this ordering and loss without radio hardware.

MR1 now owns an eight-record FIFO. A separate four-record FIFO serves SL1 and,
in non-audit builds, standalone legacy TWR results. Main selects MR1 first at
each record boundary and retains the head slot until the last line is accepted.
A rejected first line leaves the serializer free to select MR1 on its next poll.
Once a line is accepted, the remaining parts finish in order, even if verbosity
changes. Accepted MR1 records survive level changes. Quiet still suppresses new
success submissions and SL1, while retaining ranging failure records. Continuous
MR1 backlog can starve SL1. SL1 gets service when MR1 drains, with FIFO ordering
within each class.

`:diag` exposes these additional boot-cumulative counters, with uint32 wrap:

| Counters | Meaning |
|---|---|
| `mr1_offered`, `sl1_offered` | Submissions eligible at the current verbosity and build profile |
| `mr1_queued`, `sl1_queued` | Submissions admitted |
| `mr1_emitted`, `sl1_emitted` | Records whose full set of lines was accepted by the USB CDC TX queue |
| `mr1_dropped`, `sl1_dropped` | Terminal losses from overflow, format errors, and, for SL1, queued filtering |
| `mr1_used`, `mr1_peak`, `diag_used`, `diag_peak` | Current and peak slots used, including any active record. The diagnostic FIFO can also contain legacy text. |
| `mr1_format`, `sl1_format`, `other_format` | Serialization failures. A failed legacy prefix is counted separately so the following MR1 still gets a write attempt. |
| `mr1_retry`, `sl1_retry`, `other_retry` | Rejected atomic write attempts, including backpressure or a closed port. Multiple attempts can refer to one line. `other_retry` covers legacy text and the idle summary. |

At a drained checkpoint for either class, `offered = emitted + dropped` and
`offered - queued` is the admission loss. Use counter deltas across the same boot.
The snapshot spans several console pages, so read it with RF stopped and the
queues drained when checking exact identities. The five-second idle summary
keeps its original pages. USB endpoint reset can discard bytes already accepted
into CDC, and host-side logging can lose bytes after transfer. Reconcile the raw
capture and connection boundaries against the firmware counters when validating
delivery.

The higher-priority UWB task makes a bounded slot copy and updates counters in
a critical section. Main formats outside that section, with atomic CDC writes
of up to 127 bytes. USB CDC is the experiment transport. The optional 115200-baud
8N1 UART carries legacy console output and has a nominal capacity of 11,520 B/s.
Changing its baud rate has no effect on MR1/SL1 over CDC. CDC has a 512-byte TX
queue, the logger preserves 64 bytes for control, and the USB endpoint uses
64-byte packets. Already accepted CDC bytes and a partially emitted SL1 can
delay an MR1. The priority queues cannot compensate for an indefinitely stalled
host or sustained measurement demand above the drain rate.

The 100 ms experiment schedule offers up to roughly 1.27 kB/s per ALR for
MR1 alone in the audit build (one 127-byte terminal line per cycle). A
four-line SL1 record can cost four times as much as a single line, and several
SL1 records can arrive within one radio exchange. Drain rate and burst
headroom depend on USB and host service.

The corrected GCC 13.2.1 stationary audit image uses 130,688/131,072 bytes of Flash and
15,588/16,384 bytes of RAM including stack reservations. Against the same
baseline profile, it uses 624 additional bytes of RAM. USB-only link-time
optimization fits both stationary variants within Flash. In the audit ELF the
logger producer frame is 40 bytes and the poll frame is 232 bytes, excluding
callees. Radio WCET and full stack high-water marks need board measurements.

**Verbosity never filters STM32 machine UWB packets, TDoA vectors, raw RX/TX,
clock snapshots, replay fragments, quality records, health/drop reports or
transport sequence numbers.** `samples`, `telemetry` and Wi-Fi settings remain
independent, unchanged controls. Quiet cannot guarantee a replay-complete capture
if mandatory/research telemetry already saturates UART or network queues. Keep
checking the replay validator and transport counters at every level. There is no
ESP32 firmware/protocol change.

## Earlier four-robot build and resource reference

SL1 is available by default and dormant until debug:

```sh
cd ~/Documents/lps-node-firmware
make -j4 -f profiles/stationary-ch5.mk
python3 tools/test/check_mul_image.py bin/lps-node-firmware.elf
```

The profile explicitly retains stationary channel5,6000ms propagation age and
zero separation speed. It is justified only for the stationary experiment.
No active plan or device setting is changed by building.

Measurements below predate the priority queues. Use the image checker on the
actual candidate before programming.

| Image | Flash /131072 | RAM /16384, including stack reservations |
|---|---:|---:|
|stationary production, SL1 available|130992 (80free)|14876 (1508free)|
|separate AA1 (`MUL_SLOT_TRACE=0 MUL_TWR_TRACE=1`)|130624 (448free)|15508 (876free)|

Both SL1 and AA1 together exceed Flash and are rejected by the linker. For the
optional AA1-specific investigation, explicitly build the separate variant:

```sh
make -j4 -f profiles/stationary-ch5.mk EXTRA_CFLAGS='-DMUL_SLOT_TRACE=0 -DMUL_TWR_TRACE=1'
```

Redundant menu/startup text is shortened, with all commands retained. Targeted
LTO shares helpers among console/storage/logging, radio adapters and driver;
clock-estimator object compilation and numerical flags are unchanged. The image
gate recognizes compiler `.constprop` clones while retaining symbol, stack,
workspace, Flash and RAM checks. No stack, USB queue, trace queue or clock
workspace reservation is reduced. Main/UWB stacks remain1600each, idle800,
linker MSP2048, USB queue512, clock workspace168bytes. Flash headroom is extremely
small; re-run the image gate for any flag/toolchain change.

Post-link stack reports show frames: main456, ALR event248, worker/wait328,
map296, preparation120, TWR event344, send328, success logging168 and console
command264bytes. These are individual frames, not total high-water marks;
caller/callee chains and interrupt stack must be considered. No board stack
watermark or physical timing measurement was performed.

LPS offline verification:288 production ASan/UBSan tests at each500/50/10ms
compile profile (including real-driver5/10ms TDMA tests),313 legacy/USB tests,
54 host tests and240000 bit-identical clock-state comparisons. Added coverage
includes log filtering/backpressure/overflow/maximum atomic line, persistent
migration and interrupted writes, RF-live no-write/no-restart, identical
broadcast bytes and complete Kalman state at quiet/normal/debug.

## USB enumeration regression in `472e090`

On ALR135, the operator reported that Linux read the VID/PID and product string
but timed out during `SET_CONFIGURATION` and created no CDC ACM device. The
known-good `1eeb373` rollback restored enumeration and retained plan
`CD303F83` and calibration.

The P0 build enabled LTO on the USB device library, PCD driver, and board
glue. Its linked image placed the CDC allocator's byte array at
`0x20002cc3`. The previous audit image happened to place it at the aligned
address `0x200004d0`. After `SET_CONFIGURATION` opens the class endpoints,
`CDC_Init_FS` uses `pClassData` as a `USBD_CDC_HandleTypeDef`. The failed
image's first word store at `0x08001da4` targets `0x20002ecb`. Cortex-M0
requires natural alignment for this store. The fault prevents the class
from returning to the USB core to acknowledge the request on EP0.

An offline Cortex-M0 instruction run used the linked `USBD_SetClassConfig`
and real class callbacks, with the endpoint hardware calls stubbed and
natural alignment enforced. The known-good image returned `USBD_OK` and
armed OUT. The failed image stopped at the unaligned store. Redirecting only
its class-data address to the adjacent aligned address in the emulator
allowed it to return and arm OUT. The corrected ELF does the same with a
typed static CDC object at `0x20002cc4`. The image checker now verifies the
object's final alignment and RAM bounds. LTO, both telemetry queues, and the
existing USB descriptor, endpoint, and interrupt configuration are retained.
The operator subsequently confirmed enumeration and the `cdc_acm` bind on
ALR135 with that fix. Serial communication still failed.

## USB serial regression after enumeration

The stationary audit ELF at `7a201a4` puts `UserRxBufferFS` at the odd address
`0x20000599`. Its `PCD_ReadPMA` uses a halfword store into that byte buffer.
In the linked-firmware test, the first bulk OUT packet carrying
`:status\r\n` reaches the USB interrupt and faults at `0x08009e4c` before
the CDC receive callback. The `1eeb373` ELF places the buffer at
`0x20000a20`, where the same store happens to be aligned. Both older copies
also write one extra RAM byte for odd-length packets.

USB initialization precedes the EEPROM and radio startup work, so enumeration
alone cannot show that the main loop or UWB task started. On Cortex-M0 the
fault in the USB interrupt enters the non-returning HardFault handler. Main
and UWB task execution cannot continue after that point, which explains the
silent console and subsequent unserviced transfers. The linked test
acknowledges `SET_LINE_CODING` and the DTR/RTS masks `1 → 3 → 1` on EP0
before sending any bulk OUT, including on `7a201a4`. The reported standalone
RTS-clear `EPIPE` has not been reproduced offline. Capture the request
sequence if it recurs on the corrected image.

The PMA driver now uses aligned halfword accesses on the USB peripheral side
and byte accesses on the RAM side. It copies the exact byte count, including an
odd final byte in either direction. The USB descriptors, endpoint layout,
FreeRTOS queues, and MR1/SL1 telemetry are unchanged. The offline test runs the
linked `USB_IRQHandler` against a model of STM32 endpoint registers and PMA.
It checks address and configuration setup, line coding, DTR and RTS changes,
bulk OUT, and a bulk IN reply staged by SOF from the real FreeRTOS TX queue.
Run it with `python3 tools/test/usb_cdc_irq.py bin/lps-node-firmware.elf`
using Unicorn and pyelftools. This model does not boot the scheduler or
exercise a physical USB controller.

## P0 six-robot hardware validation after approval

1. Build from the revision containing both USB fixes and archive the exact
   stationary audit image. Replace deployment copies built from `472e090`
   and `7a201a4`. Use the same command
   with `EXTRA_CFLAGS=-DMUL_RANGING_AUDIT=0` for the audit-off control. Archive
   each artifact before the next build.

   ```sh
   cd ~/Documents/lps-node-firmware
   make clean
   make -j4 -f profiles/stationary-ch5.mk BOOTLOAD=0 EXTRA_CFLAGS=-DMUL_RANGING_AUDIT=1
   python3 tools/test/check_mul_image.py bin/lps-node-firmware.elf
   cp bin/lps-node-firmware.elf bin/alr-p0-audit.elf
   cp bin/lps-node-firmware.dfu bin/alr-p0-audit.dfu
   sha256sum bin/alr-p0-audit.elf bin/alr-p0-audit.dfu
   ```

2. Save the current firmware artifacts and read back `:status`, `:cfg show`,
   `:plan show`, and `:cal show` on ALRs 132, 134, 133, and 135. Restore any
   temporary runtime verbosity to its saved value before issuing `:off` and
   waiting for `RF requested=0 running=0`. Stop the RLRs with their existing
   controls during programming. With one ALR in DFU mode at a time (legacy
   USB menu key `u`), confirm exactly one matching entry and program the
   archived artifact. USB permissions may require `sudo`.

   ```sh
   dfu-util -l -d 0483:df11
   dfu-util -d 0483:df11 -a 0 -D bin/alr-p0-audit.dfu -s :leave
   ```

   Validate ALR135 alone before flashing any other ALR. After restart, use
   `lsusb -d 0483:5740` and a live kernel log (`journalctl -kf`). Require
   the Bitcraze product identification, a `cdc_acm` bind and a resulting
   `/dev/ttyACM*` for ALR135, with no configuration timeout. Open that
   device in the existing serial terminal and send newline-terminated
   `:status`, `:cfg show`, `:plan show`, and `:cal show`. Require a
   response to each. Test both DTR/RTS combinations from clean connections,
   with DTR enabled in both. The following probe uses pyserial with hardware
   flow control disabled. Run it once with the final argument `0` and once
   with `1`, reconnecting USB between runs. Substitute the device node
   created for ALR135.

   ```sh
   python3 - /dev/ttyACM0 0 <<'PY'
   import sys, time
   import serial
   port = serial.Serial(baudrate=115200, timeout=0.25, write_timeout=2,
                        rtscts=False, dsrdtr=False)
   port.port = sys.argv[1]
   port.dtr = True
   port.rts = bool(int(sys.argv[2]))
   with port:
       port.write(b":status\r\n")
       reply, deadline = b"", time.monotonic() + 3
       while b"RF requested=" not in reply and time.monotonic() < deadline:
           reply += port.readline()
       print(reply.decode(errors="replace"))
       assert b"BOOT mode=5 addr=0x87" in reply and b"RF requested=0 running=0" in reply
   PY
   ```

   Require the same results after a power cycle. If either open or write fails
   or the command receives no response, retain the kernel log and, if
   available, a USB trace started before opening the port. Then
   restore only ALR135 with the known-good `1eeb373` DFU using the same
   DFU command with its file path. Verify rollback enumeration before
   considering the other ALRs.

   Verify RF remains off after restart and compare the readback. Retain
   codec 6 plan `CD303F83`, calibration, PHY and IDs.
   Verify the 100 ms reference cycle, slots 0/5/10/15 ms in order
   132/134/133/135, nominal POLL at 33.1 ms and 5 ms reply interval. Leave the
   RLR and ESP firmware in place. Use the same per-device procedure with the
   archived audit-off image for the control.

3. Keep positions, orientation, cabling and capture software fixed across
   runs. Capture all four ALR USB streams and the existing ROS/RLR streams to
   a new directory. Open USB capture before RF start and keep it open through
   start, stop, and counter readout. Take a pre-run `:diag` while idle. Start
   the two RLRs, the ALR followers, then reference 132. Set runtime debug on
   each running ALR with `:cfg set verbosity debug`. After warmup, retain at
   least 120 seconds. Keep recording at the end, restore saved verbosity
   before stopping RF, wait for `mr1_used=0` and `diag_used=0`, and take the
   post-run `:diag`. Save the entire bracketed USB capture for counter
   reconciliation. Use a separate settled subwindow for timing comparisons.
   Repeat at normal verbosity on the audit image and at debug on the
   audit-off control.

4. Count MR1 lines per node and outcome across the counter bracket. Require
   the counts to match `mr1_emitted` deltas, with zero `mr1_dropped` and
   `mr1_format` deltas under continuous capture. Reconcile both class
   identities and check the USB connection generation. Decode saved USB text
   with `python3 tools/analyze_mul_timing.py <alr-serial-text-files>`. Join
   e4/w0 completion SL1 to successful MR1 by node, cycle and directed pair on
   132–135, 133–134 and 134–135. Correlate e4/w2 cancellations and failure
   reasons separately. Expect all captured terminal SL1s for those pairs to
   have matching MR1s in the drained bracket. A partial SL1 within a stable USB
   session requires investigation. Record accepted SL1 loss and any retry
   increase during backpressure.

5. Compare old and new captures per scheduled pair for opportunity coverage,
   endpoint agreement on ranges, explicit failures, arm lead, exact TX
   markers, slot misses, timing overruns, and RLR vector coverage. Use the
   plan's configured minimum lead for the relevant operation. Match each
   captured MR1 against ROS output and treat capture gaps, timing regressions
   or unexplained count differences as failed validation. Preserve the prior
   DFU and return the lab to its agreed RF state after the test.

## Earlier operator-only deployment and 30-second four-robot test

None of these hardware steps were executed by the agent.

1. With existing firmware, request OFF on ALR132/134/133 and RLR141; verify
   acknowledged stop and saved OFF. Retain configuration, plan/clock and antenna
   calibration readback. Do not reset configuration or change plan55ADA235.
2. Build the stationary SL1-enabled image above. Separately on each ALR, the
   operator may run `sudo make -f profiles/stationary-ch5.mk dfu`. This target
   builds the current artifact first. After restart, confirm still OFF, channel5,
   propagation age6000, correct address/slot, estimator and saved calibration.
3. Build STM32 using `cmake --preset Universal` then
   `cmake --build --preset Universal`; run
   `python3 tests/runtime_config/check_elf.py build/Universal/EPuck_STM32.elf`.
   Operator-only RLR programming:
   `STM32_Programmer_CLI -c port=SWD -d build/Universal/EPuck_STM32.elf -v -rst`.
   Program ELF segments; never mass-erase configuration sectors. ESP32 does not
   need reflashing.
4. While OFF, set debug on each ALR and normal on RLR, verify saved values. Check
   plan codec5/policy2/hash55ADA235, roster132/134/133, RLR141,200ms period,
   0/5/10ms slots,10ms Kalman allowance,24.1..114.1ms reservation,28.1ms POLL,
   reply20ms. Do not regenerate or reconfigure a matching plan.
5. Start passive host USB/Wi-Fi recording before the operator starts RF. After
   warmup, record a full30seconds (150cycle opportunities). Stop RF, acknowledge
   OFF, retain ALR logs plus raw/compact RLR JSONL and configuration readback.
6. Analyze ALR logs with `python3 tools/analyze_mul_timing.py --help` for syntax;
   inspect SL1 e3(worker),e5(mapping/software),e6(setup/arm),e7(POLL).
   All five pairs should each receive approximately30opportunities; tally
   successes and each failure separately, especially134->141/133->141
   `late`/`late_setup`. Require >=1000us configured/armed lead, unchanged POLL
   markers, no duplicate opportunity and no Kalman backlog/overrun. Missing
   text/opportunities must remain marked unobserved, not treated as success.
7. Run the existing replay validator on the RLR recording. Check5Hz vectors,
   reference/follower sequence coverage, current relation labels, clock validity,
   exact replay matches and every transport/diagnostic drop/gap. Exclude neither
   connection boundaries nor losses silently. Compare availability with baseline.
   Then repeat at normal/quiet for bandwidth effects, using counters to assess
   missed slots/TWR outcomes. Debug traces themselves may saturate host logging;
   counters and structured telemetry remain the source of loss accounting.
