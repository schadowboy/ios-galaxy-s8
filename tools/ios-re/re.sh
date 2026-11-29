#!/bin/bash
# re.sh: query CLI wrapper (run inside WSL).  `re.sh --help` lists commands.
exec python3 -I "$(dirname "$(readlink -f "$0")")/re.py" "$@"
