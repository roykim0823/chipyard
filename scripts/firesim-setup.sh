#!/usr/bin/env bash

# Sets up FireSim for use as a library within Chipyard

set -e
set -o pipefail

CYDIR=$(git rev-parse --show-toplevel)

cd "$CYDIR"

# Reenable the FireSim submodule
git config --unset submodule.sims/firesim.update || true
pushd sims/firesim

# Finish submodules that an earlier, failed run cloned but did not check out. `git submodule
# update` does nothing for those whose HEAD already is the recorded commit, so their files
# would stay missing without an error. They have no index yet, i.e. no local changes to lose.
git submodule foreach --recursive --quiet '
    if [ ! -e "$(git rev-parse --git-path index)" ]; then
        echo "Checking out FireSim submodule $displaypath, which an earlier run left incomplete"
        git cat-file -e "$sha1^{commit}" 2>/dev/null || git fetch -q origin "$sha1"
        git reset -q --hard "$sha1"
    fi'

./build-setup.sh "$@" --library
popd
