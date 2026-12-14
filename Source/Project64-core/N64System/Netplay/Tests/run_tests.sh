#!/bin/sh
# Builds and runs the netplay tests on Linux or macOS (no Project64 needed):
#   sh Source/Project64-core/N64System/Netplay/Tests/run_tests.sh
# The netplay files include "stdafx.h" from their own folder, so they are
# linked into a scratch folder next to this folder's stand-in stdafx.h.
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Src=$(dirname "$Here")
Work=$(mktemp -d)
trap 'rm -rf "$Work"' EXIT
for f in NetplayDtls NetplayInputs NetplayLink NetplayMatch NetplayLoop NetplayRamPatch NetplaySave NetplaySession NetplaySocket; do
    ln -s "$Src/$f.cpp" "$Work/$f.cpp"
    ln -s "$Src/$f.h" "$Work/$f.h"
done
ln -s "$Src/NetplayWire.h" "$Work/NetplayWire.h"
ln -s "$Src/RamPatch" "$Work/RamPatch"
ln -s "$Here/stdafx.h" "$Work/stdafx.h"
ln -s "$Here/NetplayTest.cpp" "$Work/NetplayTest.cpp"
# Mbed TLS (Source/3rdParty/mbedtls), compiled once per run in parallel
Mbed=$(cd "$Src/../../../3rdParty/mbedtls" && pwd)
mkdir "$Work/mbedtls"
for c in "$Mbed"/library/*.c; do
    ${CC:-gcc} -O2 -c -I"$Mbed/include" -I"$Mbed/library" "$c" -o "$Work/mbedtls/$(basename "$c" .c).o" &
done
wait
ar rcs "$Work/libmbedtls.a" "$Work"/mbedtls/*.o
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -I"$Work" -I"$Mbed/include" "$Work"/*.cpp "$Work/libmbedtls.a" -o "$Work/netplay_test"
"$Work/netplay_test" "$@"
