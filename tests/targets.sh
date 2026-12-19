#!/bin/sh
# Cross-compilation smoke test: every example must compile for every supported target.
HK=${HK:-build/hakuba}
fail=0
for t in x86_64-linux aarch64-linux riscv64-linux x86_64-windows x86_64-macos aarch64-macos; do
  for f in examples/hello.hkb examples/sort.hkb examples/matrix.hkb examples/life.hkb; do
    if ! "$HK" build "$f" -t "$t" -o /dev/null 2> /tmp/hk-target.err; then
      printf 'FAIL %s for %s: %s\n' "$f" "$t" "$(head -c 200 /tmp/hk-target.err)"
      fail=$((fail+1))
    fi
  done
  printf 'ok   %s\n' "$t"
done
[ "$fail" = 0 ]
