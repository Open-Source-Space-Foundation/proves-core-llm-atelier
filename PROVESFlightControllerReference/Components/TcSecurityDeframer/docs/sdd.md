---
title: Tc Security Deframer
category: Security
---

# Components::TcSecurityDeframer

The TcSecurityDeframer component implements the TC ProcessSecurity flow of CCSDS 355.0-B-2 in the uplink path. It sits between TcDeframer and SpacePacketDeframer: it parses the Security Header and Trailer, validates the SPI and anti-replay sequence number, verifies the HMAC, then strips the security envelope and forwards the frame with the verification result recorded in the frame context (`authenticated` flag).

The component does not enforce policy. Frames that fail verification are still forwarded (unauthenticated) so that downstream policy — owned by ProvesRouter and its opcode bypass allowlist — can decide whether to route or reject them. This keeps knowledge of packet structure here and knowledge of policy at the edge.

## Overview

The component is a thin stateful shell over pure-function namespaces:

- `Ccsds355_0_B_2::parse` (Parser) — Security Header (SPI, sequence number) and Trailer (MAC) extraction
- `Components::validatePacket` (Validator) — SPI validation and anti-replay sequence-number window validation
- `Components::SequenceStore` — on-disk record format of the counter and the rules for restoring it at boot
- `Components::authenticatePacket` / `importHmacKey` (Authenticator) — HMAC-SHA-256 (truncated to 16 bytes) verification via PSA crypto

The component state is the last accepted sequence number (an atomic, advanced under a mutex), the persistence bookkeeping (last value known to be on disk, guarded by a second mutex) used to write that counter to file from a rate-group tick -- see [Sequence Number Persistence](#sequence-number-persistence) -- and the imported HMAC key id.

Primary data path connections:

- TcDeframer.dataOut -> TcSecurityDeframer.dataIn
- TcSecurityDeframer.dataOut -> SpacePacketDeframer.dataIn
- TcSecurityDeframer.dataReturnOut -> TcDeframer.dataReturnIn
- SpacePacketDeframer.dataReturnOut -> TcSecurityDeframer.dataReturnIn
- rateGroupStorage.RateGroupMemberOut[n] -> TcSecurityDeframer.run (one slot per instance)
- resetManager.persistReplayCounter[n] / watchdog.prepareForReboot[n] -> TcSecurityDeframer.prepareForReboot (one index per instance)

## Class Diagram

```mermaid
classDiagram
direction LR

class TcSecurityDeframer {
  +configure()
  -dataIn_handler(portNum, data, context)
  -dataReturnIn_handler(portNum, data, context)
  -run_handler(portNum, context)
  -prepareForReboot_handler(portNum)
  -GET_SEQ_NUM_cmdHandler(opCode, cmdSeq)
  -SET_SEQ_NUM_cmdHandler(opCode, cmdSeq, seqNum)
  -persistIfChanged()
  -readSequenceNumber(value)
  -writeSequenceNumber(value)
  -m_sequenceNumberLock : Os::Mutex
  -m_sequenceNumber : std::atomic~U32~
  -m_sequenceNumberWindow : U32
  -m_persistLock : Os::Mutex
  -m_persistedSequenceNumber : U32
  -m_hmacKeyId : uint32_t
}

class Ccsds355_0_B_2 {
  <<namespace>>
  +parse(buffer, size) Parser_Result
}

class PacketValidator {
  <<namespace>>
  +validatePacket(secHeader, sequenceNumber, window) Status
}

class PacketAuthenticator {
  <<namespace>>
  +importHmacKey(key, keyId) KeyImportResult
  +authenticatePacket(buffer, size, mac, keyId) AuthenticationResult
}

class TCSecurityHeader {
  +spi : uint32_t
  +sequenceNumber : uint32_t
}

class TCSecurityTrailer {
  +mac : Mac
}

class Mac {
  <<typedef>>
  +std::array~uint8_t,16~
}

TcSecurityDeframer ..> Ccsds355_0_B_2 : parses
TcSecurityDeframer ..> PacketValidator : validates
TcSecurityDeframer ..> PacketAuthenticator : authenticates
Ccsds355_0_B_2 --> TCSecurityHeader : returns
Ccsds355_0_B_2 --> TCSecurityTrailer : returns
TCSecurityTrailer --> Mac : contains
```

## Packet Format

TcDeframer strips the TC Primary Header and FECF before this component, so the buffer received on dataIn is:

- Security Header (6 bytes): SPI (2) + Sequence Number (4)
- Space Packet Primary Header (6 bytes)
- Space Packet Data Field (includes F Prime command)
- Security Trailer (16-byte MAC)

Output packet layout (forwarded per CCSDS 355.0-B-2 §3.3.3.3):

- Space Packet Primary Header (6 bytes)
- Space Packet Data Field

The MAC is HMAC-SHA-256 truncated to 16 bytes, computed over the Security Header and Data Field (everything except the Security Trailer).

### Additional resources

- [CCSDS 355.0-B-2 Space Data Link Security Protocol](https://ccsds.org/Pubs/355x0b2.pdf)

## Behavior

1. Parse the Security Header and Trailer. If the frame is too short to contain them it cannot be stripped for downstream deframing: log ParsingFailed and return the buffer upstream (drop).
2. Validate the SPI (only SPI 0 is currently supported) and the anti-replay sequence number (must be strictly ahead of the last accepted value, within SEQ_NUM_WINDOW, with U32 wraparound handled).
3. If validation passes, verify the MAC.
4. Only when all checks pass: store the received sequence number in the atomic counter, telemeter it, and set `authenticated = true` in the frame context. Frames failing any check never advance the sequence number (issue #426). No filesystem I/O happens on this path; persistence is deferred to the `run` tick (see below).
5. Strip the Security Header and Trailer and forward on dataOut with the resulting `authenticated` flag. ProvesRouter rejects unauthenticated packets unless their opcode is on the bypass allowlist.

At startup, `configure()` loads the persisted sequence number and telemeters it so the first downlinked value is correct before any command is accepted (issue #427).

## Sequence Number Persistence

The last accepted sequence number must survive a reboot so replayed frames stay rejected. Earlier versions wrote the file on every accepted frame; on the SD-card-backed FatFs deployment each write (truncate, write, close) cost several SD block programs on the 10 Hz thread that also drains the UART, and interleaved with the other filesystem users (issues #461, #465, #471). Persistence is now decoupled from frame processing. This is a write-behind design, chosen by the project lead over the write-ahead variant of PR #473 because it needs no ground resynchronization after an unplanned reboot; the trade-offs are recorded below.

1. **Read on startup.** Each instance keeps its counter in two slot files of its own, `<fileBase>.0` and `<fileBase>.1`, where `fileBase` is the argument of `configure()` (`//sequence_number_uart`, `//sequence_number_lora`, `//sequence_number_sband`). A record is the counter and its bitwise complement, 8 bytes, so a short, zeroed or half-written file fails its check. Writes alternate between the slots and move on only after a successful write, so a power loss can tear only the slot being written; the other still holds the last value written successfully. `configure()` restores with `SequenceStore::restore`:

    | On disk | Restored counter | Ground |
    |---|---|---|
    | No slot and no legacy file, and a test write succeeds | 0 (factory-fresh board) | starts at 1 |
    | Both slots valid, or one valid and one absent | the later of the valid records | no action |
    | One slot valid, the other unreadable (`SequenceNumberReadFailed`) | the valid record plus the margin (the larger of `SEQ_NUM_WINDOW` and 2^20), `SequenceNumberRestoredAhead` | resynchronize |
    | Files exist but none is readable, or the test write fails | `0x80000000`, `SequenceNumberRestoredAhead` | resynchronize |
    | No slot yet, legacy `//sequence_number.txt` valid (upgrade from the one-file format) | the legacy value plus the margin, `SequenceNumberRestoredAhead` (every instance shared that file, so it may lag this one) | resynchronize once |

    The two ahead cases trade availability for replay safety: no frame accepted before the last successful write validates again, and `GET_SEQ_NUM` stays reachable through the ProvesRouter bypass, so `make sync-sequence-number` restores commanding. Zephyr's `Os::File` reports every failed open as `OTHER_ERROR`, so absence is asked of the filesystem: only a stat result of `DOESNT_EXIST` counts as absent, and any other stat error counts as unreadable. A volume that shows no files must take the test write before the board counts as fresh; an unmounted volume would otherwise restart at 0. A value restored ahead is written to both slots at once, the unreadable one first, so another reboot restores the same value instead of jumping again. The restored value becomes the on-disk baseline for step 3.
2. **Count and compare with an atomic.** `dataIn` validates against and advances `m_sequenceNumber`, a `std::atomic<U32>`, under `m_sequenceNumberLock` (shared with `SET_SEQ_NUM`, `GET_SEQ_NUM` and `configure()`). The handler never touches the filesystem and never takes `m_persistLock`.
3. **Persist on the rate-group tick.** `run` is driven by `rateGroupStorage` in the reference deployment. `run_handler` takes `m_persistLock`, reads the atomic, and if it differs from the last value written (`m_persistedSequenceNumber`) writes it to the slot after the one written last. An idle board performs no writes; a continuous uplink performs at most one write per second per instance instead of one per frame. A failed write is logged (`SequenceNumberWriteFailed`, throttled) and moves the baseline to `value - 1` and keeps the same slot, so the next tick rewrites the counter into that slot whether or not it has moved, while the other slot keeps the last value written successfully; the counter only advances through accepted frames, so it cannot reach that baseline before the tick. The port is `sync`, not `guarded`, so the write runs on the rate-group thread and cannot block `dataIn`.
4. **Flush before an intentional reboot.** `prepareForReboot` (signalled by `ResetManager` before `sys_reboot` and by `Watchdog` on `STOP_WATCHDOG`) runs the same persist-if-changed step under `m_persistLock`, so the frame that commanded the reboot is on disk before the reboot takes effect. If a tick write is in progress the reset thread waits for it (bounded by one SD write) and then writes the newer value; the two can never interleave on the file. A flush that fails is evented (`SequenceNumberWriteFailed`) but does not stop the reboot; the reset frame then falls back to the unflushed case below.
5. **`SET_SEQ_NUM` persists immediately** to both slots under both locks (counter lock, then `m_persistLock`), so a value below the old counter cannot lose to the other slot on restore, then stores the atomic and records the value as on disk. Because all three filesystem writers (tick, `prepareForReboot`, `SET_SEQ_NUM`) share `m_persistLock`, a tick cannot overwrite a commanded value with an older one, and the non-reentrant FatFs volume never sees two concurrent opens of the file from this component. As before this change, `dataIn` waits for the duration of the operator's `SET_SEQ_NUM` write.

**Crash window.** After an unplanned reboot the restored counter lags the true last accepted value by the frames accepted since the last successful tick write: at most one tick (one second at 1 Hz) while writes succeed. A tick that waits on SD contention stretches the lag to that wait; the `rateGroupStorage` health ping bounds it. A cycle late past its FATAL limit (40 s) invokes `FatalHandler`, which triggers an immediate warm reboot (`sys_reboot(SYS_REBOOT_WARM)`), so the restored slot is normally at most about 40 s (fewer than 700 frames) behind. Under fault-loop suppression (3 or more quick faults within 10 minutes), `FatalHandler` defers the warm reboot for `CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S` (900 s) while `rateGroup1Hz` continues stroking the external watchdog, stretching the worst-case lag to about 940 s (fewer than 16,000 frames), still inside the window. Ground's next sequence number is then strictly ahead and well inside `SEQ_NUM_WINDOW` (default 50000; the UART driver drains 64 bytes per 10 Hz tick, so the link carries fewer than 3 full-size 248-byte frames per second and at most ~16 minimal command frames per second), so no ground resynchronization is needed (`test_TcSecurityDeframer_Validator.cpp`, `StaleCounterLag*` cases pin the bound). Trade-offs of write-behind, accepted by the project lead:

- Frames accepted during the final second before the reboot become replayable once after it.
- A frame that itself causes a reboot is a special case because no tick runs before the reboot: without a flush the counter would restore to the pre-reset value and the same captured frame would validate after every reboot. `COLD_RESET`/`WARM_RESET` are therefore flushed through `prepareForReboot` (step 4). `BootloaderTrigger` has no such signal, so a captured bootloader-entry frame remains replayable until a newer frame is accepted and persisted; the operational mitigation is to send one authenticated command after a commanded bootloader entry and wait at least one tick. A frame whose processing ends in a FATAL or kernel fault (FatalHandler reboots the board at once) is likewise not flushed; that path is a crash, not a commanded reboot, and falls under the ordinary crash window. The exception is `ResetManager.INJECT_FAULT`, which crashes on purpose: it signals `prepareForReboot` on both deframers (not on ModeManager) before raising the fault, so its frame is not replayable.

**Degraded paths and recovery.** The bound above holds only while the tick write succeeds. If the SD card fails persistently, `SequenceNumberWriteFailed` is logged (throttled after two occurrences) and the lag grows without bound: if the slot being retried still reads back, it is restored as is, and if it was truncated, the counter resumes one margin past the other slot, which can still lie below the last accepted value once the lag exceeds the margin. Either way, frames accepted while writes failed can replay once after a reboot. If a slot is torn by a power loss during an ordinary write, the counter resumes one margin past the other slot (step 1). In both cases ground may be outside the window after reboot and every frame is rejected with `SequenceNumberInvalid`. `GET_SEQ_NUM` is on the ProvesRouter bypass allowlist, so `make sync-sequence-number` (which reads the flight counter and moves ground to it) recovers commanding; `SET_SEQ_NUM` is not bypassable and cannot be used while desynchronized.

**Thread budget.** `run` executes on the `rateGroupStorage` thread (1 Hz, priority 14) with the other members that block on the SD card (free-space polling, delta patching), so a slow write delays those and never the watchdog stroke on `rateGroup1Hz`. A write costs one open/truncate/write/close on the SD card (milliseconds typical, occasionally a longer card pause) at most once per second per instance. With the card absent or failing, the retry runs every tick and pays the SD command timeouts; this is the same exposure the other filesystem users on that thread already have.

**Known limitations (pre-existing unless noted).**

- Resuming one margin past the backup slot covers every frame accepted since that slot was written only if those frames together moved the counter by at most the margin (2^20, or the window if larger). Ordinary commanding moves it by one per frame, at most about 16 per tick; persistent write failures (Degraded paths) and deliberate ground jumps can exceed it.
- With no readable record at all, the counter restores to the fixed value `0x80000000`. If storage stays unusable across two boots, both restore that same value, so frames accepted after the first such boot replay once after the second. Without working storage there is no persisted counter to protect.
- The legacy `//sequence_number.txt` is never deleted, because every instance reads it on its first boot after the upgrade. If both slot files of an instance are later deleted, that instance restores the stale legacy value plus the margin.
- `SET_SEQ_NUM` writes both slots. If the second write fails and power is lost before the next tick rewrites that slot, the restore is the commanded value plus the margin, which lies below the previous counter only for a set more than one margin backwards.
- A torn write that leaves the slot's previous record intact reads back as that older record: the same exposure as a power loss just before the write (Crash window).
- Formatting the filesystem removes the slot files, so the board restarts at 0 like a factory-fresh one.
- Bootloader-entry frames (`BootloaderTrigger`, which has no `prepareForReboot` signal) are not flushed before the reboot and remain replayable until a newer frame is persisted (new with this design; see Crash window for the mitigation).
- File uplink throughput remains bounded by the UART driver's 64-byte-per-tick drain; removing the per-frame write removes the SD-card cost and the filesystem interleaving from the frame path, not the driver bound.

## Parameters

| Name | Type | Default | Description |
|---|---|---|---|
| SEQ_NUM_WINDOW | U32 | 50000 (`DEFAULT_SEQ_NUM_WINDOW`) | Maximum allowed forward sequence-number distance before rejecting a packet as out-of-window. Valid range 1..2^31-1: 0 would reject every frame, and a larger value would accept old frames as ahead. An out-of-range value, set or loaded, logs `SequenceNumberWindowInvalid` and the default is used. A `PRM_SET` takes effect at once. |

## Port Descriptions

| Name | Direction | Type | Description |
|---|---|---|---|
| dataIn | Input (guarded) | Svc.ComDataWithContext | Receives frames from TcDeframer for parse, validation, and authentication. |
| dataReturnIn | Input (sync) | Svc.ComDataWithContext | Receives returned ownership for buffers previously sent through dataOut. |
| dataOut | Output | Svc.ComDataWithContext | Forwards the stripped frame downstream with the authenticated flag set in the context. |
| dataReturnOut | Output | Svc.ComDataWithContext | Returns ownership of structurally invalid frames (and relays dataReturnIn ownership upstream). |
| run | Input (sync) | Svc.Sched | Rate-group tick (1 Hz in the reference deployment); persists the sequence number to the slot files when it changed since the last successful write. |
| prepareForReboot | Input (sync) | Fw.Signal | Signalled by ResetManager/Watchdog before an intentional reboot; flushes the sequence number to the slot files under the same lock as the run tick. |

Standard AC ports are also present for command handling, events, telemetry, parameter access, and time.

## Telemetry Channels

| Name | Type | Description |
|---|---|---|
| CurrentSequenceNumber | U32 | Current accepted sequence number tracked by the component. Emitted at startup and on each accepted packet (persisted to file on the run tick, not per packet). |

Routed/bypassed/rejected packet counts are telemetered by ProvesRouter, which owns the accept/reject policy.

## Events

| Name | Severity | Parameters | Description |
|---|---|---|---|
| SequenceNumberGet | Activity High | seq_num: U32 | Logged by GET_SEQ_NUM on successful read. Format: "Sequence number is {}" |
| SequenceNumberReadFailed | Warning High (throttle 2) | status: Os.FileStatus | Logged when sequence-number read fails. Format: "Failed to read sequence number, error: {}" |
| SequenceNumberSet | Activity High | seq_num: U32 | Logged by SET_SEQ_NUM on successful write. Format: "Sequence number set to {}" |
| SequenceNumberWriteFailed | Warning High (throttle 2) | status: Os.FileStatus | Logged when a sequence-number write fails (run-tick persist, SET_SEQ_NUM, or cold-provision default). The run-tick persist retries on the next tick. Format: "Failed to write sequence number, error: {}" |
| SequenceNumberWindowInvalid | Warning High (throttle 2) | window: U32, used: U32 | `SEQ_NUM_WINDOW` is out of range; the default is used instead. |
| SequenceNumberRestoredAhead | Warning High | seq_num: U32 | A stored record was unreadable at boot, so the counter resumed ahead of every frame it may have accepted. Ground must resynchronize. |
| SequenceNumberInvalid | Warning High (throttle 2) | packet_seq_num: U32, seq_num: U32, window: U32 | Logged when anti-replay validation fails. Format: "Sequence number less than last accepted or out of window: Received={}, LastAccepted={}, Window={}" |
| AuthenticationFailed | Warning High (throttle 2) | auth_status: PacketAuthenticatorStatus, rc: I32 | Logged when MAC verification fails. Format: "Authentication failed: Status={}, PSA Return Code={}" |
| ParsingFailed | Warning High (throttle 2) | parse_status: PacketParserStatus | Logged when frame parsing fails. Format: "Parsing failed: {}" |
| SpiInvalid | Warning High (throttle 2) | packet_spi: U32 | Logged when SPI validation fails. Format: "SPI invalid: Received={}" |

## Commands

| Name | Type | Parameters | Description |
|---|---|---|---|
| GET_SEQ_NUM | Sync | None | Reads and reports the current sequence number (SequenceNumberGet event). |
| SET_SEQ_NUM | Sync | seq_num: U32 | Sets and immediately persists a new sequence number (SequenceNumberSet event). |

## Unit Tests

TcSecurityDeframer helper functionality is covered by unit tests in PROVESFlightControllerReference/test/unit-tests:

| Test File | Coverage |
|---|---|
| test_TcSecurityDeframer_Parser.cpp | Valid parse path plus parse failures for SPI, sequence number, and MAC size checks. |
| test_TcSecurityDeframer_Validator.cpp | SPI validation, out-of-window and replayed sequence numbers, window boundary, wraparound handling, and the crash-window bound for a stale restored counter (lag below/at/past the window, across wrap, replay of unpersisted frames). |
| test_TcSecurityDeframer_SequenceStore.cpp | Record round trip and torn-record detection, window range, every restore case, and a torn write at each tick never reopening an accepted frame. |
| test_TcSecurityDeframer_Authenticator.cpp | Key import failures, successful MAC verification, and failed verification with corrupted MAC or data. |

Run unit tests with:

```bash
make test-unit
```

## GDS Plugin

To send authenticated packets from GDS, build the framing plugin:

```bash
make framer-plugin
```

Then run GDS with the framing plugin enabled as configured by the project tooling.

## Generating Keys

The default authentication key header (AuthDefaultKey.h) is generated at build time from project key material via `make generate-auth-key` or `make copy-secrets`. This generated file is machine-local and not committed.

## Requirements

| Name | Description | Validation |
|---|---|---|
| AUTH001 | The component shall parse incoming frames to extract the SPI, sequence number, and MAC fields. | Unit Test |
| AUTH003 | The component shall validate that the SPI value corresponds to a configured Security Association. | Unit Test |
| AUTH004 | The component shall validate the received sequence number against the stored sequence number. | Unit Test |
| AUTH004-A | The component shall not authenticate packets with sequence numbers that are outside the acceptable window and shall log an event. | Unit Test, Inspection |
| AUTH004-B | The component shall set the stored sequence number to the sequence number transmitted in the packet only when a packet is fully validated and authenticated. | Inspection |
| AUTH004-C | The component shall allow the sequence number window to be configurable via a parameter. | Inspection |
| AUTH005 | The component shall compute the MAC over the entire frame minus the last 16-byte security trailer. | Unit Test |
| AUTH005-A | The component shall not mark packets as authenticated where the computed MAC does not match the security trailer MAC. | Unit Test |
| AUTH006 | For any parseable frame, the component shall remove the Security Header and Security Trailer and forward the remaining packet data with the verification result recorded in the frame context. | Inspection, Integration Test |
| AUTH007 | The component shall provide a command and telemetry channel to report the current sequence number to enable ground station synchronization. | Inspection, Integration Test |
| AUTH008 | The component shall not perform filesystem I/O while processing a frame on dataIn. | Inspection |
| AUTH008-A | The component shall persist the stored sequence number on the run tick only when it differs from the last successfully persisted value, and shall retry on the next tick after a failed write. | Unit Test, Inspection |
| AUTH008-D | Filesystem writes of the sequence number from the run tick, prepareForReboot and SET_SEQ_NUM shall be mutually exclusive. | Inspection |
| AUTH008-E | On prepareForReboot the component shall persist the stored sequence number before returning, so a frame that commanded the reboot is rejected after it. | Inspection |
| AUTH008-B | The sequence number window shall accept ground's next sequence number after a reboot that restored a counter up to one tick stale. | Unit Test |
| AUTH008-C | SET_SEQ_NUM shall persist the commanded sequence number before acknowledging the command. | Inspection |

Opcode-based bypass policy (formerly AUTH002) is owned by ProvesRouter; see its SDD.

## Change Log

| Date | Description |
| --- | --- |
| 2025-11-26 | Initial design. |
| 2026-07-17 | Renamed to TcSecurityDeframer, refactor to discrete responsibilities: Authenticator, Parser, Validator. Pass-through interface between TcDeframer and SpacePacketDeframer; verification result carried in frame context; policy enforcement moved to ProvesRouter. |
| 2026-10-03 | Removed the per-frame sequence-number file write. The counter is an atomic persisted on a new `run` port (1 Hz in the reference deployment) when changed, with file I/O serialized by `m_persistLock`; `SET_SEQ_NUM` still persists immediately; `prepareForReboot` (fanned out from ResetManager/Watchdog) flushes the counter before an intentional reboot (issues #461, #465, #471; write-behind alternative to PR #473). |
