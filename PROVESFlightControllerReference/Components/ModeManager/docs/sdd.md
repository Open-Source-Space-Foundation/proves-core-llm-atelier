---
title: Mode Manager
category: Core
---

# Components::ModeManager

The ModeManager component manages system operational modes and orchestrates transitions between NORMAL and SAFE_MODE. It evaluates voltage conditions and detects unintended reboots to make mode decisions, controls power to non-critical subsystems during transitions, and maintains/persists mode state across reboots.

## Requirements
| Name | Description | Validation |
|---|---|---|
| MM0001 | The ModeManager shall maintain two operational modes: NORMAL and SAFE_MODE | Integration Testing |
| MM0002 | The ModeManager shall enter safe mode when commanded manually via FORCE_SAFE_MODE command | Integration Testing |
| MM0003 | The ModeManager shall enter safe mode when requested by external components via forceSafeMode port | Integration Testing |
| MM0004 | The ModeManager shall exit safe mode only via explicit EXIT_SAFE_MODE command or automatic voltage recovery | Integration Testing |
| MM0005 | The ModeManager shall turn off all 8 load switches when entering safe mode | Integration Testing |
| MM0006 | The ModeManager shall turn on face load switches (0-5) when exiting safe mode; payload switches (6-7) remain off | Integration Testing |
| MM0007 | The ModeManager shall persist mode state to non-volatile storage and restore on initialization | Integration Testing |
| MM0008 | The ModeManager shall detect unintended reboots and enter safe mode with reason SYSTEM_FAULT | Integration Testing |
| MM0009 | The ModeManager shall automatically enter safe mode when voltage drops below configurable threshold | Integration Testing |
| MM0010 | The ModeManager shall automatically exit safe mode (LOW_BATTERY or BATTERY_UNKNOWN only) when voltage recovers above configurable threshold | Integration Testing |
| MM0011 | The ModeManager shall stop the watchdog if no authenticated packet is received within COMM_LOSS_TIME of boot or of the last packet, and enter safe mode with reason COMMAND_LOSS when it is in NORMAL mode. In SAFE_MODE it keeps the existing reason | Unit Testing, Integration Testing |
| MM0012 | The ModeManager shall skip the low-battery entry and recovery checks on a tick whose voltage read failed, and count those ticks in VoltageReadFailures telemetry | Unit Testing |
| MM0013 | The ModeManager shall use the default value of a mode parameter group when SafeModeRecoveryVoltage is not above SafeModeEntryVoltage, SafeModeDebounceSeconds is 0, or COMM_LOSS_TIME is under 1 s, and report it | Unit Testing |
| MM0014 | The ModeManager shall run mode transitions one at a time: every handler that reads or changes the mode holds the component lock | Inspection |
| MM0015 | The ModeManager shall enter safe mode with reason BATTERY_UNKNOWN from NORMAL when the voltage read fails on SafeModeDebounceSeconds consecutive ticks | Unit Testing, Integration Testing |
| MM0016 | The ModeManager shall not re-enter BATTERY_UNKNOWN safe mode after an EXIT_SAFE_MODE leaves BATTERY_UNKNOWN while no valid read has been seen, until a read succeeds; this override persists across reboots | Unit Testing (reboot), Integration Testing (override) |

## Class Diagram

```mermaid
classDiagram
    class ModeManager {
        <<Passive Component>>
        - m_mode: SystemMode
        - m_safeModeEntryCount: U32
        - m_safeModeReason: SafeModeReason
        - m_safeModeVoltageCounter: U32
        - m_recoveryVoltageCounter: U32
        - m_commandLossCounter: U32
        + init(instance)
        - run_handler()
        - forceSafeMode_handler(reason)
        - getMode_handler(): SystemMode
        - prepareForReboot_handler()
        - packetRouted_handler()
        - enterSafeMode(reason, sequence)
        - exitSafeMode()
    }
    class SystemMode {
        <<enumeration>>
        SAFE_MODE = 1
        NORMAL = 2
    }
    class SafeModeReason {
        <<enumeration>>
        NONE = 0
        LOW_BATTERY = 1
        SYSTEM_FAULT = 2
        GROUND_COMMAND = 3
        EXTERNAL_REQUEST = 4
        LORA = 5
        COMMAND_LOSS = 6
        BATTERY_UNKNOWN = 7
    }
    ModeManager --> SystemMode
    ModeManager --> SafeModeReason
```

## Ports

### Input Ports
| Name | Type | Kind | Description |
|---|---|---|---|
| run | Svc.Sched | guarded | 1Hz periodic calls for telemetry, voltage monitoring, and command loss detection |
| forceSafeMode | ForceSafeModeWithReason | guarded | Safe mode requests from external components |
| getMode | GetSystemMode | sync | Query current system mode |
| prepareForReboot | Fw.Signal | guarded | Set clean shutdown flag before intentional reboot |
| packetRouted | Fw.Signal | sync | Resets the command loss timer when an authenticated packet is received from ProvesRouter |

### Output Ports
| Name | Type | Description |
|---|---|---|
| modeChanged | SystemModeChanged | Notifies components of mode changes |
| loadSwitchTurnOn | Fw.Signal [6] | Turn on the face load switches |
| loadSwitchTurnOff | Fw.Signal [8] | Turn off load switches |
| voltageGet | Drv.VoltageGet | Query system voltage; a FAILURE status skips the low-battery checks that tick |
| stopWatchdog | Fw.Signal | Stops the hardware watchdog to trigger a power cycle (called on command loss) |

## Commands

| Name | Description |
|---|---|
| FORCE_SAFE_MODE | Forces safe mode with reason GROUND_COMMAND; OK no-op in safe mode (keeps the reason) |
| EXIT_SAFE_MODE | Exits safe mode; OK no-op in NORMAL mode |
| GET_CURRENT_MODE | Reports the mode in an event |
| GET_SAFE_MODE_REASON | Reports the safe mode reason in an event |

All commands are guarded, as are `run`, `forceSafeMode` and `prepareForReboot`, so the rate group, the command dispatcher and the reboot callers never change the mode at the same time. `getMode` stays sync and lock-free so a component the mode broadcast calls can read the mode back without deadlock.

## Parameters

Voltage thresholds and command loss timeout are configurable via F-Prime parameters:

| Parameter | Type | Default | Description |
|---|---|---|---|
| SafeModeEntryVoltage | F32 | 6.7 | Voltage (V) below which safe mode is entered |
| SafeModeRecoveryVoltage | F32 | 8.0 | Voltage (V) above which safe mode can be exited |
| SafeModeDebounceSeconds | U32 | 10 | Consecutive seconds required for transitions |
| COMM_LOSS_TIME | Fw.TimeIntervalValue | {seconds=3*60*60*24} | Time without an authenticated packet before command loss safe mode entry (default: 3 days) |

Parameters can be modified at runtime via `PRM_SET` commands. Each tick checks them: when SafeModeRecoveryVoltage is not above SafeModeEntryVoltage (the mode would flap), SafeModeDebounceSeconds is 0, or COMM_LOSS_TIME is under 1 s (a power cycle on every boot), ModeManager uses the defaults for that group (the three voltage parameters together, or COMM_LOSS_TIME alone) and emits `ModeParametersInvalid` once until a valid set.

## Events

| Name | Severity | Description |
|---|---|---|
| EnteringSafeMode | WARNING_HI | Entering safe mode with reason string |
| ExitingSafeMode | ACTIVITY_HI | Manually exiting safe mode |
| AutoSafeModeEntry | WARNING_HI | Auto-entry due to low or unreadable voltage |
| AutoSafeModeExit | ACTIVITY_HI | Auto-exit due to voltage recovery |
| BatteryUnknownOverride | WARNING_LO | The ground overrode a dead battery sensor (true), or a read succeeded and ended the override (false) |
| UnintendedRebootDetected | WARNING_HI | Unintended reboot detected on startup |
| ManualSafeModeEntry | ACTIVITY_HI | Safe mode commanded via FORCE_SAFE_MODE |
| ExternalFaultDetected | WARNING_HI | External component triggered safe mode |
| PreparingForReboot | ACTIVITY_HI | Clean shutdown flag being set |
| StatePersistenceFailure | WARNING_LO | State save/load failed |
| CommandLossDetected | WARNING_HI | Command loss timeout exceeded; the watchdog is stopped and, from NORMAL, safe mode is entered with reason COMMAND_LOSS |
| SafeModeRequestIgnored | WARNING_LO | forceSafeMode called while already in safe mode |
| ModeParametersInvalid | WARNING_HI | Stored mode parameters break their bounds; the invalid group uses its defaults |

## Telemetry

| Name | Type | Description |
|---|---|---|
| CurrentMode | U8 | Current mode (1=SAFE_MODE, 2=NORMAL) |
| SafeModeEntryCount | U32 | Times safe mode entered (persists across reboots) |
| CurrentSafeModeReason | SafeModeReason | Current reason (NONE if not in safe mode) |
| VoltageReadFailures | U32 | Ticks since boot whose voltage read failed (low-battery checks skipped on those ticks) |
| BatteryUnknownOverride | bool | True while failed reads are ignored after exiting BATTERY_UNKNOWN safe mode |

## State Persistence

State is persisted to `/mode_state.bin`:
- Current mode (U8)
- Safe mode entry count (U32)
- Safe mode reason (U8)
- Clean shutdown flag (U8)
- Battery-unknown override (U8), in what was the struct's tail padding, so older files still load

On load, a file whose mode is not a valid `SystemMode` or whose reason is not a valid `SafeModeReason` (e.g. a torn write) is treated as corrupt: `StatePersistenceFailure` is emitted with `"load-corrupt"` and the mode byte, or `"load-corrupt-reason"` and the reason byte, and defaults (NORMAL, count 0, reason NONE) are used instead of asserting.

## Safe Mode Reason Logic

| Reason | Trigger | Auto-Recovery |
|---|---|---|
| LOW_BATTERY | Voltage below threshold | Yes (when voltage recovers) |
| BATTERY_UNKNOWN | Voltage read failed for the debounce period | Yes (when reads succeed and voltage recovers) |
| SYSTEM_FAULT | Unintended reboot detected | No |
| GROUND_COMMAND | FORCE_SAFE_MODE command | No |
| EXTERNAL_REQUEST | forceSafeMode port call with reason NONE | No |
| COMMAND_LOSS | Command loss timeout while in NORMAL | No |
| LORA | LoRa communication fault | No |

## Load Switch Mapping

| Index | Subsystem | NORMAL | SAFE_MODE |
|---|---|---|---|
| 0-5 | Satellite Faces | ON | OFF |
| 6-7 | Payload Power/Battery | OFF | OFF |

> When exiting to NORMAL, only face switches (0-5) turn ON. Payload switches must be controlled separately.

## Sequence Diagrams

### Command Loss Detection
```mermaid
sequenceDiagram
    participant AuthRouter as ProvesRouter
    participant ModeManager
    participant RateGroup

    AuthRouter->>ModeManager: packetRouted() [on each authenticated packet]
    Note over ModeManager: Resets m_commandLossCounter to 0 (it also starts at 0 on boot)

    loop Every 1Hz (no packets received)
        RateGroup->>ModeManager: run()
        ModeManager->>ModeManager: Increment counter, check counter >= COMM_LOSS_TIME
    end
    Note over ModeManager: Timeout exceeded
    ModeManager->>ModeManager: log CommandLossDetected event
    ModeManager->>ModeManager: enterSafeMode(COMMAND_LOSS) if NORMAL
    ModeManager->>ModeManager: stopWatchdog (power cycle)
```

### Safe Mode Entry (Low Voltage)
```mermaid
sequenceDiagram
    participant RateGroup
    participant ModeManager
    participant INA219
    participant LoadSwitches

    loop Every 1Hz
        RateGroup->>ModeManager: run()
        ModeManager->>INA219: voltageGet_out()
        INA219-->>ModeManager: voltage, SUCCESS
        ModeManager->>ModeManager: Increment counter if voltage < threshold, else reset it
    end
    Note over ModeManager: After debounce period
    ModeManager->>ModeManager: enterSafeMode(LOW_BATTERY)
    ModeManager->>LoadSwitches: Turn off all 8 switches
```

### Unintended Reboot Detection
```mermaid
sequenceDiagram
    participant Boot
    participant ModeManager
    participant FlashStorage

    Boot->>ModeManager: init()
    ModeManager->>FlashStorage: Load state
    FlashStorage-->>ModeManager: cleanShutdown=0, mode=NORMAL
    ModeManager->>ModeManager: Detect unintended reboot
    ModeManager->>ModeManager: enterSafeMode(SYSTEM_FAULT)
```

## Design Notes

- **Hysteresis**: Entry threshold (6.7V) < Recovery threshold (8.0V) prevents oscillation
- **Debounce**: Configurable consecutive samples prevent spurious transitions
- **Reason tracking**: Only LOW_BATTERY and BATTERY_UNKNOWN allow auto-recovery; other reasons require manual EXIT_SAFE_MODE
- **Unknown battery**: A board that cannot read its battery cannot rule out a draining bus, so it sheds load. If the sensor is dead rather than the battery, the ground sends EXIT_SAFE_MODE from BATTERY_UNKNOWN while no valid read has been seen. That sets a persisted override, so the board stays in NORMAL across reboots until the first good read clears it
- **Mode query**: Both pull (getMode) and push (modeChanged) patterns supported
- **Command loss ownership**: ProvesRouter signals `packetRouted` on each routed packet; ModeManager owns the timer and the mode transition, keeping routing and mode management as separate concerns
- **Command loss thread safety**: `m_commandLossStartTime` is protected by `m_commandLossMutex` since `packetRouted_handler` (called from the radio thread) and `run_handler` (called from the rate group thread) may run concurrently
