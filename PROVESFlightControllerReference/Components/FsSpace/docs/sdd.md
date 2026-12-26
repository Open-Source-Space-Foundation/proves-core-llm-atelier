---
title: Fs Space
category: Storage
---

# Components::FsSpace

Reports the free and total bytes of the volume that holds the path given to `configure()`. The reference topology
passes `/.`, a path inside the SD card volume mounted at `/`: Zephyr's `fs_statvfs` rejects the bare `/`.

`run` calls `fs_statvfs`, which takes the FatFs volume lock and can block behind other file-system work. The reference
topology therefore drives it from `rateGroupStorage`, the low-priority 1 Hz rate group, not from `rateGroup1Hz`, which
strokes the watchdog.

When the read fails, the telemetry keeps its last good values and the component emits `FreeSpaceReadFailed`. The event
is throttled to one until a read succeeds again.

## Telemetry
| Name | Description |
|---|---|
| FreeSpace | Free space in bytes |
| TotalSpace | Total space in bytes |

## Events
| Name | Severity | Description |
|---|---|---|
| FreeSpaceReadFailed | WARNING_LO | The free-space read failed; arguments are the path and the `Os.FileSystemStatus` |


## Change Log
| Date | Description |
|---|---|
|---| Initial Draft |
