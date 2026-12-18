#!/bin/sh
set -eu
export LC_ALL=C
cd "$(dirname "$0")"

if [ "$(id -u)" -eq 0 ]; then
    printf '%s\n' 'Run this demo as a regular user to reproduce the read permission error.' >&2
    exit 2
fi

demo_dir=$(mktemp -d)
trap 'rm -rf -- "$demo_dir"' 0
trap 'exit 130' INT
trap 'exit 143' TERM
data_dir="$demo_dir/data"
state_dir="$demo_dir/state"
output="$demo_dir/stdout"
errors="$demo_dir/stderr"
mkdir -p "$data_dir/sub" "$state_dir"

expect_status() {
    expected_status=$1
    shift
    actual_status=0
    "$@" >"$output" 2>"$errors" || actual_status=$?
    cat "$output"
    cat "$errors" >&2
    printf 'exit=%s\n' "$actual_status"
    if [ "$actual_status" -ne "$expected_status" ]; then
        printf 'Expected exit=%s\n' "$expected_status" >&2
        return 1
    fi
}

printf '\n%s\n' '[1/5] Build, create baseline, check for no changes'
make
printf 'abc' >"$data_dir/sub/edit.txt"
printf 'old' >"$data_dir/old.txt"
expect_status 0 ./fic init "$data_dir" "$state_dir"
grep -Fxq 'BASELINE 2 files' "$output"
cp "$state_dir/baseline.tsv" "$demo_dir/baseline.before"
expect_status 0 ./fic check "$data_dir" "$state_dir"
grep -Fxq 'SUMMARY added=0 deleted=0 modified=0' "$output"
cmp "$output" "$state_dir/report.log"

printf '\n%s\n' '[2/5] Detect one addition, one deletion and one CRC32-only modification'
python3 - "$data_dir/sub/edit.txt" <<'PY'
import os
from pathlib import Path
import sys

file = Path(sys.argv[1])
before = file.stat()
file.write_bytes(b"xyz")
os.utime(file, ns=(before.st_atime_ns, before.st_mtime_ns))
after = file.stat()
assert (before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns)
PY
mv "$data_dir/old.txt" "$demo_dir/old.txt"
printf 'new' >"$data_dir/new.txt"
expect_status 1 ./fic check "$data_dir" "$state_dir"
cat >"$demo_dir/expected" <<'REPORT'
ADDED new.txt
DELETED old.txt
MODIFIED sub/edit.txt
SUMMARY added=1 deleted=1 modified=1
REPORT
cmp "$demo_dir/expected" "$output"
cmp "$output" "$state_dir/report.log"
cmp "$demo_dir/baseline.before" "$state_dir/baseline.tsv"
printf '%s\n' 'Verified stdout matches report.log and the baseline is unchanged.'

printf '\n%s\n' '[3/5] Reject bad arguments and preserve state on a read error'
cp "$state_dir/report.log" "$demo_dir/report.before"
expect_status 2 ./fic check "$data_dir"
grep -q '^Usage:' "$errors"
chmod 000 "$data_dir/sub/edit.txt"
expect_status 2 ./fic check "$data_dir" "$state_dir"
chmod 600 "$data_dir/sub/edit.txt"
grep -q 'sub/edit.txt: Permission denied' "$errors"
test ! -s "$output"
cmp "$demo_dir/baseline.before" "$state_dir/baseline.tsv"
cmp "$demo_dir/report.before" "$state_dir/report.log"
printf '%s\n' 'Verified both saved files were preserved.'

printf '\n%s\n' '[4/5] Run two checks against the same state directory'
python3 test_fic.py ./fic FicTests.test_05_competing_fic_process
printf '%s\n' 'Verified the second check returned busy (2); the first finished and a retry passed.'

printf '\n%s\n' '[5/5] Interrupt a running check with SIGINT'
python3 test_fic.py ./fic FicTests.test_04_sigint_cancels_and_reaps
printf '%s\n' 'Verified CANCELLED (130), child reaped, saved files preserved, retry passed.'
printf '\n%s\n' 'All demo checks passed.'
