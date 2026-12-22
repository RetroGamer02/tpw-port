#!/bin/bash
# check_32bit.sh: does every translated source of the game still compile for a 32-bit host? A syntax-only pass over
# tpw-decomp/src with the port's overrides laid over it (the same merge the build makes), at -m32 and, to show a change
# has not moved anything on a 64-bit host, at -m64. Needs g++ with 32-bit support (Debian/Ubuntu: g++-multilib).
#
#   devtools/check_32bit.sh            both widths
#   devtools/check_32bit.sh -m32       one width
#   JOBS=4 devtools/check_32bit.sh     files compiled at once (default: the number of cores)
#   CXX=powerpc-linux-gnu-g++ devtools/check_32bit.sh -mcpu=750     big-endian PowerPC
#
# Exit status 0 only if no file fails. It checks what the compiler can: the size and offset assertions of the records, and
# every cast and constant. It does not run anything (docs/32bit.md lists what still needs a 32-bit machine).
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"
jobs="${JOBS:-$(nproc 2>/dev/null || echo 2)}"
widths=("${@:-}"); [ -z "${widths[0]}" ] && widths=(-m32 -m64)
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT

mkdir -p "$work/inc" "$work/src"
cp -r "$root/tpw-decomp/include/." "$work/inc/"
cp -r "$root/overrides/include/." "$work/inc/"
mkdir -p "$work/inc/platform"
cp "$root"/overrides/platform/*.h "$work/inc/platform/" 2>/dev/null || true
cp -r "$root/tpw-decomp/src/." "$work/src/"
# Sources are compiled from the merged tree, so a file includes the neighbours it expects ("../platform/x.h"); the two
# trees that name platform headers relative to src/ are put where they resolve.
cp -r "$root/overrides/src/." "$work/src/"
ln -s "$root/tpw-decomp/platform" "$work/platform" 2>/dev/null || true

status=0
for w in "${widths[@]}"; do
  one() {
    f="$1"; w="$2"
    ${CXX:-g++} "$w" -std=c++17 -fsyntax-only -w -fwrapv -ffp-contract=off -DTPW_PORT_FIX \
        -I"$work/inc" -I"$work/inc/platform" -I"$root/tpw-decomp/platform" -I"$(dirname "$f")" "$f" >"$f.log" 2>&1 \
      || echo "FAIL $f"
  }
  export -f one; export work root
  fails=$(find "$work/src" -name '*.cpp' | xargs -P "$jobs" -I{} bash -c 'one "$@"' _ {} "$w")
  total=$(find "$work/src" -name '*.cpp' | wc -l)
  nf=$(printf '%s' "$fails" | grep -c FAIL)
  echo "$w: $((total - nf)) of $total sources compile"
  if [ "$nf" -ne 0 ]; then
    status=1
    printf '%s\n' "$fails" | sed "s#$work/src/##" | head -20
    cat $(printf '%s\n' "$fails" | sed 's/^FAIL //; s/$/.log/') | grep -E "error" | sed "s#$work/##" | sort | uniq -c | sort -rn | head -10
  fi
done
exit $status
