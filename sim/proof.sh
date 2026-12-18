#!/bin/bash
# Edit-to-proof loop: rebuild, boot the new build on a fresh flash image, and run
# integration tests against it faster than real time.
# Usage: sim/proof.sh [test ...]
#   test    integration test file name, such as mode_manager_test. With none given,
#           the tests come from the changed files (git diff against HEAD): a change
#           under Components/<Name>/ picks <name>_test.py, and any other source
#           change, or a component with no test file, picks the whole suite.
# The proof boots a fresh flash image, so it starts from first-boot state every time.
# Environment:
#   SIM_RUN     run directory (default /tmp/sitl-proof). Its GDS stays up between
#               proofs, so only the first proof pays for the GDS start.
#   SIM_SPEED   flight seconds per wall-clock second, or max for as fast as the host
#               allows (default max). The tests sleep on the sim's flight clock
#               (sim/clock_sim.c), so every wait lasts the same flight time at any speed.
#   SIM_CPU     CPU the sim is pinned to (default: last allowed CPU)
#   PYTEST_ARGS extra pytest arguments
# Stop the GDS with sim/stop-sil.sh <run-dir>.
set -euo pipefail
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
RUN_ARG="${SIM_RUN:-/tmp/sitl-proof}"
SPEED="${SIM_SPEED:-max}"
if [ "$SPEED" = max ]; then SPEED_ARG=-no-rt; else SPEED_ARG="-rt-ratio=$SPEED"; fi
INT=PROVESFlightControllerReference/test/int
BUILD=build-fprime-native_sim
export PATH="$ROOT/fprime-venv/bin:$PATH"
export VIRTUAL_ENV="$ROOT/fprime-venv"

ms() { echo $(($(date +%s%N) / 1000000)); }
T0=$(ms)

[ -f "$BUILD/build.ninja" ] || { echo "no build cache, run make sim-build first" >&2; exit 1; }
ZEPHYR_TOOLCHAIN_VARIANT=host ninja -C "$BUILD" > "$BUILD/proof-build.log" 2>&1 || {
    tail -40 "$BUILD/proof-build.log" >&2
    exit 1
}
T_BUILD=$(ms)

snake() { sed -E 's/([a-z0-9])([A-Z])/\1_\2/g' <<< "$1" | tr '[:upper:]' '[:lower:]'; }
select_tests() {
    local changed whole=0 file name test
    changed=$(git diff --name-only HEAD; git ls-files --others --exclude-standard)
    while IFS= read -r file; do
        case "$file" in
            "$INT"/*_test.py) echo "$file" ;;
            PROVESFlightControllerReference/Components/*/*)
                name=${file#PROVESFlightControllerReference/Components/}
                test="$INT/$(snake "${name%%/*}")_test.py"
                if [ -f "$test" ]; then echo "$test"; else whole=1; fi
                ;;
            *.cpp | *.hpp | *.c | *.h | *.fpp | *.fppi | *.conf | *.overlay | *.dts | *.dtsi | *CMakeLists.txt | "$INT"/*.py) whole=1 ;;
        esac
    done <<< "$changed"
    [ "$whole" = 0 ] || echo "$INT"
}
if [ $# -gt 0 ]; then
    TESTS=()
    for t in "$@"; do TESTS+=("$INT/${t%.py}.py"); done
else
    mapfile -t TESTS < <(select_tests | sort -u)
    # The whole suite covers every single file.
    for t in "${TESTS[@]}"; do [ "$t" = "$INT" ] && TESTS=("$INT"); done
    [ ${#TESTS[@]} -gt 0 ] || TESTS=("$INT")
fi

mkdir -p "$RUN_ARG"
RUN="$(cd "$RUN_ARG" && pwd)"
gds_alive() {
    local pid
    pid=$(cat "$RUN/gds.pid" 2> /dev/null) && grep -qa fprime-gds "/proc/$pid/cmdline" 2> /dev/null
}
# The GDS only fits this proof if it runs with the same dictionary.
DICTIONARY="$ROOT/build-artifacts-sim/zephyr/fprime-zephyr-deployment/dict/ReferenceDeploymentTopologyDictionary.json"
DICT_SUM=$(sha256sum < "$DICTIONARY")
# A GDS left over from an earlier proof only fits this one if it has the same dictionary.
gds_alive && [ "$DICT_SUM" = "$(cat "$RUN/dictionary.sha256" 2> /dev/null)" ] || sim/stop-sil.sh "$RUN"
SIL=$(cat "$RUN/sil.pid" 2> /dev/null || true)
sim_alive() { [ -n "$SIL" ] && [ "/proc/$SIL/exe" -ef "$RUN/pcr-native_sim.exe" ]; }
if sim_alive; then
    # The previous proof's sim is not our child. Wait until it releases the
    # executable before run-sil.sh copies the new build over it.
    kill -9 "$SIL" 2> /dev/null || true
    for _ in $(seq 100); do
        sim_alive || break
        sleep 0.01
    done
    if sim_alive; then echo "could not stop sim $SIL" >&2; exit 1; fi
fi
rm -f "$RUN/pcr-flash.bin"
# A container may be allowed a noncontiguous set of CPUs.
SIM_CPU="${SIM_CPU:-$(awk -F '[-,[:space:]]+' '/^Cpus_allowed_list:/ {print $NF}' /proc/self/status)}"
SIM_REUSE_GDS=1 SIM_CPU="$SIM_CPU" SIM_ARGS="$SPEED_ARG" sim/run-sil.sh "$RUN" 360000 > /dev/null
echo "$DICT_SUM" > "$RUN/dictionary.sha256"
T_BOOT=$(ms)

RC=0
# shellcheck disable=SC2086
PROVES_SEQUENCE_NUMBER_FILE="$RUN/sequence_number.bin" PROVES_FLIGHT_CLOCK_FILE="$RUN/flight_clock.bin" pytest "${TESTS[@]}" -m "not sync_sequence_number and not format_filesystem and not ota and not slow" \
    --deployment build-artifacts-sim/zephyr/fprime-zephyr-deployment --dictionary "$DICTIONARY" \
    --bare-flight-controler-board --with-watchdog-jumper \
    ${PYTEST_ARGS:-} > "$RUN/proof-test.log" 2>&1 || RC=$?
T_TEST=$(ms)
tail -1 "$RUN/proof-test.log"
[ "$RC" = 0 ] || { grep -E '^(FAILED|ERROR)' "$RUN/proof-test.log" || tail -30 "$RUN/proof-test.log"; }
echo "proof: build $((T_BUILD - T0)) ms, boot $((T_BOOT - T_BUILD)) ms, test $((T_TEST - T_BOOT)) ms, total $((T_TEST - T0)) ms (${TESTS[*]#"$INT"/}, speed $SPEED)"
exit "$RC"
