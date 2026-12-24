#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 The PureDarwin Project
# test.sh [CASE...]: builds the add-on for this Mac and tries it over a model, all cases by default. Needs rustc and c++; writes only to a temporary folder.
set -e
here=$(cd "$(dirname "$0")" && pwd)
agx=$here/../../src/Kernel/Extensions/PDAppleAGX
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
# the builds do not depend on each other; the last step waits for all of them
(rustc --edition 2021 --crate-name agxstart --crate-type staticlib -C panic=abort -C opt-level=2 -C debug-assertions=on \
    -o "$out/libagxstart.a" "$here/lib.rs") & builds=$!
# PDDRMasahi's own kernel headers are all one file here
drm=$here/../../src/Kernel/Extensions/PDDRMasahi
for h in $(sed -n 's/^#include <\(.*\)>.*/\1/p' "$drm/pd_asahi_drv.c") pd_fbsd_os.h; do
    mkdir -p "$out/inc/$(dirname "$h")"
    echo "#include \"$drm/tests/linux.h\"" > "$out/inc/$h"
done
for h in asahi_drm.h pd_asahi_drm.h; do echo "#include \"$drm/include/uapi/drm/$h\"" >> "$out/inc/drm/$h"; done
: > "$out/inc/drm.h"
for f in "$drm/pd_asahi_drv.c" "$drm/tests/fake.c"; do
    cc -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -fsanitize=address,undefined \
        -include "$drm/tests/linux.h" -I"$out/inc" -c -o "$out/$(basename "$f" .c).o" "$f" & builds="$builds $!"
done
for f in "$here/test_start.cpp" "$agx/PDAGXAddOn.cpp" "$agx/PDAGXSpace.cpp" "$agx/PDAGXClient.cpp"; do
    c++ -std=c++14 -O2 -g -Wall -fsanitize=address,undefined -I"$agx" -I"$here/uapi" -c -o "$out/$(basename "$f" .cpp).o" "$f" & builds="$builds $!"
done
for one in $builds; do wait "$one"; done
c++ -fsanitize=address,undefined -o "$out/test" "$out"/*.o "$out/libagxstart.a"
cases="${*:-good mute stuck refused unread unfinished wrong silent fault job-fault job-hang client client-fault client-dead draw draw-memory draw-fault draw-order1 draw-order2 draw-order3 mesa mesa-memory mesa-lost dead 0 2 40 71 72 90 200 500 900 1100 3000}"
for how in $cases; do (s=$(date +%s); "$out/test" $how > "$out/$how.txt" 2>&1; echo $? > "$out/$how.end"; echo "  $(($(date +%s) - s)) s" >> "$out/$how.txt") & done
wait
bad=0
for how in $cases; do cat "$out/$how.txt"; [ "$(cat "$out/$how.end")" = 0 ] || { echo "$how: FAILED"; bad=1; }; done
[ $bad = 0 ] && echo "all add-on tests passed: $(echo $cases | wc -w | tr -d " ")"
