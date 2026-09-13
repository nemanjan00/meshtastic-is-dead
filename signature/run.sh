#!/bin/sh
# Run the pipeline over one capture:  ./run.sh [CAP-substring]
set -e
[ -n "$1" ] && export CAP="$1"
for s in 01_survey 04_sync 05_response 07_bits 11_cfo_robust; do
    echo "=== $s ==="
    python "$s.py"
done
