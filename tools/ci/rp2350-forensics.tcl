# RP2350 / Cortex-M33 SWD forensics probe invoked by tools/ci/board-forensics.sh.
# Halts core 0 five times 1 s apart, samples fault/watchdog/timer registers, and
# resumes all targets so the board continues running. The last line is a VERDICT.

set REG_CFSR            0xE000ED28
set REG_HFSR            0xE000ED2C
set REG_MMFAR           0xE000ED34
set REG_BFAR            0xE000ED38
set REG_SFSR            0xE000EDE4
set REG_WDREASON        0x400D8008
set REG_WATCHDOG_SCRATCH0 0x400D800C
set REG_TIMERAWL        0x400B0028
set REG_DBGPAUSE        0x400B002C
set THUMB_WFI           0xbf30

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
        if {![catch {set op [lindex [read_memory [expr {$pc - 2}] 16 1] 0]}] && $op == $THUMB_WFI} { incr wfi }
    }
    lappend ticks [rd $REG_TIMERAWL]
    echo "SAMPLE $i [target current] [join $regs {; }]"
    echo "SAMPLE $i CFSR=[rd $REG_CFSR] HFSR=[rd $REG_HFSR] MMFAR=[rd $REG_MMFAR] BFAR=[rd $REG_BFAR] SFSR=[rd $REG_SFSR] WDREASON=[rd $REG_WDREASON] SCRATCH0=[rd $REG_WATCHDOG_SCRATCH0] TIMERAWL=[lindex $ticks end] DBGPAUSE=[rd $REG_DBGPAUSE]"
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
if {$npc < 2} {
    lappend invalid "only $npc valid PC sample(s) collected, so the core could not be verified across gaps"
} elseif {$moved < $npc - 1} {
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
