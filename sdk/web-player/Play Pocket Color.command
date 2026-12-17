#!/bin/sh
set -eu
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
node_bin=__GEOSATCHEL_NODE__
exec "$node_bin" "$here/install-macos.mjs" launch
