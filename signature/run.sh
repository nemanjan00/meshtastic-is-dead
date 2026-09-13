#!/bin/sh
# Run the pipeline over one capture:  ./run.sh [CAP-substring]
set -e
[ -n "$1" ] && export CAP="$1"
# 11_cfo_robust MUST run before 05/07 -- they need the robust CFO
for s in 01_survey 04_sync 11_cfo_robust 05_response 07_bits 10_traj 14_features; do
    echo "=== $s ==="
    python "$s.py"
done
