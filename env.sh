# Umgebung für PS4-Homebrew-Builds: source ~/ps4-homebrew/env.sh
export OO_PS4_TOOLCHAIN=$HOME/opt/OpenOrbis/OpenOrbis/PS4Toolchain
export GOLDHEN_SDK=$HOME/ps4-homebrew/ref/GoldHEN_Plugins_SDK
export PATH=/usr/lib/llvm-18/bin:$OO_PS4_TOOLCHAIN/bin/linux:$PATH
export PS4DEPS=$HOME/opt/ps4deps
export PATH=$PS4DEPS/nasm/usr/bin:$PATH
# PkgTool.Core braucht OpenSSL 1.1 und ICU-freien Modus
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
pkgtool() { LD_LIBRARY_PATH=$PS4DEPS/libssl11/usr/lib/x86_64-linux-gnu "$OO_PS4_TOOLCHAIN/bin/linux/PkgTool.Core" "$@"; }
