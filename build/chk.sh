#!/bin/bash
# chk.sh <pkg> <tag> : congo check, log to C:/src/zz-lane4714/chk-<pkg>-<tag>.log
export CONEC="C:/src/cone/build/x64-release/conec.exe" CONESTD="C:/src/cone/build/x64-release/conestd.lib" CONE_DEPS="C:/src/cone/deps"
cd /c/src/cone-wt-4714/packages/$1 || exit 1
python ../../tools/congo/congo.py check > /c/src/zz-lane4714/chk-$1-$2.log 2>&1
echo "$1 $2 exit $? errors $(grep -c '^Error' /c/src/zz-lane4714/chk-$1-$2.log)"
