#!/usr/bin/env bash
# Run from the course toolchain environment. Build only in a sibling copy.
set -euo pipefail
cd "$(dirname "$0")"
base=$(pwd -P)
out=$(mktemp -d "$base/../lab6-logs.XXXXXXXX")
echo "Output: $out"
export TMPDIR="$out/tmp" LC_ALL=C PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$out/work"
if make --help | grep 'jobserver-style' >/dev/null; then
    export MAKEFLAGS="--jobserver-style=pipe"
fi
tar --exclude=.git --exclude=./obj --exclude=./bin -cf - . | tar -C "$out/work" -xf -
cd "$out/work"
for policy in stride rr; do
    grade_dir=$(mktemp -d "$TMPDIR/grade.XXXXXXXX")
    timeout 120 make grade SCHED="$policy" GRADE_TMP="$grade_dir" 2>&1 | tee "$out/$policy-grade.log"
    grep -q 'Total Score: 60/60' "$out/$policy-grade.log"
done
make -j8 > "$out/build.log" 2>&1
check_boot() {
    grep -q 'init check memory pass.' "$1"
    grep -q 'initproc exit.' "$1"
    if grep -E 'assertion failed|user panic|unhandled exception' "$1"; then
        return 1
    fi
}
for policy in stride rr fifo sjf srtf prio cfs; do
    log="$out/$policy-qemu.log"
    timeout 25 make qemu SCHED="$policy" > "$log" 2>&1
    check_boot "$log"
    grep -E 'sched class:|sched result:' "$log"
    test "$(grep -c '^main: pid ' "$log")" = 5
done
timeout 25 make qemu BENCH=1 > "$out/bench-qemu.log" 2>&1
check_boot "$out/bench-qemu.log"
grep -F '[bench] PASS' "$out/bench-qemu.log"
for prog in matrix spin waitkill yield forktree hello exit pgdir forktest badarg testbss; do
    log="$out/$prog.log"
    make build-"$prog" > "$log" 2>&1
    timeout 30 qemu-system-riscv64 -machine virt -nographic -bios default \
        -device loader,file=bin/ucore.img,addr=0x80200000 >>"$log" 2>&1
    check_boot "$log"
    case "$prog" in
        spin) grep -q 'spin may pass' "$log" ;;
        waitkill) grep -q 'kill child1 ok' "$log" ;;
        forktree) test "$(grep -c "I am '" "$log")" = 31 ;;
        testbss) grep -q 'testbss may pass' "$log" && grep -q 'trapframe at' "$log" || exit 1 ;;
        *) grep -q "$prog pass" "$log" ;;
    esac
    echo "$prog OK"
done
echo "All checks passed. Logs in $out"
