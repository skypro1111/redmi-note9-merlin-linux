#!/bin/sh
# mobile-data.sh up|down|status|test  (see mobile_data.py for APN/SLOT/IA/METRIC/ROUTE/MODE)
exec python3 "$(dirname "$(readlink -f "$0")")/mobile_data.py" "$@"
