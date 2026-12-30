#!/bin/bash
# Nightly NDJSON export at 04:00 (Alf 2026-12-29), then the full-file gate on each exported catalogue.
cd /home/alf/PSMA/TAS
while true; do
  t=$(date -d 'tomorrow 04:00' +%s); [ $(date +%H) -lt 4 ] && t=$(date -d 'today 04:00' +%s); sleep $((t - $(date +%s)))
  bash staging/pg/export_now.sh
  for c in $(cat staging/pg/db_catalogues.txt); do
    echo "$(date '+%F %T') full gate $c: $(bash staging/vendor_pull/heavy_run.sh python3 scripts/changed_records_gate.py --files $c.ndjson 2>&1 | tail -1)" >> staging/pg/export.log
  done
  sleep 60
done
