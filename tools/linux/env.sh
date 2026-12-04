# Sourced by build.sh and run.sh. When the rootless prefix from setup_rootless.sh exists, puts it
# on every search path the build and the binaries use; with system packages it does nothing.
SP_SYSROOT="${SP_SYSROOT:-$HOME/scrcpy_pro-sysroot}"
if [ -d "$SP_SYSROOT/usr" ]; then
    _t="$SP_SYSROOT/usr/lib/x86_64-linux-gnu"
    export PATH="$SP_SYSROOT/usr/bin:$PATH"
    export LD_LIBRARY_PATH="$_t:$_t/libproxy${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export LIBRARY_PATH="$_t${LIBRARY_PATH:+:$LIBRARY_PATH}"
    export CPATH="$SP_SYSROOT/usr/include:$SP_SYSROOT/usr/include/x86_64-linux-gnu${CPATH:+:$CPATH}"
    export CMAKE_PREFIX_PATH="$SP_SYSROOT/usr${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
    export PKG_CONFIG_SYSROOT_DIR="$SP_SYSROOT"
    export PKG_CONFIG_LIBDIR="$_t/pkgconfig:$SP_SYSROOT/usr/share/pkgconfig"
    export QT_PLUGIN_PATH="$_t/qt6/plugins"
    unset _t
fi
