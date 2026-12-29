#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run the same Linux exchange as BOOT, with this candidate package.
set -euo pipefail
export LC_ALL=C
out=$(mktemp -d)
trap 'if ! mountpoint -q "$out/media/mnt"; then rm -rf -- "$out"; fi' EXIT
id=$1
module=$2
test -f "$module" && test ! -L "$module"
mkdir "$out/$id"
cp "$module" "$out/$id/"
sha256sum "$module"
common=$PWD/exchange-headers/include
cd exchange-boot
exchange=$PWD
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$common" tests/released_media.c -o "$out/create" -ldl
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$common" -fno-tree-loop-distribute-patterns \
    tests/common_v2_media_test.c src/core/common_v2_{elf,module,memory}.c -o "$out/check"
bash tests/native/prepare.sh "$out" "$id"
failed=0
for origin in provider native; do
    if ! bash tests/native/linux.sh "$out" "$id" "$origin"; then
        failed=1
        # Only inspect disposable CI metadata. Never hide the exchange error.
        python3 "$exchange/../tests/inspect-checkpoint.py" "$out/media/$origin.img" || true
    fi
    rmdir "$out/media/mnt"
done
exit "$failed"
