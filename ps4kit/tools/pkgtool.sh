#!/bin/sh
# PkgTool.Core mit OpenSSL 1.1 aus $PS4DEPS (siehe env.sh).
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
export LD_LIBRARY_PATH="$PS4DEPS/libssl11/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$OO_PS4_TOOLCHAIN/bin/linux/PkgTool.Core" "$@"
