#!/bin/sh
# prints a saved setting from a stick image: tests/pin.sh IMG [key]
MTOOLS_SKIP_CHECK=1 mtype -i "$1" ::/UVIEW/state/state.json | python3 -c "import json,sys; print(json.load(sys.stdin)['${2:-pin}'])"
