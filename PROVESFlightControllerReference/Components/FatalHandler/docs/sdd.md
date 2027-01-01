---
title: Fatal Handler
category: Core
---

# Components::FatalHandler

`FatalHandler` reboots the flight controller on F Prime `FATAL` events and Zephyr kernel fatal errors, while limiting rapid reboot loops so ground operators can recover the spacecraft.

## Fault Reboot Loop Limiter

Without a loop limiter, a recurring boot-time fault reboots the board every few seconds and blocks ground commanding. `FatalHandler` persists a quick-fault counter across warm reboots in a platform scratch word (`FaultLoopCounter`):

- **RP2350 flight boards:** `watchdog_hw->scratch[0]` at physical address `0x400D800C` (survives `SYSRESETREQ` warm reboots; cleared automatically by power-on reset; read by bench forensics).
- **`native_sim` SITL:** `PROVES_SIM_RESET_SCRATCH` host environment variable via `sim/include/reset_scratch_sim.h` (survives `sys_reboot()` re-exec; cleared by `sim/watchdog_sim.c` on simulated watchdog power cycle).

### Word Encoding

| Bits | Meaning |
|---|---|
| `[31:16]` | Magic tag `0xB20F`. Any other upper half decodes as count `0`. |
| `[15:0]` | Saturated quick-fault reboot count (`0..65535`). |

### Fault Handling Policy (`QUICK_FAULT_LIMIT = 3`)

| Count before fault | F Prime `FATAL` event (`FatalReceive`) | Kernel fault (`k_sys_fatal_error_handler`) |
|---|---|---|
| `0..2` | Stops `s_healthyTimer`, increments `scratch[0]`, reboots warm immediately (`SYS_REBOOT_WARM`) without marking clean shutdown so `ModeManager` enters `SYSTEM_FAULT` safe mode. | Increments `scratch[0]`, reboots warm immediately. |
| `>= 3` | Stops `s_healthyTimer`, emits `FatalRebootSuppressed`, stays running so ground can connect, and starts `s_suppressedRebootTimer` once (`CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S`: 900 s flight, 300 s `native_sim`). Subsequent `FATAL` events do not extend the timer. | Increments `scratch[0]`, busy-waits `SLOW_REBOOT_DELAY_S` (30 s, below the 44 s external watchdog) in 1 s steps, then reboots warm. |

### Timers and Synchronization

All reads and writes to `scratch[0]`, `FaultLoopCounter` state, and timer transitions execute under `irq_lock()` so thread context (`FatalReceive`, `clearQuickFaults`, `deferFaultReboot`), timer ISR context (`s_healthyTimer`, `s_suppressedRebootTimer`), and fault context (`k_sys_fatal_error_handler`) never race. `FatalReceive_handler` stops `s_healthyTimer` before reading `scratch[0]` so a 10-minute timer expiry cannot zero the count mid-decision.

- **`s_healthyTimer` (10 minutes):** Started at boot via `SYS_INIT`. Clears `scratch[0]` to `0` if the board stays fault-free and no `COLD_RESET` is pending.
- **`s_suppressedRebootTimer` (`CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S`):** Started on the first suppressed `FATAL`. When it expires, increments `scratch[0]` and calls `sys_reboot(SYS_REBOOT_WARM)` unless a `COLD_RESET` is pending.

### Interaction with `ResetManager` (`WARM_RESET` vs `COLD_RESET`)

- **`WARM_RESET`:** `ResetManager` signals `clearQuickFaults` immediately before `sys_reboot(SYS_REBOOT_WARM)`. `clearQuickFaults` stops both `s_healthyTimer` and `s_suppressedRebootTimer`, clears `coldResetPending`, and zeroes `scratch[0]`.
- **`COLD_RESET`:** At T=0, `ResetManager` signals `deferFaultReboot` (not `clearQuickFaults`). This stops both `s_healthyTimer` and `s_suppressedRebootTimer` and marks a `COLD_RESET` pending while leaving `scratch[0]` intact. During the 44-60 s watchdog power-cycle window, neither a recurring `FATAL` nor an expiring timer can preempt the power cycle with `SYS_REBOOT_WARM`. When JP6 is bridged (or on `native_sim`), the power cut zeroes `scratch[0]`; when JP6 is open, `ResetManager`'s 60 s `coldResetFallback` timer signals `clearQuickFaults` right before `sys_reboot(SYS_REBOOT_COLD)`.

See [Reset Manager](../../ResetManager/docs/sdd.md) for reset command sequencing.

## Ports

| Name | Type | Kind | Description |
|---|---|---|---|
| `FatalReceive` | `Svc.FatalEvent` | `sync input` | Receives F Prime `FATAL` events from `CdhCore.events`. |
| `clearQuickFaults` | `Fw.Signal` | `sync input` | Stops fault timers and zeroes `scratch[0]` before `WARM_RESET` or `COLD_RESET` fallback. |
| `deferFaultReboot` | `Fw.Signal` | `sync input` | Stops fault timers and defers `FATAL` reboots during an in-flight `COLD_RESET` without clearing `scratch[0]`. |

## Events

| Name | Severity | ID | Description |
|---|---|---|---|
| `FatalRebootSuppressed` | `WARNING_HI` | `0` | Logged when a `FATAL` event is suppressed (count >= 3 or `COLD_RESET` pending); throttled to 5. |
