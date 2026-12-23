#!/bin/bash
# Boot the native_sim build and attach a headless fprime-gds to its F' UART pty.
# Usage: [SIM_ARGS=-rt-ratio=10] [SIM_CPU=3] [SIM_REUSE_GDS=1] [SIM_GUI=1] [SIM_LINK=radio] sim/run-sil.sh <run-dir> [stop-at-seconds]
# SIM_CPU pins the sim to one CPU, which it needs to run much faster than real time.
# SIM_REUSE_GDS=1 starts only the sim when this run directory's GDS is still up.
# SIM_LINK=radio attaches the GDS to the LoRa radio's air (lora.pty) instead of the F' UART, so commands and
# telemetry go through the flight radio chain: downlinkDelay pacing, TRANSMIT, air time and half-duplex loss.
# SIM_GUI=1 also serves the browser GDS on http://127.0.0.1:5000 (SIM_GUI_PORT changes the port).
# Returns once the GDS is up. Stop both with sim/stop-sil.sh <run-dir>.
# <run-dir>/pcr-flash.bin persists across runs.
set -euo pipefail
# The sim binary embeds the authentication key, so keep the run directory's files private.
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$1"
RUN="$(cd "$1" && pwd)"
STOP_AT="${2:-3600}"
# The GDS talks to the sim over the F' UART, or over the radio's air with SIM_LINK=radio.
case "${SIM_LINK:-uart}" in
    uart) LINK_PTY=fprime.pty ;;
    radio) LINK_PTY=lora.pty ;;
    *) echo "SIM_LINK must be uart or radio, not ${SIM_LINK}" >&2; exit 2 ;;
esac
REUSE_GDS=0
if [ "${SIM_REUSE_GDS:-0}" = 1 ] && grep -qa fprime-gds "/proc/$(cat "$RUN/gds.pid" 2> /dev/null)/cmdline" 2> /dev/null; then
    REUSE_GDS=1
    # The running GDS stays on the link it started with.
    if [ "$(cat "$RUN/gds.link" 2> /dev/null)" != "$LINK_PTY" ]; then
        echo "the running GDS is not on $LINK_PTY: match SIM_LINK, or stop it with sim/stop-sil.sh" >&2
        exit 1
    fi
fi

# The sim's GDS keeps its uplink sequence number in the run directory, so it never
# moves the board's Framing/src/sequence_number.bin. `make sim-test` reads the same file.
export PROVES_SEQUENCE_NUMBER_FILE="$RUN/sequence_number.bin"
# A fresh flash image holds 0 as the last accepted uplink sequence number, and the
# deframer rejects a number equal to it, so ground starts at 1.
[ -f "$RUN/pcr-flash.bin" ] || echo 1 > "$PROVES_SEQUENCE_NUMBER_FILE"

# sys_reboot() re-execs this path, so run a copy that a rebuild cannot replace mid-run.
cp "$ROOT/build-fprime-native_sim/zephyr/zephyr.exe" "$RUN/pcr-native_sim.exe"
# Every boot points fprime.pty and lora.pty at its new ptys, so the GDS follows the sim across reboots.
rm -f "$RUN/fprime.pty" "$RUN/lora.pty"
# Each boot appends to sil.log and gds.log.
echo "== run-sil.sh $(date -Is)" >> "$RUN/sil.log"
echo "== run-sil.sh $(date -Is)" >> "$RUN/gds.log"
read -ra SIM_ARGV <<< "${SIM_ARGS:-}"
# Zephyr threads are host threads that hand off one at a time. On one CPU a hand-off is a
# plain context switch. Across CPUs it waits for an idle CPU to wake, which holds the sim near
# 25 times real time where one CPU reaches about 125.
read -ra SIM_PIN <<< "${SIM_CPU:+taskset -c $SIM_CPU}"
(cd "$RUN" && exec "${SIM_PIN[@]}" ./pcr-native_sim.exe -flash=pcr-flash.bin -stop_at="$STOP_AT" \
    -uart_2_attach_uart_cmd="ln -sfn %s fprime.pty" -uart_3_attach_uart_cmd="ln -sfn %s lora.pty" "${SIM_ARGV[@]}" >> sil.log 2>&1) &
echo $! > "$RUN/sil.pid"
# On a failed start, stop what this run started.
trap '"$ROOT/sim/stop-sil.sh" "$RUN"' EXIT

for _ in $(seq 50); do
    [ -L "$RUN/$LINK_PTY" ] && break
    sleep 0.1
done
[ -L "$RUN/$LINK_PTY" ] || { echo "sim did not open $LINK_PTY, see $RUN/sil.log" >&2; exit 1; }

if [ "$REUSE_GDS" = 1 ]; then
    # The running GDS reopens its pty when the old one closes.
    trap - EXIT
    echo "sim pid $(cat "$RUN/sil.pid"), GDS link $LINK_PTY on $(readlink "$RUN/$LINK_PTY"), reusing gds pid $(cat "$RUN/gds.pid")"
    exit 0
fi

# fprime-gds reads fprime-gds.yml from the repo root. setsid gives the GDS and its
# children one process group, so stop-sil.sh can stop them together. Unbuffered
# output lets the readiness check below see "F prime is now running" in gds.log.
cd "$ROOT"
GDS_LOG_START=$(($(wc -l < "$RUN/gds.log") + 1))
if [ "${SIM_GUI:-0}" = 1 ]; then
    GUI_ARGS=(--gui=html --gui-port "${SIM_GUI_PORT:-5000}")
else
    GUI_ARGS=(--gui=none)
fi
# With SIM_LINK=radio nothing else reads the F' UART, and a full pty stops the sim: its UART interrupt thread retries
# the write without yielding, so the sim's clock stops. A drain in the GDS's process group reads it across reboots, in
# raw mode so the pty does not echo the downlink back as uplink.
DRAIN=()
if [ "$LINK_PTY" = lora.pty ]; then
    DRAIN=(bash -c 'while :; do { stty raw -echo && cat; } < "$1" > /dev/null 2>&1; sleep 0.2; done & exec "${@:2}"' drain "$RUN/fprime.pty")
fi
PYTHONUNBUFFERED=1 setsid "${DRAIN[@]}" "$ROOT/fprime-venv/bin/fprime-gds" "${GUI_ARGS[@]}" --uart-device "$RUN/$LINK_PTY" --uart-skip-port-check \
    --dictionary "$ROOT/build-artifacts-sim/zephyr/fprime-zephyr-deployment/dict/ReferenceDeploymentTopologyDictionary.json" \
    >> "$RUN/gds.log" 2>&1 &
echo $! > "$RUN/gds.pid"
echo "$LINK_PTY" > "$RUN/gds.link"
gds_up() { awk -v start="$GDS_LOG_START" 'NR >= start && /F prime is now running/ { up = 1; exit } END { exit !up }' "$RUN/gds.log"; }
for _ in $(seq 600); do
    gds_up && break
    sleep 0.1
done
gds_up || { echo "GDS did not start, see $RUN/gds.log" >&2; exit 1; }
trap - EXIT
echo "sim pid $(cat "$RUN/sil.pid"), GDS link $LINK_PTY on $(readlink "$RUN/$LINK_PTY"), gds pid $(cat "$RUN/gds.pid")"
if [ "${SIM_GUI:-0}" = 1 ]; then
    echo "GDS in your browser: http://127.0.0.1:${SIM_GUI_PORT:-5000}"
fi
