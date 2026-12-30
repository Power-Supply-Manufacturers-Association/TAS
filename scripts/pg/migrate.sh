#!/bin/bash
# Move one catalogue's live store from data/<c>.ndjson to PostgreSQL psma.tas (Alf 2026-12-29: "move everything else too").
# Usage: bash staging/pg/migrate.sh <catalogue>
#  1. stop that catalogue's loader lane (its lock is released by killing the lane and its sleeping child)
#  2. load the file into tas.part_<c> (shared file lock; refuses repeated (maker, part number) keys)
#  3. under the EXCLUSIVE file lock: prove the database export equals the file byte for byte, record the export baseline,
#     add <c> to db_catalogues.txt  -> from here apply_fixes.py / ingest.py write the database
#  4. the caller restarts the lane (a tracked background command)
cd /home/alf/PSMA/TAS; C=$1; V=staging/vendor_pull; P=staging/pg; LOG=$P/migrate.log
/usr/bin/grep -qxF "$C" $P/db_catalogues.txt && { echo "$C already database-owned"; exit 0; }
NEED=25; [ "$C" = resistors ] && NEED=30   # MKF 2026-12-29: keep >=10 GB free after the load (resistors ~13 GB in PG + WAL)
[ $(df --output=avail -BG / | tail -1 | tr -dc 0-9) -ge $NEED ] || { echo "$(date +%T) $C: under $NEED GB free, not migrating" | tee -a $LOG; exit 1; }
for p in $(pgrep -f "w27_lanes.sh $C\$"); do kill $p; done; sleep 1
for p in $(fuser $V/.lane_$C.lock 2>/dev/null); do [ "$(cat /proc/$p/comm)" = sleep ] && kill $p; done
while pgrep -f "apply_fixes.py $C.ndjson [^ ]*$" >/dev/null; do sleep 20; done   # let a running real apply finish
touch $P/.migrating_$C   # apply_fixes.py waits while this exists (no shared-lock starvation of the byte proof)
trap "rm -f $P/.migrating_$C" EXIT
echo "$(date +%T) $C: load $(nice -n 5 python3 $P/tas_store_load.py $C 2>&1 | tail -1)" | tee -a $LOG
python3 - "$C" <<'EOF' 2>&1 | tee -a $LOG
import fcntl, hashlib, subprocess, sys
import psycopg2
c = sys.argv[1]; T = '/home/alf/PSMA/TAS'; live = f'{T}/data/{c}.ndjson'
con = psycopg2.connect(dbname='psma'); cur = con.cursor()
with open(live + '.lock', 'w') as lk:
    fcntl.flock(lk, fcntl.LOCK_EX)
    g = hashlib.sha256()
    with open(live, 'rb') as f:
        for ch in iter(lambda: f.read(1 << 24), b''): g.update(ch)
    rd = con.cursor(name='e'); rd.itersize = 20000
    rd.execute('SELECT raw FROM tas.part WHERE catalogue=%s ORDER BY export_order', (c,)); h = hashlib.sha256(); n = 0
    for (raw,) in rd: h.update(raw.encode() + b'\n'); n += 1
    rd.close()
    if h.hexdigest() != g.hexdigest():
        print(f'{c}: NOT MIGRATED - database export differs from the file (written during the load?); rerun'); sys.exit(1)
    cur.execute('INSERT INTO tas.export_state (catalogue, file_sha256, rows) VALUES (%s,%s,%s) ON CONFLICT (catalogue) DO UPDATE '
                'SET file_sha256=EXCLUDED.file_sha256, rows=EXCLUDED.rows, exported_at=now()', (c, g.hexdigest(), n)); con.commit()
    with open(f'{T}/staging/pg/db_catalogues.txt', 'a') as d: d.write(c + '\n')
    print(f'{c}: MIGRATED - {n} rows, export byte-identical (sha {g.hexdigest()[:12]}); writes now go to the database')
EOF
echo "$(date +%T) $C: lane stopped; restart it with: bash $V/w27_lanes.sh $C" | tee -a $LOG
