#!/bin/sh
# As install.sh, but it asks about the SBC only if it doesn't know yet.
exec sh "$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/install.sh" --update
