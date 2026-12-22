#!/usr/bin/env bash
# Builds the programs of test/debugger with `conec --debug`, drives each under gdb and
# lldb (whichever is installed) and prints what a person sees, one line per program,
# debugger and check, each marked PASS or FAIL against NAME.expect:
#
#   stop-line   the breakpoint by NAME.cone:LINE stops on that line
#   stop-func   the breakpoint by the function's name stops in the same function
#   backtrace   frame 0 names that function, the file and the line
#   var EXPR    EXPR (a variable, or a field or element of one) shows the expected
#               DISPLAY (a part of the one-line display) with the expected TYPE
#
# NAME.expect, per stop:  line N  /  func NAME (what a person types)  /
#                         var EXPR | DISPLAY | TYPE      (one per variable)
# A FAIL line carries what showed: "absent" when the debugger has no such variable.
# Not part of the gate. Linux only (macOS untested).
#
# usage: test/debugger/run.sh [-v] [program ...]      env: CONEC=path/to/conec, OUT=dir
#   -v   print each debugger's raw output as well
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
CONEC=${CONEC:-$root/build/conec}
LIB=${LIB:-$(dirname "$CONEC")/libconestd.a}
OUT=${OUT:-${TMPDIR:-/tmp}/cone-debugger-$$}
verbose=0
if [ "${1:-}" = "-v" ]; then verbose=1; shift; fi
progs=${*:-"scalars params plainstruct nested enumpayload tuple lists text refs generic"}
mkdir -p "$OUT"
: > "$OUT/tally"

report() { # program debugger check verdict shown
  printf '%-12s %-5s %-24s %s %s\n' "$1" "$2" "$3" "$4" "$5" | tee -a "$OUT/tally"
}

# The type name as the debugger prints it, without gdb's leading struct/union/enum and
# with lldb's names for base types (it spells a base type by its encoding and size, so
# i64 shows as 'long') taken back to Cone's.
normType() { # debugger type
  local t=$2 stars=""
  t=$(sed -e 's/^\(struct\|union\|enum\) //' <<<"$t")
  if [ "$1" = lldb ]; then
    case $t in *" *") stars=" *"; t=${t% \*};; esac
    case $t in
      'signed char') t=i8;; short) t=i16;; int) t=i32;; long) t=i64;;
      'unsigned char') t=u8;; 'unsigned short') t=u16;; 'unsigned int') t=u32;; 'unsigned long') t=u64;;
      float) t=f32;; double) t=f64;; char32_t) t=char;;
    esac
  fi
  printf '%s%s' "$t" "$stars"
}

# stop location of a run's first stop: "FUNC FILE:LINE"
stopOf() { # debugger file
  if [ "$1" = gdb ]; then
    sed -n 's/^Breakpoint [0-9.]*, \(.*\) (.*) at \([^ :]*\):\([0-9]*\)$/\1 \2:\3/p' "$2" | head -1
  else
    sed -n 's/.*frame #0: 0x[0-9a-f]* [^`]*`\([^ (]*\).* at \([^ :]*\):\([0-9]*\).*/\1 \2:\3/p' "$2" | head -1
  fi
}

runGdb() { # prog breakarg outfile exprs...
  local prog=$1 brk=$2 out=$3; shift 3
  local args=(-batch -nx -ex "break $brk" -ex run -ex bt -ex 'info args' -ex 'info locals') e
  for e in "$@"; do
    args+=(-ex "echo @@V $e\\n" -ex "print $e" -ex "echo @@T $e\\n" -ex "whatis $e")
  done
  gdb "${args[@]}" "$OUT/$prog" > "$out" 2>&1 < /dev/null
}

runLldb() { # prog breakcmd outfile exprs...
  local prog=$1 brk=$2 out=$3; shift 3
  local args=(-b -o "$brk" -o run -o bt) e
  for e in "$@"; do args+=(-o "frame variable -T $e"); done
  lldb "${args[@]}" "$OUT/$prog" > "$out" 2>&1 < /dev/null
}

# "display<TAB>type" of one expression from a run's output; empty when absent
shownGdb() { # file expr
  awk -v n="$2" '
    $0=="@@V " n {m=1; next}
    $0=="@@T " n {m=2; next}
    /^@@/ {m=0}
    m==1 { d = d (d==""?"":" ") $0 }
    m==2 { t = t (t==""?"":" ") $0 }
    END {
      if (d ~ /^No symbol|^Cannot|^There is no|^Attempt to/ || d=="") exit
      sub(/^\$[0-9]+ = /,"",d); sub(/^type = /,"",t)
      gsub(/ +/," ",d)
      printf "%s\t%s\n", d, t }' "$1"
}
shownLldb() { # file expr
  awk -v n="$2" '
    /^\(lldb\) / { m = ($0 == "(lldb) frame variable -T " n); next }
    m { s = s (s==""?"":" ") $0 }
    END {
      if (s !~ /^\(/) exit
      gsub(/ +/," ",s)
      i = index(s, ") " n " = "); if (!i) exit
      printf "%s\t%s\n", substr(s, i + length(n) + 5), substr(s, 2, i - 2) }' "$1"
}

judgeStop() { # prog dbg check outfile want-file:line want-func declaration-line
  local got; got=$(stopOf "$2" "$4")
  if [ -z "$got" ]; then report "$1" "$2" "$3" FAIL "not stopped"; return; fi
  local f=${got%% *} where=${got#* }
  if [ -n "$5" ] && [ "$where" != "$5" ]; then report "$1" "$2" "$3" FAIL "wrong line: $got (want $5)"
  elif [ -n "$6" ] && [ "$f" != "$6" ]; then report "$1" "$2" "$3" FAIL "wrong function: $got (the line stop is in $6)"
  elif [ -n "${7:-}" ] && [ "${where##*:}" = "$7" ]; then report "$1" "$2" "$3" FAIL "stopped on the declaration line, not in the body: $got"
  else report "$1" "$2" "$3" PASS "$got"; fi
}

judgeBt() { # prog dbg outfile func where
  local bt; bt=$(grep -m1 -E '^#0 |frame #0:' "$3")
  if [ -z "$bt" ]; then report "$1" "$2" backtrace FAIL "absent"; return; fi
  case $bt in
    *"$4"*"$5"*) report "$1" "$2" backtrace PASS "$bt" ;;
    *) report "$1" "$2" backtrace FAIL "wrong: $bt (want $4 $5)" ;;
  esac
}

judgeVar() { # prog dbg expr display type shown(display<TAB>type)
  local sd=${6%%$'\t'*} st=${6#*$'\t'} want=$5
  if [ -z "$6" ]; then report "$1" "$2" "var $3" FAIL "absent"; return; fi
  st=$(normType "$2" "$st")
  # lldb spells usize by its encoding and size, as it does u64
  [ "$2" = lldb ] && [ "$want" = usize ] && [ "$st" = u64 ] && st=usize
  local bad=""
  case $sd in *"$4"*) ;; *) bad="display '$sd'";; esac
  [ "$st" = "$want" ] || bad="$bad${bad:+, }type '$st'"
  if [ -z "$bad" ]; then report "$1" "$2" "var $3" PASS "($st) $sd"
  else report "$1" "$2" "var $3" FAIL "wrong: $bad (want '$4' : $want)"; fi
}

doStop() { # prog dbg line func exprs(file)
  local prog=$1 dbg=$2 line=$3 func=$4 exprs=() e; shift 4
  local base="$OUT/$prog.$dbg.$line"
  while IFS= read -r e; do exprs+=("$e"); done < <(cut -d'|' -f1 "$OUT/$prog.vars" | sed 's/ *$//')
  if [ "$dbg" = gdb ]; then
    runGdb "$prog" "$prog.cone:$line" "$base.line" "${exprs[@]}"
    runGdb "$prog" "$func" "$base.func"
  else
    runLldb "$prog" "breakpoint set -f $prog.cone -l $line" "$base.line" "${exprs[@]}"
    runLldb "$prog" "breakpoint set -n $func" "$base.func"
  fi
  local got where fn; got=$(stopOf "$dbg" "$base.line")
  fn=${got%% *}; where=${got#* }; [ -n "$got" ] || { fn=; where=; }
  judgeStop "$prog" "$dbg" stop-line "$base.line" "$prog.cone:$line" ""
  local decl; decl=$(grep -n -m1 -E "fn ${func}[[(]" "$here/$prog.cone" | cut -d: -f1)
  judgeStop "$prog" "$dbg" stop-func "$base.func" "" "$fn" "$decl"
  judgeBt "$prog" "$dbg" "$base.line" "$fn" "$prog.cone:$line"
  local expr disp type
  while IFS='|' read -r expr disp type; do
    expr=$(sed 's/^ *//; s/ *$//' <<<"$expr"); disp=$(sed 's/^ *//; s/ *$//' <<<"$disp"); type=$(sed 's/^ *//; s/ *$//' <<<"$type")
    judgeVar "$prog" "$dbg" "$expr" "$disp" "$type" "$(shown${dbg^} "$base.line" "$expr")"
  done < "$OUT/$prog.vars"
  if [ $verbose = 1 ]; then echo "--- $base.line"; cat "$base.line"; echo "--- $base.func"; cat "$base.func"; fi
}

drive() { # prog dbg
  local prog=$1 dbg=$2 l line="" func=""
  : > "$OUT/$prog.vars"
  while IFS= read -r l || [ -n "$l" ]; do
    case $l in
      "line "*) [ -n "$line" ] && doStop "$prog" "$dbg" "$line" "$func"
                line=${l#line }; func=""; : > "$OUT/$prog.vars" ;;
      "func "*) func=${l#func } ;;
      "var "*)  echo "${l#var }" >> "$OUT/$prog.vars" ;;
    esac
  done < "$here/$prog.expect"
  [ -n "$line" ] && doStop "$prog" "$dbg" "$line" "$func"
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
