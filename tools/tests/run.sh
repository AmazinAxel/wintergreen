#!/usr/bin/env bash
#
# tools/tests/run.sh [book.wgb | book.epub | dir ...]
#
# Builds and runs every host test under ASan/UBSan. The unit tests always run;
# the book test (baked page section) runs over whatever books are given:
# .wgb files directly, .epub files after baking them with a sanitized build of
# the `books` pipeline (tools/books, proposed chapters, no prompts; so the
# review and converter are exercised too), directories searched for both.
#
# One CMake project (tools/tests/CMakeLists.txt, which pulls in tools/books)
# builds everything, each source once, into .build/tests (gitignored), kept
# between runs so a rerun only recompiles what changed. WG_TEST_BUILD=<dir>
# builds elsewhere (a fresh `mktemp -d` = a clean build). Tests, bakes (one
# process per EPUB) and book checks then run in parallel, reported in order.
#
# Needs g++, cmake and make or ninja. On this machine:
#   nix shell nixpkgs#gcc nixpkgs#cmake nixpkgs#gnumake -c tools/tests/run.sh ~/books

set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

BUILD=${WG_TEST_BUILD:-$PWD/.build/tests}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
JOBS=$(nproc)

# Longest first: they start first.
TESTS=(baked_line_test gray_page_test blit_test book_index_test font_test blank_para_test
       stretch_lut_test json_scan_test lut_test labels_test hold_wait_test decode_test
       hostile_book_test)

books=()
epubs=()
for arg in "$@"; do
  if [[ -d $arg ]]; then
    while IFS= read -r -d '' f; do books+=("$(realpath "$f")"); done < <(find "$arg" -name '*.wgb' -print0)
    while IFS= read -r -d '' f; do epubs+=("$(realpath "$f")"); done < <(find "$arg" -name '*.epub' -print0)
  elif [[ $arg == *.epub ]]; then
    epubs+=("$(realpath "$arg")")
  else
    books+=("$(realpath "$arg")")
  fi
done
# Biggest bake first (a missing file sorts last and fails its bake).
if ((${#epubs[@]})); then
  mapfile -t epubs < <(for e in "${epubs[@]}"; do
                         printf '%s\t%s\n' "$(stat -c %s "$e" 2>/dev/null || echo 0)" "$e"
                       done | sort -rn | cut -f2-)
fi

# --- build --------------------------------------------------------------------
mkdir -p "$BUILD"
if command -v flock >/dev/null; then
  exec 9>"$BUILD/.lock"
  flock 9  # one run per build dir at a time
fi
cache=$BUILD/CMakeCache.txt
# A different compiler (another nix shell) starts the build dir over.
if [[ -f $cache ]] && ! grep -qx "CMAKE_CXX_COMPILER:[A-Z]*=$(command -v g++)" "$cache"; then
  find "$BUILD" -mindepth 1 -maxdepth 1 ! -name .lock -exec rm -rf {} +
fi
if [[ ! -f $cache ]]; then
  gen=()
  command -v ninja >/dev/null && gen=(-G Ninja)
  CXX=$(command -v g++) CC=$(command -v gcc) \
    cmake -S tools/tests -B "$BUILD" "${gen[@]}" >"$WORK/configure.log" 2>&1 ||
    { cat "$WORK/configure.log"; echo FAIL; exit 1; }
fi
target=unit_tests  # = TESTS (tools/tests/CMakeLists.txt)
((${#books[@]})) && target=book_tests
((${#epubs[@]})) && target=bake_tests
# Keep going past a failed compile: a test that did not build reads as FAIL.
keep=(-k)
grep -q '^CMAKE_GENERATOR:INTERNAL=Ninja$' "$cache" && keep=(-k 0)
if ! cmake --build "$BUILD" -j "$JOBS" --target "$target" -- "${keep[@]}" >"$WORK/build.log" 2>&1; then
  grep -Ev '^\[ *[0-9]+(/[0-9]+|%)\]' "$WORK/build.log" || true
fi

# --- run ----------------------------------------------------------------------
mkdir -p "$WORK"/{out,res,books}
fail=0
spawn() {  # spawn <cmd...>: in the background, at most JOBS at once
  "$@" 2>/dev/null &  # (bash's own "Aborted" lines; results are in out/)
  while (($(jobs -rp | wc -l) >= JOBS)); do wait -n || true; done
}
check() {  # check <name> <cmd...>: res/<name> = ok or FAIL, output in out/<name>
  local name=$1; shift
  if "$@" >"$WORK/out/$name" 2>&1; then echo ok >"$WORK/res/$name"; else echo FAIL >"$WORK/res/$name"; fi
}
bake() {  # bake <i>: EPUB i into books/<i>/<slug>/, then its book test
  local dir=$WORK/books/$1 wgb
  mkdir -p "$dir"
  check "convert.$1" bash -c 'cd "$1" && exec "$2" "$3"' _ "$dir" "$BUILD/books/convert_epubs" "${epubs[$1]}"
  [[ $(cat "$WORK/res/convert.$1") == ok ]] || return 0
  wgb=$(find "$dir" -name '*.wgb' -print -quit)
  echo "$wgb" >"$WORK/out/wgb.$1"
  [[ -n $wgb ]] && check "epub.$1" "$BUILD/paginate_book_test" "$wgb"
  return 0
}

if ((${#epubs[@]})) && [[ -x $BUILD/books/convert_epubs && -x $BUILD/paginate_book_test ]]; then
  for i in "${!epubs[@]}"; do spawn bake "$i"; done
fi
for t in "${TESTS[@]}"; do
  [[ -x $BUILD/$t ]] && spawn check "$t" "$BUILD/$t"
done
if [[ -x $BUILD/paginate_book_test ]]; then
  for i in "${!books[@]}"; do spawn check "book.$i" "$BUILD/paginate_book_test" "${books[$i]}"; done
fi
wait

# --- report -------------------------------------------------------------------
result() { cat "$WORK/res/$1" 2>/dev/null || echo FAIL; }
echo "unit tests:"
for t in "${TESTS[@]}"; do
  if [[ $(result "$t") == ok ]]; then
    echo "  ok   $t"
  else
    echo "  FAIL $t"; fail=1
    [[ -s $WORK/out/$t ]] && tail -10 "$WORK/out/$t" | sed 's/^/       /'
  fi
done

page() {  # page <result name> <wgb>
  local name
  name=$(basename "$(dirname "$2")")
  if [[ $(result "$1") == ok ]]; then
    echo "  ok   paginate $name: $(tail -1 "$WORK/out/$1")"
  else
    echo "  FAIL paginate $name"; tail -10 "$WORK/out/$1" 2>/dev/null | sed 's/^/       /'; fail=1
  fi
}
if ((${#epubs[@]})); then
  echo "baking ${#epubs[@]} epub(s) with a sanitized books pipeline:"
  for i in "${!epubs[@]}"; do
    name=$(basename "${epubs[$i]}")
    if [[ $(result "convert.$i") == ok && -s $WORK/out/wgb.$i ]]; then
      echo "  ok   convert $name"
      page "epub.$i" "$(cat "$WORK/out/wgb.$i")"
    else
      echo "  FAIL convert $name"; tail -20 "$WORK/out/convert.$i" 2>/dev/null | sed 's/^/       /'; fail=1
    fi
  done
fi
if ((${#books[@]})); then
  echo "book tests:"
  for i in "${!books[@]}"; do page "book.$i" "${books[$i]}"; done
elif ((${#epubs[@]} == 0)); then
  echo "no books given: page-section test skipped"
fi

((fail == 0)) && echo PASS || { echo FAIL; exit 1; }
