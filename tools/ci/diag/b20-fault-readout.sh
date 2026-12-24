#!/usr/bin/env bash
# TEMPORARY, diagnostic branch only (B20 bench boot loop). Never merged.
# Halts the board over SWD after boot and prints where the first fault stopped it:
# g_diagFatalReason, the exception frame, the current thread and its stack, the
# core registers and the fault status registers, with code addresses symbolized.
# Then reads every thread stack (the build fills them with 0xaa, CONFIG_INIT_STACKS)
# and prints each one's high-water mark, and the fault reboot count word.
# Usage: b20-fault-readout.sh <nm -n -S -C output of the same build's zephyr.elf> [first-wait-s]
set -uo pipefail

NM_FILE=${1:?usage: $0 <nm file> [first-wait-s]}
FIRST_WAIT_S=${2:-15}
ATTEMPTS=${ATTEMPTS:-3}  # readouts while no fault is recorded; 1 reads once and resumes the board
LOG=diag-readout.log
: >"$LOG"

sym() { awk -v s="$1" '$NF == s { print "0x" $1; exit }' "$NM_FILE"; }
KERNEL=$(sym _kernel)
REASON=$(sym g_diagFatalReason)
ESF=$(sym g_diagFatalEsf)
for v in KERNEL REASON ESF; do
    [ -n "${!v}" ] || { echo "DIAG ERROR: symbol for $v not found in $NM_FILE"; exit 1; }
done
echo "DIAG symbols: _kernel=$KERNEL g_diagFatalReason=$REASON g_diagFatalEsf=$ESF"
# Stack regions as a Tcl list of {name addr bytes}; the pooled F' thread stacks are split into their slots
STACKS=$(python3 -I -c '
import sys
pool_n, out = int(sys.argv[2]), []
for line in open(sys.argv[1]):
    f = line.split(None, 3)
    if len(f) == 4 and f[2] in "bBdD" and "stack" in f[3] and int(f[1], 16) >= 256:
        addr, size, name = int(f[0], 16), int(f[1], 16), f[3].strip()
        if name == "dynamic_stack":
            slot = size // pool_n
            out += ["{dynamic_stack[%d] 0x%x %d}" % (i, addr + i * slot, slot) for i in range(pool_n)]
        else:
            out.append("{%s 0x%x %d}" % (name, addr, size))
print(" ".join(out))
' "$NM_FILE" "${DYNAMIC_THREAD_POOL_SIZE:-25}")

OPENOCD=(timeout -k 5 40 "$HOME/openocd/src/openocd" -s "$HOME/openocd/tcl" -f interface/cmsis-dap.cfg)
[ -n "${OPENOCD_ADAPTER_SERIAL:-}" ] && OPENOCD+=(-c "adapter serial $OPENOCD_ADAPTER_SERIAL")
OPENOCD+=(-f target/rp2350.cfg -c "adapter speed 5000")

TCL=$(mktemp --suffix .tcl)
trap 'rm -f "$TCL"' EXIT
cat >"$TCL" <<'EOF'
proc rd {a} {
    if {[catch {set v [lindex [read_memory $a 32 1] 0]}]} {
        set out [string trim [mdw $a]]
        set v "0x[lindex [split $out " "] 1]"
    }
    return [format 0x%08x $v]
}
proc dump {label a n} {
    set l {}
    for {set i 0} {$i < $n} {incr i} { lappend l [rd [expr {$a + 4 * $i}]] }
    echo "DIAG $label @ [format 0x%08x $a]: $l"
}
init
catch {targets rp2350.cm0}
echo "DIAG target [target current]"
if {[catch {halt 2000} err]} { echo "DIAG halt failed: $err" }
foreach r {pc lr sp msp psp msp_s psp_s msplim_s psplim_s msp_ns psp_ns msplim_ns psplim_ns xPSR control primask faultmask basepri} {
    if {![catch {set v [reg $r]}]} { echo "DIAG reg $v" }
}
set reason [rd $REASON]
echo "DIAG g_diagFatalReason = $reason"
set esf [rd $ESF]
echo "DIAG g_diagFatalEsf = $esf"
if {$esf != 0} { dump "esf r0 r1 r2 r3 r12 lr pc xpsr" $esf 8 }
echo "DIAG CFSR = [rd 0xE000ED28]  HFSR = [rd 0xE000ED2C]  MMFAR = [rd 0xE000ED34]  BFAR = [rd 0xE000ED38]  SFSR = [rd 0xE000EDE4]  SFAR = [rd 0xE000EDE8]"
set cur [rd [expr {$KERNEL + 8}]]
echo "DIAG _kernel.cpus\[0\].current = $cur  nested = [rd $KERNEL]"
if {$cur != 0} {
    set start [rd [expr {$cur + 0x90}]]
    set size [rd [expr {$cur + 0x94}]]
    echo "DIAG current stack_info start = $start size = $size delta = [rd [expr {$cur + 0x98}]] end = [format 0x%08x [expr {$start + $size}]]"
    dump "current k_thread" $cur 44
}
if {![catch {set p [reg psp]}]} {
    set psp [lindex $p end]
    echo "DIAG psp words follow (look for return addresses)"
    dump "stack at psp" $psp 64
}
echo "DIAG fault reboot count word (watchdog scratch0) = [rd 0x400D800C]"
foreach region $STACKS {
    lassign $region name addr bytes
    set words [expr {$bytes / 4}]
    if {[catch {set vals [read_memory $addr 32 $words]}]} { echo "DIAG stack $name read failed"; continue }
    set unused 0
    foreach v $vals { if {$v != 0xaaaaaaaa} { break }; incr unused }
    set used [expr {$bytes - 4 * $unused}]
    echo "DIAG stack $name size $bytes used $used free [expr {4 * $unused}]"
}
if {$reason == 0xffffffff} {
    echo "DIAG no fault recorded yet, resuming"
    catch {resume}
}
shutdown
EOF

for wait_s in $(echo "$FIRST_WAIT_S" 30 45 | cut -d' ' -f1-"$ATTEMPTS"); do
    echo "DIAG waiting ${wait_s} s before readout"
    sleep "$wait_s"
    "${OPENOCD[@]}" -c "set KERNEL $KERNEL; set REASON $REASON; set ESF $ESF; set STACKS {$STACKS}" -f "$TCL" 2>&1 | tee -a "$LOG"
    grep -q "DIAG g_diagFatalReason = 0x" "$LOG" || { echo "DIAG openocd readout failed"; continue; }
    grep -q "DIAG g_diagFatalReason = 0xffffffff" <(tail -n 200 "$LOG" | grep "g_diagFatalReason") || break
done

echo "=== DIAG decode ==="
last_reason=$(grep -o "g_diagFatalReason = 0x[0-9a-f]*" "$LOG" | tail -1 | awk '{print $3}')
case "$last_reason" in
    0xffffffff) echo "No fault reached FatalHandler or k_sys_fatal_error_handler." ;;
    0xf*) echo "F' FATAL event id $((last_reason & 0x0fffffff)) (look it up in the dictionary)" ;;
    0x00000000) echo "K_ERR_CPU_EXCEPTION (CFSR bit 20 STKOF = stack guard / PSPLIM)" ;;
    0x00000001) echo "K_ERR_SPURIOUS_IRQ" ;;
    0x00000002) echo "K_ERR_STACK_CHK_FAIL (stack overflow)" ;;
    0x00000003) echo "K_ERR_KERNEL_OOPS" ;;
    0x00000004) echo "K_ERR_KERNEL_PANIC (k_panic, or a failed FW_ASSERT via abort)" ;;
    *) echo "reason $last_reason" ;;
esac
echo "=== DIAG stack high-water (used of size, sorted by free bytes) ==="
grep "^DIAG stack .* free" "$LOG" | awk '!seen[$3]++' | sort -t' ' -k9 -n | awk '{ printf "%-22s %6d used of %6d, %6d free\n", $3, $7, $5, $9 }'
echo "=== DIAG code addresses seen, symbolized ==="
grep "^DIAG" "$LOG" | grep -oE "0x1[0-9a-f]{7}" | sort -u | python3 -I -c '
import bisect, sys
syms = []
for line in open(sys.argv[1]):
    f = line.split(None, 3)
    if len(f) == 4 and f[2] in "TtWw":
        syms.append((int(f[0], 16), f[3].strip()))
    elif len(f) >= 3 and f[1] in "TtWw":
        syms.append((int(f[0], 16), line.split(None, 2)[2].strip()))
syms.sort()
keys = [a for a, _ in syms]
for tok in sys.stdin.read().split():
    a = int(tok, 16)
    i = bisect.bisect_right(keys, a) - 1
    print(f"{tok} = {syms[i][1]}+0x{a - syms[i][0]:x}" if i >= 0 else f"{tok} = ?")
' "$NM_FILE"
exit 0
