#!/bin/sh
case $1 in
  deconfig) ip addr flush dev "$interface"; ip link set "$interface" up ;;
  bound|renew)
    ip addr show dev "$interface" | grep -q "inet $ip/" || { ip addr flush dev "$interface"; ip addr add "$ip/${mask:-24}" broadcast "${broadcast:-+}" dev "$interface"; }
    n=0; for r in $router; do ip route replace default via "$r" dev "$interface" metric $n; n=$((n + 1)); break; done ;;
esac
