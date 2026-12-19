#!/bin/sh
# Test runner.
#   tests/cases/*.hkb and examples/*.hkb  must compile and run; header comments describe the result:
#       // exit: N        expected exit status (default 0)
#       // no-interp      skip the interpreter run (too slow there)
#       // args: A B C    command line arguments for the program
#       // link: FILE     pass --link FILE (relative to the test) to the compiler
#       // out: TEXT      one expected line of standard output (repeatable, in order)
#   tests/bad/*.hkb    must fail to compile; the line "// error: TEXT" must appear
#                      in the compiler's message.
# HK_PRESET=O0|FAST|FULL selects the optimisation pipeline (default FULL).
# Each case runs natively and, with HK_INTERP=1, also under the reference interpreter
# (compared by exit status only: the interpreter cannot show program output).
HK=${HK:-build/hakuba}
pass=0; fail=0
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

report() { fail=$((fail+1)); printf 'FAIL %s: %s\n' "$1" "$2"; }

for f in tests/cases/*.hkb tests/interop/*.hkb examples/*.hkb; do
  [ -e "$f" ] || continue
  name=$(basename "$f" .hkb)
  want=$(sed -n 's,^// exit: *\([0-9]*\).*,\1,p' "$f" | head -1)
  [ -n "$want" ] || want=0
  sed -n 's,^// out: \?,,p' "$f" > "$tmp/want.out"
  modes="native"
  # long-running programs mark themselves "// no-interp": the interpreter runs out of fuel
  if [ -n "$HK_INTERP" ] && ! grep -q '^// no-interp' "$f"; then modes="native interp"; fi
  for mode in $modes; do
    flag=""; [ "$mode" = interp ] && flag="--interp"
    links=""
    for l in $(sed -n 's,^// link: *,,p' "$f"); do links="$links --link $(dirname "$f")/$l"; done
    [ -n "$links" ] && [ "$mode" = interp ] && continue   # C code cannot run in the interpreter
    # C inputs need the rcc front end; skip politely when it has not been built
    if echo "$links" | grep -q '\.c' && [ ! -x third_party/rcc/build/rcc ] && [ -z "$HAKUBA_RCC" ]; then
      printf 'skip %s: rcc is not built (make rcc)\n' "$name"; continue
    fi
    args=$(sed -n 's,^// args: *,,p' "$f" | head -1)
    [ -n "$args" ] && args="-- $args"
    "$HK" run "$f" $flag ${HK_PRESET:+-P $HK_PRESET} $links $args > "$tmp/got.out" 2> "$tmp/got.err"
    got=$?
    if [ "$got" != "$want" ]; then report "$name ($mode)" "exit $got, wanted $want: $(head -c 300 "$tmp/got.err")"; continue; fi
    # the interpreter cannot show program output; only its exit status is compared
    if [ "$mode" = native ] && [ -s "$tmp/want.out" ] && ! cmp -s "$tmp/want.out" "$tmp/got.out"; then
      report "$name ($mode)" "output differs"; diff "$tmp/want.out" "$tmp/got.out" | head -5; continue
    fi
    pass=$((pass+1))
  done
done

for f in tests/bad/*.hkb; do
  [ -e "$f" ] || continue
  name=$(basename "$f" .hkb)
  want=$(sed -n 's,^// error: *,,p' "$f" | head -1)
  if "$HK" check "$f" > "$tmp/got.out" 2> "$tmp/got.err"; then report "$name" "compiled, but an error was expected"; continue; fi
  if ! grep -qF -- "$want" "$tmp/got.err"; then report "$name" "wrong message: $(head -c 200 "$tmp/got.err")"; continue; fi
  pass=$((pass+1))
done

printf '%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" = 0 ]
