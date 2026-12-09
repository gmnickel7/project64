#!/bin/sh
# Builds the connect-code server on Linux or macOS: sh build.sh
# Output: ./netplay-server next to this script.
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Net="$Here/../Project64-core/N64System/Netplay"
Work=$(mktemp -d)
trap 'rm -rf "$Work"' EXIT
# The netplay files include "stdafx.h" from their own folder; use the test stand-in
for f in NetplayMatch.cpp NetplayMatch.h NetplaySocket.cpp NetplaySocket.h NetplayWire.h; do
    ln -s "$Net/$f" "$Work/$f"
done
ln -s "$Net/Tests/stdafx.h" "$Work/stdafx.h"
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -I"$Work" "$Here/NetplayServer.cpp" "$Work/NetplayMatch.cpp" "$Work/NetplaySocket.cpp" -o "$Here/netplay-server"
echo "Built $Here/netplay-server"
