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

LABEL=${1:?usage: $0 <start|end> [current-sample-s]}
SAMPLE_S=${2:-90}
# At job start the step has 300 s in all; 60 s still spans one ~44 s watchdog power cycle
[ "$LABEL" = start ] && SAMPLE_S=${2:-60}
OUT="board-forensics/$LABEL"
mkdir -p "$OUT"

# Same values integration-setup puts in GITHUB_ENV; needed when the job failed before that ran
if [ -z "${PSU_TYPE:-}" ] && [ -r ~/actions-runner/.env ]; then
    while IFS= read -r line || [ -n "$line" ]; do
        [[ "$line" =~ ^#.*$ || -z "$line" ]] && continue
        export "${line?}"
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
TCL=$(mktemp --suffix .tcl)
trap 'rm -f "$TCL"' EXIT
cat >"$TCL" <<'EOF'
proc rd {a} {
    if {[catch {set v [lindex [read_memory $a 32 1] 0]}]} { return "?" }
    return [format 0x%08x $v]
}
init
echo "SWD targets: [target names]"
# TIMER0 TIMERAWL stops while a core is debug-halted (DBGPAUSE, reset value 3), so it moves between two samples
# only if the resume worked and the core ran. Same PC with a WFI just before it is the idle thread, not a hang.
set pcs {}
set ticks {}
set wfi 0
set invalid {}
for {set i 0} {$i < 5} {incr i} {
    if {[catch {halt 1000} err]} {
        echo "SAMPLE $i [target current] halt failed: $err"
        lappend invalid "halt $i failed"
        sleep 1000
        continue
    }
    set regs {}
    foreach r {pc lr sp msp psp xPSR control primask} {
        if {![catch {set v [reg $r]}]} { lappend regs [string trim $v] }
    }
    if {![catch {set pc [lindex [string trim [reg pc]] end]}]} {
        lappend pcs $pc
        if {![catch {set op [lindex [read_memory [expr {$pc - 2}] 16 1] 0]}] && $op == 0xbf30} { incr wfi }
    }
    lappend ticks [rd 0x400B0028]
    echo "SAMPLE $i [target current] [join $regs {; }]"
    echo "SAMPLE $i CFSR=[rd 0xE000ED28] HFSR=[rd 0xE000ED2C] MMFAR=[rd 0xE000ED34] BFAR=[rd 0xE000ED38] SFSR=[rd 0xE000EDE4] WDREASON=[rd 0x400D8008] SCRATCH0=[rd 0x400D800C] TIMERAWL=[lindex $ticks end] DBGPAUSE=[rd 0x400B002C]"
    if {[catch {resume} err]} {
        echo "SAMPLE $i resume failed: $err"
        lappend invalid "resume $i failed"
    }
    sleep 1000
}
foreach t [target names] { catch {$t resume} }
set moved 0
for {set i 1} {$i < [llength $ticks]} {incr i} {
    set a [lindex $ticks [expr {$i - 1}]]
    set b [lindex $ticks $i]
    if {$a ne "?" && $b ne "?" && (($b - $a) & 0xffffffff) > 500000} { incr moved }
}
set npc [llength $pcs]
set nuniq [llength [lsort -unique $pcs]]
if {$npc < 2 || $moved < $npc - 1} {
    lappend invalid "the timer moved over $moved of [expr {$npc - 1}] gaps, so the core did not run between every sample"
}
if {[llength $invalid]} {
    echo "VERDICT samples not valid: [join $invalid {; }]"
} elseif {$nuniq > 1} {
    echo "VERDICT running: $nuniq different pcs in $npc samples"
} elseif {$wfi == $npc} {
    echo "VERDICT idle: pc [lindex $pcs 0] right after a WFI in all $npc samples, the core ran between them"
} else {
    echo "VERDICT stuck: pc [lindex $pcs 0] in all $npc samples, the core ran between them"
}
shutdown
EOF
"${OPENOCD[@]}" -f "$TCL" >"$OUT/swd.txt" 2>&1
grep -E "^(SWD|SAMPLE|VERDICT)|Error" "$OUT/swd.txt"

# The whole supply status on one line per second; "output" shows a supply that switched itself off
end=$((SECONDS + SAMPLE_S))
while [ "$SECONDS" -lt "$end" ]; do
    printf '%s %s\n' "$(date -u +%T)" "$(timeout -k 2 10 ./tools/ci/psu status 2>&1 | tr -s ' \n' ' ')"
    sleep 1
done >"$OUT/current.txt"
tail -n 5 "$OUT/current.txt"
exit 0
