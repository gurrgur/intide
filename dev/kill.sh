#!/bin/sh
# kill processes whose argv contains "$1" exactly as one argument sequence (not this script)
for p in $(pgrep -x python3) $(pgrep -x python); do
    [ "$p" = "$$" ] && continue
    if tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null | grep -q -- "-m $1"; then kill $p; fi
done
