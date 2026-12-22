#!/bin/sh

set -e

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)

# The Windows SDK to compile with. 10.0.26100.0 no longer ships dxil.dll, so
# Dawn copies that from the newest SDK that still does.
WIN_SDK_VERSION=10.0.26100.0
DXIL_SDK_VERSION=10.0.22621.0

mkdir -p dependencies
cd dependencies

echo
if [ ! -d dawn ]; then
	echo "Cloning Dawn..."
    git clone https://dawn.googlesource.com/dawn
else
    echo "Already have Dawn; updating it..."
    git -C dawn fetch origin
fi

cd dawn

echo
echo Checking out code...
git reset --hard
git checkout 211333b2e3e429c3508f25c81c547f602adf448c
cp scripts/standalone.gclient .gclient
gclient sync -f -D

echo
echo Manually applying patches to suppress compiler warnings...
pushd build
git apply - << 'EOF'
diff --git a/config/compiler/BUILD.gn b/config/compiler/BUILD.gn
index 6a96f9b6f..4c1387628 100644
--- a/config/compiler/BUILD.gn
+++ b/config/compiler/BUILD.gn
@@ -336,6 +336,7 @@ config("compiler") {
   # categories here, add it to the associated file to keep this shared config
   # smaller.
   if (is_win) {
+    defines += [ "_SILENCE_CXX20_OLD_SHARED_PTR_ATOMIC_SUPPORT_DEPRECATION_WARNING" ]
     configs += [ "//build/config/win:compiler" ]
   } else if (is_android) {
     configs += [ "//build/config/android:compiler" ]
EOF
popd

if [ "$(uname -o 2>/dev/null)" = "Msys" ]; then
    echo
    echo "Pinning the Windows SDK to $WIN_SDK_VERSION..."
    sed -i "s/^SDK_VERSION = '.*'/SDK_VERSION = '$WIN_SDK_VERSION'/" \
        build/vs_toolchain.py build/toolchain/win/setup_toolchain.py
    echo "Taking dxil.dll from the $DXIL_SDK_VERSION SDK..."
    sed -i "s#\\\$windows_sdk_version/\\\$target_cpu/dxil.dll#$DXIL_SDK_VERSION/\\\$target_cpu/dxil.dll#" \
        third_party/directx-shader-compiler/BUILD.gn
fi

echo
echo Generating out/release/args.gn...
# PartitionAlloc's allocator shim would replace malloc for the whole process,
# and it terminates instead of returning null on a failed allocation. That
# sabotages unit tests that intentionally test huge allocations.
gn gen --args='is_debug=false dawn_complete_static_libs=true use_custom_libcxx=false dawn_use_swiftshader=false angle_enable_swiftshader=false use_allocator_shim=false use_partition_alloc_as_malloc=false' out/release

echo
echo Compiling...
NINJA_TARGETS="webgpu_dawn_static cpp proc_static"
if [ -n "$RIVE_USE_INCREDIBUILD" ]; then
    IB_ARGS=""
    if [ -n "$RIVE_INCREDIBUILD_AVOID_LOCAL" ]; then
        IB_ARGS="-AvoidLocal=ON"
    fi
    IBConsole.exe -command="ninja -C out/release $NINJA_TARGETS" \
        -profile="$(cygpath -w "$SCRIPT_DIR/../build/incredibuild_profile.xml")" \
        $IB_ARGS
else
    ninja -C out/release -j20 $NINJA_TARGETS
fi
