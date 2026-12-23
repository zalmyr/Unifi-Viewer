#!/bin/sh
# usage: api.sh PORT PIN path [json | @file]
curl -s -m 60 -XPOST -H "X-Pin: $2" ${4:+--data-binary "$4"} "http://127.0.0.1:$1$3"; echo
