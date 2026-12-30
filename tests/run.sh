#!/bin/bash
# tests/run.sh [old-source-folder]   builds and runs the offline tests (Linux, clang or g++)
cd "$(dirname "$0")"; T=$PWD; S=$T/..; O=${OUT:-/tmp/settle-tests}; mkdir -p $O
CXX="g++ -std=c++23 -O1 -g -w -mavx -DSETTLE_TESTS"
b() { # name src flags files
	local n=$1 s=$2; shift 2; mkdir -p $O/$n
	$CXX -I$T/mock -I$s/include -I$T -include $T/mock/PCH.h "$@" -o $O/$n/t || exit 1; }
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
( b backend $S $SAN -DSETTLE_NEW backend_test.cpp mock/HugStub.cpp mock/FsmpCallStub.cpp $S/src/OfficialWorld.cpp $S/src/SmpXml.cpp $S/src/MainQueue.cpp ) &
( b plugin $S $SAN plugin_test.cpp mock/HugStub.cpp mock/FsmpCallStub.cpp $S/src/main.cpp $S/src/OfficialWorld.cpp $S/src/SmpXml.cpp $S/src/MainQueue.cpp ) &
( b unit $S $SAN unit_test.cpp $S/src/SmpXml.cpp ) &
[ -n "$1" ] && ( b backend_old $1 $SAN backend_test.cpp mock/HugStub.cpp $1/src/OfficialWorld.cpp $1/src/SmpXml.cpp ) &
wait
one() { (cd $O/$1 && ASAN_OPTIONS=detect_leaks=0 timeout 100 ./t $2 > out$2.txt 2>&1); }
one backend & one plugin & one unit & [ -n "$1" ] && one backend_old &
wait
one plugin noscript
rc=0
for f in unit/out backend/out plugin/out plugin/outnoscript ${1:+backend_old/out}; do echo "=== $f"; grep -vE "^      \\[" $O/$f.txt | cut -c1-200 | head -90; done
