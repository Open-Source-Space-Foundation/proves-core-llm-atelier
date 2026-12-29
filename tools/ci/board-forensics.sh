#!/usr/bin/env bash
# Record what the flight board is doing, so a board that went silent on the bench can be diagnosed: USB devices
# and the kernel log, five SWD samples of core 0 (registers, fault status, watchdog reset reason, fault reboot
# count) and the supply's measured current once a second (an external watchdog power cycle shows as a drop every
# ~44 s). Never flashes, formats or resets the board. Always exits 0. Linux runners only.
#
# Usage: board-forensics.sh end [current-sample-s]   read the board as it is (a failed job, before power-off)
#        board-forensics.sh start                    switch the supply on with the image the last job left, watch
#                                                    50 s for USB, and take the full reading only if the board
#                                                    never enumerates or drops off again (the only supply change)
# Writes board-forensics/<label>/.
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

LABEL=${1:?usage: $0 <start|end> [current-sample-s]}
SAMPLE_S=${2:-90}
# At job start the step has 300 s in all; 60 s still spans one ~44 s watchdog power cycle
[ "$LABEL" = start ] && SAMPLE_S=${2:-60}
OUT="board-forensics/$LABEL"
mkdir -p "$OUT"

# Same values integration-setup puts in GITHUB_ENV; fill any missing keys when the job failed before that ran
# or when only a subset (for example PSU_TYPE) was passed externally.
if [ -r ~/actions-runner/.env ] && { [ -z "${PSU_TYPE:-}" ] || [ -z "${OPENOCD_ADAPTER_SERIAL:-}" ] || [ -z "${BOARD_TTY:-}" ]; }; then
    while IFS= read -r line || [ -n "$line" ]; do
        [[ "$line" =~ ^[[:space:]]*(#|$) ]] && continue
        [[ "$line" != *=* ]] && continue
        key="${line%%=*}"
        val="${line#*=}"
        key="${key#"${key%%[![:space:]]*}"}"
        key="${key%"${key##*[![:space:]]}"}"
        [[ "$key" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || continue
        [ -n "${!key:-}" ] && continue
        if [[ "$val" =~ ^\"(.*)\"$ || "$val" =~ ^\'(.*)\'$ ]]; then
            val="${BASH_REMATCH[1]}"
        fi
        export "${key}=${val}"
    done <~/actions-runner/.env
fi

board_up() { ./tools/ci/detect-board-tty.sh --once >/dev/null 2>&1; }

if [ "$LABEL" = start ]; then
    timeout -k 5 30 ./tools/ci/psu on
    up="" dropped=""
    for i in $(seq 1 50); do
        if board_up; then
            up=${up:-$i}
        elif [ -n "$up" ]; then
            dropped=$i
            break
        fi
        sleep 1
    done
    if [ -n "$up" ] && [ -z "$dropped" ]; then
        echo "board-forensics: board enumerated ${up} s after power-up and stayed up; no reading needed"
        exit 0
    fi
    echo "::warning::Board enumerated at ${up:-never} s and dropped at ${dropped:-never} s after power-up; recording forensics"
fi
echo "board-forensics: $LABEL -> $OUT"

{
    date -u +%FT%TZ
    echo "--- board tty"
    ./tools/ci/detect-board-tty.sh --once 2>&1
    echo "--- lsusb"
    lsusb 2>&1
    echo "--- lsusb -t"
    lsusb -t 2>&1
    echo "--- serial nodes"
    ls -l /dev/serial/by-id/ /dev/ttyACM* /dev/ttyBOARD 2>&1
} >"$OUT/usb.txt"

# journalctl exits 0 with only a hint when the user may not read the journal; fall back to dmesg then
{
    id
    timeout 20 journalctl -k --since "-45 min" --no-pager -o short-iso 2>&1
} >"$OUT/kernel.log"
# dmesg -T drifts (19 s on the Pi 500), so keep the kernel's own seconds since boot and log the anchor to convert them
if ! grep -qE '^[0-9]{4}-' "$OUT/kernel.log"; then
    {
        echo "dmesg anchor: utc $(date -u +%Y-%m-%dT%H:%M:%S.%NZ) uptime $(cut -d' ' -f1 /proc/uptime) s"
        timeout 20 dmesg
    } >>"$OUT/kernel.log" 2>&1
fi

# Halt, read, resume, five times 1 s apart: a PC that never moves is a hang, one that moves is a running image.
# USE_CORE 0 makes core 0 the only target: with the default SMP pair a resume fails on the core that was not
# halted and leaves core 0 stopped, so every sample would read the same PC. The last line is a VERDICT.
OPENOCD=(timeout -k 5 60 "$HOME/openocd/src/openocd" -s "$HOME/openocd/tcl" -f interface/cmsis-dap.cfg)
[ -n "${OPENOCD_ADAPTER_SERIAL:-}" ] && OPENOCD+=(-c "adapter serial $OPENOCD_ADAPTER_SERIAL")
OPENOCD+=(-c "set USE_CORE 0" -f target/rp2350.cfg -c "adapter speed 5000")
"${OPENOCD[@]}" -f "$SCRIPT_DIR/rp2350-forensics.tcl" >"$OUT/swd.txt" 2>&1
grep -E "^(SWD|SAMPLE|VERDICT)|Error" "$OUT/swd.txt"

# The whole supply status on one line per second; "output" shows a supply that switched itself off
end=$((SECONDS + SAMPLE_S))
while [ "$SECONDS" -lt "$end" ]; do
    printf '%s %s\n' "$(date -u +%T)" "$(timeout -k 2 10 ./tools/ci/psu status 2>&1 | tr -s ' \n' ' ')"
    sleep 1
done >"$OUT/current.txt"
tail -n 5 "$OUT/current.txt"
exit 0
