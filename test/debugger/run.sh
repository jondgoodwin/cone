#!/usr/bin/env bash
# Builds the programs of test/debugger with `conec --debug`, drives each under gdb and
# lldb (whichever is installed) and prints what a person sees, one line per program,
# debugger and check, each marked PASS or FAIL against NAME.expect:
#
#   stop-line   the breakpoint by NAME.cone:LINE stops on that line, in that function
#   stop-func   the breakpoint by function name stops in that function
#   backtrace   frame 0 names the function, the file and the line
#   var NAME    the debugger's display holds the expected DISPLAY, and its type name
#               is the expected TYPE
#
# A FAIL line carries what showed. Not part of the gate. Linux only (macOS untested).
#
# usage: test/debugger/run.sh [-v] [program ...]      env: CONEC=path/to/conec, OUT=dir
#   -v   keep and print each debugger's raw output
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
CONEC=${CONEC:-$root/build/conec}
OUT=${OUT:-${TMPDIR:-/tmp}/cone-debugger-$$}
verbose=0
if [ "${1:-}" = "-v" ]; then verbose=1; shift; fi
progs=${*:-"scalars params plainstruct nested enumpayload tuple lists text refs generic"}
mkdir -p "$OUT"
LIB=${LIB:-$(dirname "$CONEC")/libconestd.a}
: > "$OUT/tally"

report() { # program debugger check verdict shown
  printf '%-12s %-5s %-22s %s %s\n' "$1" "$2" "$3" "$4" "$5" | tee -a "$OUT/tally"
}

# The expected blocks of NAME.expect: "line N", "func F", then "var ..." lines.
# blocks NAME -> lines "N|F|var1;var2..." where a var is NAME,DISPLAY,TYPE
blocks() {
  awk '
    /^line /  { if (n) print n "|" f "|" v; n=$2; f=""; v=""; next }
    /^func /  { f=$2; next }
    /^var /   { v = v (v==""?"":";") $2 "," $3 "," $4; next }
    END       { if (n) print n "|" f "|" v }' "$here/$1.expect"
}

# stop location of a run: "FUNC FILE:LINE" from the first stop report in $1
gdbStop() { sed -n 's/^Breakpoint [0-9]*, \(.*\) (.*) at \([^ :]*\):\([0-9]*\)$/\1 \2:\3/p' "$1" | head -1; }
gdbStop2() { sed -n 's/^Breakpoint [0-9]*, \([^ ]*\) .*) at \([^ :]*\):\([0-9]*\)$/\1 \2:\3/p' "$1" | head -1; }
lldbStop() { sed -n 's/.*frame #0: 0x[0-9a-f]* [^`]*`\([^ (]*\).* at \([^ :]*\):\([0-9]*\).*/\1 \2:\3/p' "$1" | head -1; }

judgeStop() { # prog dbg check outfile wantFunc wantLine stopfn
  local got; got=$($7 "$4")
  if [ -z "$got" ]; then report "$1" "$2" "$3" FAIL "not stopped"; return; fi
  local f=${got%% *} where=${got#* }
  if [ "$3" = stop-line ]; then
    if [ "$where" = "$1.cone:$6" ]; then report "$1" "$2" "$3" PASS "$got"
    else report "$1" "$2" "$3" FAIL "wrong line: $got (want $1.cone:$6)"; fi
  else
    if [ "$f" = "$5" ]; then report "$1" "$2" "$3" PASS "$got"
    else report "$1" "$2" "$3" FAIL "wrong function: $got (want $5)"; fi
  fi
}

judgeBt() { # prog dbg outfile wantFunc wantLine
  local bt
  bt=$(grep -m1 -E '^#0 |frame #0:' "$3")
  if [ -z "$bt" ]; then report "$1" "$2" backtrace FAIL "absent"; return; fi
  case $bt in
    *"$4"*"$1.cone:$5"*) report "$1" "$2" backtrace PASS "$bt" ;;
    *) report "$1" "$2" backtrace FAIL "wrong: $bt" ;;
  esac
}

judgeVar() { # prog dbg var display type shownDisplay shownType
  local name=$3 disp=$4 type=$5 sd=$6 st=$7
  if [ -z "$sd$st" ]; then report "$1" "$2" "var $name" FAIL "absent"; return; fi
  local bad=""
  case $sd in *"$disp"*) ;; *) bad="display '$sd'";; esac
  # lldb names a base type by its encoding and size, not by the name debug info gives it
  # (i64 shows as 'long'): taken as the same type, and said so
  local lt=""
  if [ "$2" = lldb ]; then
    case "$type:$st" in
      i8:'signed char'|i16:short|i32:int|i64:long|u8:'unsigned char'|u16:'unsigned short'|u32:'unsigned int'|u64:'unsigned long'|f32:float|f64:double|char:char32_t) lt=" [lldb spells $type '$st']"; st=$type ;;
    esac
  fi
  [ "$st" = "$type" ] || bad="$bad${bad:+, }type '$st'"
  if [ -z "$bad" ]; then report "$1" "$2" "var $name" PASS "($st) $sd$lt"
  else report "$1" "$2" "var $name" FAIL "wrong: $bad (want '$disp' : $type)"; fi
}

runGdb() { # prog dbg-break-arg outfile vars
  local prog=$1 brk=$2 out=$3 vars=$4 args=()
  args+=(-batch -nx -ex "break $brk" -ex run -ex bt -ex 'info args' -ex 'info locals')
  local v name
  for v in ${vars//;/ }; do
    name=${v%%,*}
    args+=(-ex "echo @@V $name\\n" -ex "print $name" -ex "echo @@T $name\\n" -ex "whatis $name")
  done
  gdb "${args[@]}" "$OUT/$prog" > "$out" 2>&1 < /dev/null
}

gdbVar() { # outfile name -> "display<TAB>type"
  awk -v n="$2" '
    $0=="@@V " n {m=1; next}
    $0=="@@T " n {m=2; next}
    /^@@/ {m=0}
    m==1 && !d { d=$0; sub(/^\$[0-9]+ = /,"",d) }
    m==2 && !t { t=$0; sub(/^type = /,"",t) }
    END { printf "%s\t%s\n", d, t }' "$1"
}

runLldb() {
  local prog=$1 brk=$2 out=$3 vars=$4 args=()
  args+=(-b -o "$brk" -o run -o bt)
  local v name
  for v in ${vars//;/ }; do
    name=${v%%,*}
    args+=(-o "frame variable -T $name")
  done
  lldb "${args[@]}" "$OUT/$prog" > "$out" 2>&1 < /dev/null
}

lldbVar() { # outfile name -> "display<TAB>type"
  sed -n "s/^(\\(.*\\)) $2 = \\(.*\\)\$/\\2\\t\\1/p" "$1" | head -1
}

drive() { # prog dbg
  local prog=$1 dbg=$2 blk line func vars v name disp type r
  while IFS='|' read -r line func vars; do
    [ -n "$line" ] || continue
    local base="$OUT/$prog.$dbg.$line"
    if [ "$dbg" = gdb ]; then
      runGdb "$prog" "$prog.cone:$line" "$base.line" "$vars"
      runGdb "$prog" "$func" "$base.func" ""
    else
      runLldb "$prog" "breakpoint set -f $prog.cone -l $line" "$base.line" "$vars"
      runLldb "$prog" "breakpoint set -n $func" "$base.func" ""
    fi
    local stop=${dbg}Stop; [ "$dbg" = gdb ] && stop=gdbStop2
    judgeStop "$prog" "$dbg" stop-line "$base.line" "$func" "$line" "$stop"
    judgeStop "$prog" "$dbg" stop-func "$base.func" "$func" "$line" "$stop"
    judgeBt "$prog" "$dbg" "$base.line" "$func" "$line"
    for v in ${vars//;/ }; do
      IFS=, read -r name disp type <<<"$v"
      r=$(${dbg}Var "$base.line" "$name")
      judgeVar "$prog" "$dbg" "$name" "$disp" "$type" "${r%%	*}" "${r#*	}"
    done
    [ $verbose = 1 ] && { echo "--- $base.line"; cat "$base.line"; echo "--- $base.func"; cat "$base.func"; }
  done < <(blocks "$prog")
}

dbgs=""
command -v gdb  >/dev/null && dbgs="$dbgs gdb"
command -v lldb >/dev/null && dbgs="$dbgs lldb"
[ -n "$dbgs" ] || { echo "neither gdb nor lldb is installed"; exit 2; }

for prog in $progs; do
  # conec writes the object file into the folder -o names; the link is the suite's (test/run.py)
  if ! (cd "$here" && "$CONEC" --debug -o "$OUT" "$prog.cone" > "$OUT/$prog.build" 2>&1 &&
        cc "$OUT/$prog.o" "$LIB" -o "$OUT/$prog" -lm -lpthread -ldl >> "$OUT/$prog.build" 2>&1); then
    report "$prog" - build FAIL "see $OUT/$prog.build"; continue
  fi
  # from the source's folder: the object file's compilation directory is "."
  for d in $dbgs; do (cd "$here" && drive "$prog" "$d"); done
done
pass=$(grep -c ' PASS ' "$OUT/tally"); fail=$(grep -c ' FAIL ' "$OUT/tally")
echo "$pass PASS, $fail FAIL  (macOS: untested)"
[ "$fail" = 0 ]
