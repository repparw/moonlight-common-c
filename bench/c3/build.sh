#!/usr/bin/env bash
set -euo pipefail
src=$1
out=$2
flags=(-std=gnu11 -O2 -DNDEBUG -ffunction-sections -fdata-sections -Wl,--gc-sections
  -Wno-deprecated-declarations -I"$src/src" -I"$src/enet/include" -I"$src/nanors"
  -I"$src/nanors/deps/obl" -I"$src/nanors/deps")
if grep -q 'extern LiLogMessage LogMessageCb' "$src/src/Limelight-internal.h"; then
    flags+=(-DUPSTREAM_API)
fi
if [[ ${TEST_POOL:-0} = 1 ]]; then
    extra=(-UNDEBUG)
    sources=(pool-test.c)
else
    extra=()
    sources=(replay.c "$src/src/"{ByteBuffer,Platform,LinkedBlockingQueue,VideoDepacketizer,RtpVideoQueue,PlatformSockets,PlatformCrypto}.c)
fi
inputs=("${sources[@]}"
  "$src/nanors/rs.c" "$src/nanors/deps/obl/"{oblas_lite,oblas_common}.c)
"${CC:-cc}" "${flags[@]}" "${extra[@]}" "${inputs[@]}" "${@:3}" -lcrypto -pthread -ldl -o "$out"
