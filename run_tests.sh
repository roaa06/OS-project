#!/bin/bash
set -u

# ========================================================
# OS Scheduler Phase 2 & Bonus Test Runner
# ========================================================

GREEN='\033[0;32m'
RED='\033[0;31m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

PASS=0
FAIL=0

record_pass() {
    echo -e "${GREEN}[PASS] $1${NC}"
    PASS=$((PASS + 1))
}

record_fail() {
    echo -e "${RED}[FAIL] $1${NC}"
    FAIL=$((FAIL + 1))
}

cleanup_env() {
    killall -9 clk.out scheduler.out process.out process_generator.out 2>/dev/null || true
    ipcrm -M 300 2>/dev/null || true
    ipcrm -Q 400 2>/dev/null || true
    rm -f scheduler.log scheduler.perf memory.log bonus.log bonus.perf memory_stats.csv
    sleep 0.15
}

setup_inputs() {
    local test_dir="$1"
    cp "${test_dir}/processes.txt" ./processes.txt
    if [ -f "${test_dir}/resources.txt" ]; then
        cp "${test_dir}/resources.txt" ./resources.txt
    else
        : > ./resources.txt
    fi
}

echo -e "${BLUE}=== Building project binaries (stub-free) ===${NC}"
make build > /dev/null 2>&1
if [ $? -ne 0 ]; then
    echo -e "${RED}[ERROR] Build failed! Run 'make build' to inspect compiler errors.${NC}"
    exit 1
fi

run_memory_test() {
    local name="$1"
    local dir="$2"
    local q="$3"
    local cs="$4"
    local policy="$5"
    local exp_mem="$6"

    echo -e "${YELLOW}--- ${name} ---${NC}"
    cleanup_env
    setup_inputs "$dir"

    printf "2\n%s\n%s\n%s\n" "$q" "$cs" "$policy" | ./process_generator.out > /dev/null 2>/tmp/rt.err
    local ok=1
    if ! diff -u scheduler.log "${dir}/expected_scheduler.log"; then ok=0; fi
    if ! diff -u scheduler.perf "${dir}/expected_scheduler.perf"; then ok=0; fi
    if ! diff -u memory.log "$exp_mem"; then ok=0; fi
    if [ -e bonus.log ] || [ -e bonus.perf ]; then
        echo -e "${RED}  unexpected bonus file created with bonus off${NC}"
        ok=0
    fi
    if [ -s /tmp/rt.err ]; then
        echo -e "${RED}  unexpected stderr:${NC} $(cat /tmp/rt.err)"
        ok=0
    fi
    [ $ok -eq 1 ] && record_pass "$name" || record_fail "$name"
}

run_bonus_test() {
    local name="$1"
    local dir="$2"
    local q="$3"
    local cs="$4"
    local policy="$5"
    local bonus_word="$6"
    local exp_sched="$7"
    local exp_perf="$8"
    local exp_mem="$9"
    local exp_bonus_log="${10}"
    local exp_bonus_perf="${11}"

    echo -e "${YELLOW}--- ${name} ---${NC}"
    cleanup_env
    setup_inputs "$dir"

    printf "2\n%s\n%s\n%s\n" "$q" "$cs" "$policy" | ./process_generator.out processes.txt resources.txt "$bonus_word" > /dev/null 2>/tmp/rt.err
    local ok=1
    if [ -n "$exp_sched" ]; then diff -u scheduler.log "$exp_sched" || ok=0; fi
    if [ -n "$exp_perf" ]; then diff -u scheduler.perf "$exp_perf" || ok=0; fi
    if [ -n "$exp_mem" ]; then diff -u memory.log "$exp_mem" || ok=0; fi
    if [ -n "$exp_bonus_log" ]; then diff -u bonus.log "$exp_bonus_log" || ok=0; fi
    if [ -n "$exp_bonus_perf" ]; then diff -u bonus.perf "$exp_bonus_perf" || ok=0; fi
    if [ -s /tmp/rt.err ]; then
        echo -e "${RED}  unexpected stderr:${NC} $(cat /tmp/rt.err)"
        ok=0
    fi
    [ $ok -eq 1 ] && record_pass "$name" || record_fail "$name"
}

run_unit_memory() {
    echo -e "${YELLOW}--- Standalone test_memory.out ---${NC}"
    if ./test_memory.out; then
        record_pass "Standalone test_memory.out"
    else
        record_fail "Standalone test_memory.out"
    fi
}

run_phase2_suite() {
    run_memory_test "Test 1 Buddy (PDF example)" test_cases/1_doc_buddy_example 10 1 3 test_cases/1_doc_buddy_example/expected_memory_buddy.log

    for pol in 1 2 3 4; do
        local exp="test_cases/2_everything_fits/expected_memory_contiguous.log"
        [ "$pol" -eq 3 ] && exp="test_cases/2_everything_fits/expected_memory_buddy.log"
        run_memory_test "Test 2 policy=${pol}" test_cases/2_everything_fits 3 1 "$pol" "$exp"
    done

    run_memory_test "Test 3 Worst" test_cases/3_diff_holes 2 1 1 test_cases/3_diff_holes/expected_memory_worst.log
    run_memory_test "Test 3 Next"  test_cases/3_diff_holes 2 1 2 test_cases/3_diff_holes/expected_memory_next.log
    run_memory_test "Test 3 Best"  test_cases/3_diff_holes 2 1 4 test_cases/3_diff_holes/expected_memory_best.log

    run_memory_test "Test 4 Worst" test_cases/4_equal_holes 2 1 1 test_cases/4_equal_holes/expected_memory_worst.log
    run_memory_test "Test 4 Best"  test_cases/4_equal_holes 2 1 4 test_cases/4_equal_holes/expected_memory_best.log

    run_memory_test "Test 5 Next (wrap hole)" test_cases/5_next_wrap_hole 2 1 2 test_cases/5_next_wrap_hole/expected_memory_next.log
    run_memory_test "Test 6 Next (end 1023)"  test_cases/6_next_end_1023 10 1 2 test_cases/6_next_end_1023/expected_memory_next.log

    for pol in 1 2 3 4; do
        local exp="test_cases/7_wait_skip/expected_memory_contiguous.log"
        [ "$pol" -eq 3 ] && exp="test_cases/7_wait_skip/expected_memory_buddy.log"
        run_memory_test "Test 7 policy=${pol}" test_cases/7_wait_skip 10 1 "$pol" "$exp"
    done

    for pol in 1 2 3 4; do
        run_memory_test "Test 8 policy=${pol}" test_cases/8_same_second_order 3 1 "$pol" test_cases/8_same_second_order/expected_memory_all.log
    done

    run_memory_test "Test 9 Worst" test_cases/9_cs_and_idle 3 2 1 test_cases/9_cs_and_idle/expected_memory_worst_next.log
    run_memory_test "Test 9 Next"  test_cases/9_cs_and_idle 3 2 2 test_cases/9_cs_and_idle/expected_memory_worst_next.log
    run_memory_test "Test 9 Buddy" test_cases/9_cs_and_idle 3 2 3 test_cases/9_cs_and_idle/expected_memory_buddy.log
    run_memory_test "Test 9 Best"  test_cases/9_cs_and_idle 3 2 4 test_cases/9_cs_and_idle/expected_memory_best.log

    run_memory_test "Test 10 Buddy (sizes+non-buddy)" test_cases/10_buddy_sizes_nonbuddy 2 1 3 test_cases/10_buddy_sizes_nonbuddy/expected_memory_buddy.log

    for pol in 1 2 3 4; do
        run_memory_test "Test 11 (8x256) policy=${pol}" test_cases/11_eight_256_stress 2 1 "$pol" test_cases/11_eight_256_stress/expected_memory_all.log
    done

    # Test 16: bonus off produces exact plain Phase 2 outputs and no bonus files
    run_memory_test "Test 16 (bonus off) Compaction Helps Worst" test_cases/12_compaction_helps 2 1 1 test_cases/12_compaction_helps/expected_memory_off.log
}

run_bonus_suite() {
    local d12="test_cases/12_compaction_helps"
    run_bonus_test "Test 12 Window Worst" "$d12" 2 1 1 compact      "${d12}/expected_window_worst_scheduler.log" "${d12}/expected_window_worst_scheduler.perf" "${d12}/expected_window_worst_memory.log" "${d12}/expected_window_worst_bonus.log" "${d12}/expected_window_worst_bonus.perf"
    run_bonus_test "Test 12 Window Next"  "$d12" 2 1 2 compact      "${d12}/expected_window_next_scheduler.log"  "${d12}/expected_window_next_scheduler.perf"  "${d12}/expected_window_next_memory.log"  "${d12}/expected_window_next_bonus.log"  "${d12}/expected_window_next_bonus.perf"
    run_bonus_test "Test 12 Window Best"  "$d12" 2 1 4 compact      "${d12}/expected_window_best_scheduler.log"  "${d12}/expected_window_best_scheduler.perf"  "${d12}/expected_window_best_memory.log"  "${d12}/expected_window_best_bonus.log"  "${d12}/expected_window_best_bonus.perf"
    run_bonus_test "Test 12 Full Worst"   "$d12" 2 1 1 compact_full "${d12}/expected_full_worst_scheduler.log"   "${d12}/expected_full_worst_scheduler.perf"   "${d12}/expected_full_worst_memory.log"   "${d12}/expected_full_worst_bonus.log"   "${d12}/expected_full_worst_bonus.perf"
    run_bonus_test "Test 12 Full Next"    "$d12" 2 1 2 compact_full "${d12}/expected_full_next_scheduler.log"    "${d12}/expected_full_next_scheduler.perf"    "${d12}/expected_full_next_memory.log"    "${d12}/expected_full_next_bonus.log"    "${d12}/expected_full_next_bonus.perf"
    run_bonus_test "Test 12 Full Best"    "$d12" 2 1 4 compact_full "${d12}/expected_full_best_scheduler.log"    "${d12}/expected_full_best_scheduler.perf"    "${d12}/expected_full_best_memory.log"    "${d12}/expected_full_best_bonus.log"    "${d12}/expected_full_best_bonus.perf"

    local d13="test_cases/13_compaction_too_small"
    run_bonus_test "Test 13 No Trigger Worst" "$d13" 2 1 1 compact "${d13}/expected_compact_worst_scheduler.log" "${d13}/expected_compact_worst_scheduler.perf" "${d13}/expected_compact_worst_memory.log" "${d13}/expected_compact_worst_bonus.log" "${d13}/expected_compact_worst_bonus.perf"
    run_bonus_test "Test 13 No Trigger Next"  "$d13" 2 1 2 compact "${d13}/expected_compact_next_scheduler.log"  "${d13}/expected_compact_next_scheduler.perf"  "${d13}/expected_compact_next_memory.log"  "${d13}/expected_compact_next_bonus.log"  "${d13}/expected_compact_next_bonus.perf"
    run_bonus_test "Test 13 No Trigger Best"  "$d13" 2 1 4 compact "${d13}/expected_compact_best_scheduler.log"  "${d13}/expected_compact_best_scheduler.perf"  "${d13}/expected_compact_best_memory.log"  "${d13}/expected_compact_best_bonus.log"  "${d13}/expected_compact_best_bonus.perf"

    local d14="test_cases/14_swap_triggers"
    run_bonus_test "Test 14 Swap Worst" "$d14" 2 2 1 swap "${d14}/expected_scheduler.log" "${d14}/expected_scheduler.perf" "${d14}/expected_memory_all.log" "${d14}/expected_bonus_all.log" "${d14}/expected_bonus_contiguous.perf"
    run_bonus_test "Test 14 Swap Next"  "$d14" 2 2 2 swap "${d14}/expected_scheduler.log" "${d14}/expected_scheduler.perf" "${d14}/expected_memory_all.log" "${d14}/expected_bonus_all.log" "${d14}/expected_bonus_contiguous.perf"
    run_bonus_test "Test 14 Swap Buddy" "$d14" 2 2 3 swap "${d14}/expected_scheduler.log" "${d14}/expected_scheduler.perf" "${d14}/expected_memory_all.log" "${d14}/expected_bonus_all.log" "${d14}/expected_bonus_buddy.perf"
    run_bonus_test "Test 14 Swap Best"  "$d14" 2 2 4 swap "${d14}/expected_scheduler.log" "${d14}/expected_scheduler.perf" "${d14}/expected_memory_all.log" "${d14}/expected_bonus_all.log" "${d14}/expected_bonus_contiguous.perf"

    local d15="test_cases/15_swap_antithrash"
    run_bonus_test "Test 15 Anti-thrash Worst" "$d15" 2 2 1 swap "${d15}/expected_scheduler.log" "${d15}/expected_scheduler.perf" "${d15}/expected_memory_all.log" "${d15}/expected_bonus_all.log" ""
    run_bonus_test "Test 15 Anti-thrash Next"  "$d15" 2 2 2 swap "${d15}/expected_scheduler.log" "${d15}/expected_scheduler.perf" "${d15}/expected_memory_all.log" "${d15}/expected_bonus_all.log" ""
    run_bonus_test "Test 15 Anti-thrash Buddy" "$d15" 2 2 3 swap "${d15}/expected_scheduler.log" "${d15}/expected_scheduler.perf" "${d15}/expected_memory_all.log" "${d15}/expected_bonus_all.log" ""
    run_bonus_test "Test 15 Anti-thrash Best"  "$d15" 2 2 4 swap "${d15}/expected_scheduler.log" "${d15}/expected_scheduler.perf" "${d15}/expected_memory_all.log" "${d15}/expected_bonus_all.log" ""
}

TARGET=${1:-"all"}

case "$TARGET" in
    memory)
        run_unit_memory
        ;;
    phase2)
        run_phase2_suite
        ;;
    bonus-mem)
        run_bonus_suite
        ;;
    all)
        run_unit_memory
        run_phase2_suite
        run_bonus_suite
        ;;
    *)
        echo "Usage: $0 [memory | phase2 | bonus-mem | all]"
        exit 1
        ;;
esac

cleanup_env
rm -f /tmp/rt.err

echo ""
echo -e "${BLUE}================================================${NC}"
echo -e "  Test Summary: ${GREEN}${PASS} passed${NC}, ${RED}${FAIL} failed${NC}"
echo -e "${BLUE}================================================${NC}"
[ $FAIL -eq 0 ]
