#!/bin/bash
# Run a legacy WHOLE-FILE tool (e.g. the SAS C_j / RDS(on) migrations' land_apply.py) on a database-owned catalogue.
# Usage: bash staging/pg/file_window.sh <catalogue> -- <command ...>
#  1. stop the catalogue's lane; export the database to data/<c>.ndjson (guarded export_live.py)
#  2. take <c> out of db_catalogues.txt  -> apply_fixes/ingest write the FILE again while the tool runs
#  3. run the command (it takes the file lock itself, as it always did)
#  4. reload data/<c>.ndjson into tas.part_<c>, prove the database export equals the file byte for byte,
#     record the export baseline, put <c> back in db_catalogues.txt (same proof as migrate.sh)
# If step 3 or 4 fails, <c> stays FILE-owned (safe: the file is the truth) and the script says so.
cd /home/alf/PSMA/TAS; C=$1; shift; [ "$1" = "--" ] && shift; P=staging/pg; V=staging/vendor_pull; LOG=$P/file_window.log
/usr/bin/grep -qxF "$C" $P/db_catalogues.txt || { echo "$C is not database-owned; run the command directly"; exit 2; }
for p in $(pgrep -f "w27_lanes.sh $C\$"); do kill $p; done; sleep 1
for p in $(fuser $V/.lane_$C.lock 2>/dev/null); do [ "$(cat /proc/$p/comm)" = sleep ] && kill $p; done
echo "$(date '+%F %T') $C: window open" >> $LOG
python3 $P/export_live.py $C 2>&1 | tee -a $LOG | tail -1; [ ${PIPESTATUS[0]} = 0 ] || { echo "export refused; window NOT opened"; exit 1; }
/usr/bin/grep -vxF "$C" $P/db_catalogues.txt > $P/db_catalogues.txt.new && mv $P/db_catalogues.txt.new $P/db_catalogues.txt
echo "$(date '+%F %T') $C: running: $*" >> $LOG
"$@"; rc=$?
echo "$(date '+%F %T') $C: command rc=$rc" >> $LOG
[ $rc = 0 ] || { echo "$C: command failed (rc=$rc); $C stays FILE-owned until you rerun migrate.sh $C"; exit $rc; }
bash $P/migrate.sh $C | tee -a $LOG
/usr/bin/grep -qxF "$C" $P/db_catalogues.txt && echo "$C: window closed, database-owned again" || echo "$C: reload FAILED, $C stays file-owned"
echo "restart its lane: bash $V/w27_lanes.sh $C"
