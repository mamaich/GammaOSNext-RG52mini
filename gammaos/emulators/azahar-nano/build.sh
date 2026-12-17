#!/bin/bash
# Builds all of azahar-nano from this repository alone: the core (build-core.sh) and the
# frontend (build-frontend.sh), into prebuilt/. See the two scripts for their options.
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
"$REPO/build-core.sh"
"$REPO/build-frontend.sh"
