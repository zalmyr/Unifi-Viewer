#!/bin/bash
# Is there a Viewport firmware newer than the one the viewer was last checked against (CHECKED), and does it talk to Protect differently?
# usage: check.sh WORKDIR [OLD NEW]      report: WORKDIR/report.txt      exit: 0 nothing new, 10 new and compared, 1 failed
# needs: python3, java, mvn, debugfs, curl, about 9 GB in WORKDIR
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; W=$(cd "$1" && pwd); OLD=${2:-$(cat "$H/CHECKED")}; NEW=${3:-}
curl -fsS --retry 3 -o "$W/list.json" 'https://fw-update.ubnt.com/api/firmware?filter=eq~~product~~unifi-protect-box&filter=eq~~channel~~release&sort=-created&limit=30'
field() { python3 -I - "$W/list.json" "$1" "$2" <<'P'
import json, sys
fw = json.load(open(sys.argv[1]))["_embedded"]["firmware"]; v, k = sys.argv[2:]
if v == "newest": print(max((f["version"].lstrip("v").split("+")[0] for f in fw), key=lambda x: [int(n) for n in x.split(".")])); sys.exit()
f = next((f for f in fw if f["version"].lstrip("v").split("+")[0] == v), None) or sys.exit(f"firmware {v} is not on Ubiquiti's list")
print(f["_links"]["data"]["href"] if k == "url" else f["sha256_checksum"])
P
}
[ -n "$NEW" ] || NEW=$(field newest -)
if [ "$NEW" = "$OLD" ]; then echo "Nothing new: $OLD is the newest Viewport firmware."; exit 0; fi
echo "Comparing Viewport firmware $OLD with $NEW"
if [ ! -d "$W/jadx" ]; then
  mkdir -p "$W/mvn"; cat > "$W/mvn/pom.xml" <<'P'
<project xmlns="http://maven.apache.org/POM/4.0.0"><modelVersion>4.0.0</modelVersion><groupId>x</groupId><artifactId>x</artifactId><version>1</version>
<repositories><repository><id>google</id><url>https://maven.google.com</url></repository></repositories>
<dependencies><dependency><groupId>io.github.skylot</groupId><artifactId>jadx-cli</artifactId><version>1.5.1</version></dependency></dependencies></project>
P
  mvn -q -f "$W/mvn/pom.xml" dependency:copy-dependencies -DoutputDirectory="$W/jadx.part"; mv "$W/jadx.part" "$W/jadx"
fi
app() {                                                                 # one firmware: download, verify, unpack, decompile
  local d="$W/$1"; [ -d "$d/src" ] && return; mkdir -p "$d"
  curl -fsS --retry 3 -o "$d/f.zip" "$(field "$1" url)"
  echo "$(field "$1" sha)  $d/f.zip" | sha256sum -c --quiet
  python3 -I "$H/payload.py" "$d/f.zip" "$d" system > "$d/parts.txt"; rm "$d/f.zip"
  debugfs -R "dump /system/app/Protect/Protect.apk $d/Protect.apk" "$d/system.img" 2>/dev/null; [ -s "$d/Protect.apk" ] || { echo "Protect.apk is not where it was in $1"; return 1; }
  rm "$d/system.img"
  java -Xmx3g -cp "$W/jadx/*" jadx.cli.JadxCLI -q -j 2 --no-debug-info -r -d "$d/src.part" "$d/Protect.apk" > "$d/jadx.log" 2>&1 || true   # it reports an error for every method it can't read
  mv "$d/src.part" "$d/src"
}
app "$OLD" & o=$!; app "$NEW" & n=$!; wait $o; wait $n
{ echo "Viewport firmware $OLD -> $NEW"; echo; python3 -I "$H/compare.py" "$W/$OLD/src/sources" "$W/$NEW/src/sources"; } > "$W/report.txt"
grep -E "^## .*(same|CHANGED|LOOK)|^RESULT" "$W/report.txt"; echo "Details: $W/report.txt"
exit 10
