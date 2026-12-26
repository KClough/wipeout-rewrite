#!/bin/sh
# WipEout for BananaOS on the RG DS Plus: everything is in wipeout-rgds/ (launch.sh)
exec sh "$(cd "$(dirname "$0")" && pwd)/wipeout-rgds/launch.sh" "$@"
