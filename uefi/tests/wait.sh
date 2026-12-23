#!/bin/sh
# usage: wait.sh PORT [python expression on status s]   waits up to 50 s
for i in $(seq 50); do curl -s -m 2 http://127.0.0.1:$1/api/status | python3 -c "import json,sys; s=json.load(sys.stdin); sys.exit(not (${2:-True})); " 2>/dev/null && { curl -s http://127.0.0.1:$1/api/status | python3 -c "import json,sys; s=json.load(sys.stdin); print({k:s[k] for k in ('version','uptime','adopted','connected','settings_from','internal')},[(t['name'],t['status']) for t in s['streams']])"; exit 0; }; sleep 1; done; echo TIMEOUT; exit 1
