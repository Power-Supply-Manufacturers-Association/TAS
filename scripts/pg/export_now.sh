#!/bin/bash
# Export every database-owned catalogue now (or the ones named): bash staging/pg/export_now.sh [catalogue...]
# Alf 2026-12-29: exports run nightly at 04:00 (nightly_export.sh) or when Alf asks.
cd /home/alf/PSMA/TAS; L=${*:-$(cat staging/pg/db_catalogues.txt)}
for c in $L; do echo "$(date '+%F %T') $(nice -n 5 python3 staging/pg/export_live.py $c 2>&1 | tail -1)" | tee -a staging/pg/export.log; done
