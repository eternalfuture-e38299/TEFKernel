#!/usr/bin/env bash

# Build the same release artifacts assembled by the CI workflow.
# On non-Apple hosts, macOS binaries are intentionally omitted from
# tefkernel.zip because the Apple toolchain is not available.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIST="$ROOT/dist"
STAGING="$ROOT/build/package-staging"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
CLEAN=0
BUILD_KERNEL=1
BUILD_LOADER_NET=1
BUILD_LOADER_ANDROID=1
BUILD_ANDROID_KERNEL=1

usage() {
    cat <<'EOF'
Usage: ./build.sh [options]

Builds CI-style release artifacts:
  dist/tefkernel.zip
  dist/tefloader.zip
  dist/tefloader-android.dex

Options:
  -c, --clean           Remove this script's build and packaging directories first
  -j, --jobs N          Parallel build jobs (default: available CPU count)
      --kernel-only     Build only tefkernel.zip
      --loaders-only    Build only tefloader.zip and tefloader-android.dex
      --skip-net        Skip the .NET tefloader
      --skip-android    Skip Android kernel libraries and Android DEX loader
  -h, --help            Show this help

Environment:
  ANDROID_NDK_HOME      Android NDK used by the CMake Android presets
  ANDROID_HOME          Android SDK used to build tefloader-android.dex
  ANDROID_SDK_ROOT      Alternative Android SDK variable
  JOBS                  Default parallel build job count

Apple policy:
  macOS x86_64 and arm64 libraries are built only when uname reports Darwin.
  Other hosts skip Apple binaries and do not require them in tefkernel.zip.
EOF
}

die() {
    echo "Error: $*" >&2
    exit 1
}

info() {
    echo "==> $*"
}

need_command() {
    command -v "$1" >/dev/null 2>&1 || die "required command not found: $1"
}

while (($#)); do
    case "$1" in
        -c|--clean)
            CLEAN=1
            shift
            ;;
        -j|--jobs)
            (($# >= 2)) || die "$1 requires a value"
            JOBS="$2"
            shift 2
            ;;
        --kernel-only)
            BUILD_LOADER_NET=0
            BUILD_LOADER_ANDROID=0
            shift
            ;;
        --loaders-only)
            BUILD_KERNEL=0
            shift
            ;;
        --skip-net)
            BUILD_LOADER_NET=0
            shift
            ;;
        --skip-android)
            BUILD_ANDROID_KERNEL=0
            BUILD_LOADER_ANDROID=0
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown option: $1"
            ;;
    esac
done

[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || die "jobs must be a positive integer"

need_command cmake
need_command zip

if ((CLEAN)); then
    info "Cleaning generated package directories"
    rm -rf "$STAGING" "$DIST"
    rm -rf \
        "$ROOT/build/ci-linux-x86_64-release" \
        "$ROOT/build/ci-linux-x86-release" \
        "$ROOT/build/windows-x86_64-release" \
        "$ROOT/build/ci-windows-x86-release" \
        "$ROOT/build/ci-macos-x86_64-release" \
        "$ROOT/build/ci-macos-arm64-release" \
        "$ROOT/build/ci-android-arm64-release" \
        "$ROOT/tefloader/net/bin" \
        "$ROOT/tefloader/net/obj" \
        "$ROOT/tefloader/android-java/build"
fi

mkdir -p "$DIST" "$STAGING"

configure_and_build() {
    local preset="$1"
    shift
    info "Configuring $preset"
    cmake --preset "$preset" "$@"
    info "Building $preset"
    cmake --build --preset "$preset" --parallel "$JOBS"
}

copy_required() {
    local source="$1"
    local destination="$2"
    [[ -s "$source" ]] || die "missing or empty build output: $source"
    cp "$source" "$destination"
}

if ((BUILD_KERNEL)); then
    KERNEL_STAGE="$STAGING/kernel"
    rm -rf "$KERNEL_STAGE"
    mkdir -p "$KERNEL_STAGE"
    copy_required "$ROOT/info.json" "$KERNEL_STAGE/info.json"

    case "$(uname -s)" in
        Linux)
            configure_and_build ci-linux-x86_64-release
            configure_and_build ci-linux-x86-release
            configure_and_build windows-x86_64-release
            configure_and_build ci-windows-x86-release

            copy_required "$ROOT/build/ci-linux-x86_64-release/libtefkernel.linux.x86_64.so" "$KERNEL_STAGE/"
            copy_required "$ROOT/build/ci-linux-x86-release/libtefkernel.linux.x86.so" "$KERNEL_STAGE/"
            copy_required "$ROOT/build/windows-x86_64-release/libtefkernel.windows.x86_64.dll" "$KERNEL_STAGE/"
            copy_required "$ROOT/build/ci-windows-x86-release/libtefkernel.windows.x86.dll" "$KERNEL_STAGE/"
            info "Non-Apple host detected; skipping macOS x86_64 and arm64 binaries"
            ;;
        Darwin)
            configure_and_build ci-macos-x86_64-release
            configure_and_build ci-macos-arm64-release
            copy_required "$ROOT/build/ci-macos-x86_64-release/libtefkernel.mac.x86_64.dylib" "$KERNEL_STAGE/"
            copy_required "$ROOT/build/ci-macos-arm64-release/libtefkernel.mac.arm64.dylib" "$KERNEL_STAGE/"
            ;;
        *)
            die "unsupported build host: $(uname -s)"
            ;;
    esac

    if ((BUILD_ANDROID_KERNEL)); then
        [[ -n "${ANDROID_NDK_HOME:-}" ]] || die "ANDROID_NDK_HOME is required for Android kernel builds"
        [[ -f "$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" ]] || \
            die "invalid ANDROID_NDK_HOME: $ANDROID_NDK_HOME"
        android_toolchain="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake"
        configure_and_build ci-android-arm64-release \
            -DCMAKE_TOOLCHAIN_FILE="$android_toolchain"
        copy_required "$ROOT/build/ci-android-arm64-release/libtefkernel.android.arm64-v8a.so" "$KERNEL_STAGE/"
    fi

    rm -f "$DIST/tefkernel.zip"
    info "Packaging tefkernel.zip"
    (
        cd "$KERNEL_STAGE"
        zip -9 -q "$DIST/tefkernel.zip" ./*
    )
    [[ -s "$DIST/tefkernel.zip" ]] || die "failed to create tefkernel.zip"
fi

if ((BUILD_LOADER_NET)); then
    need_command dotnet
    NET_STAGE="$STAGING/tefloader-net"
    rm -rf "$NET_STAGE"
    mkdir -p "$NET_STAGE/net452" "$NET_STAGE/net472"

    info "Building tefloader .NET targets"
    dotnet build "$ROOT/tefloader/net/tefloader.csproj" -c Release

    for framework in net452 net472; do
        output="$ROOT/tefloader/net/bin/Release/$framework"
        copy_required "$output/tefloader.exe" "$NET_STAGE/$framework/"
        copy_required "$output/tefloader.exe.config" "$NET_STAGE/$framework/"
        copy_required "$output/tefloader.pdb" "$NET_STAGE/$framework/"
    done

    # Windows x64 兼容副本用的是 .NET 10（TEFManager 的 windows-x64 流程）。
    # EnableWindowsTargeting 允许在 Linux/macOS 构建机上 publish。
    info "Building tefloader .NET 10 (Windows x64)"
    net10_dir="$NET_STAGE/net10.0-windows"
    mkdir -p "$net10_dir"
    dotnet publish "$ROOT/tefloader/net/tefloader.csproj" -c Release \
        -f net10.0-windows -p:BuildWindowsX64=true -p:EnableWindowsTargeting=true \
        -o "$net10_dir"
    [[ -s "$net10_dir/tefloader.dll" ]] || \
        die "missing .NET 10 tefloader output: $net10_dir/tefloader.dll"

    # TEFManager 安装 x64 副本时按 nuget-dlls.sha256 从 NuGet 下载第三方 DLL，
    # 包里只保留 tefloader 本体、依赖清单和哈希表。
    if command -v sha256sum >/dev/null 2>&1; then
        hash_cmd=(sha256sum)
    else
        hash_cmd=(shasum -a 256)
    fi
    : > "$net10_dir/nuget-dlls.sha256"
    while IFS= read -r -d '' dll; do
        name="$(basename "$dll")"
        [[ "$name" == "tefloader.dll" ]] && continue
        hash="$("${hash_cmd[@]}" "$dll" | awk '{print toupper($1)}')"
        printf '%s %s\n' "$hash" "$name" >> "$net10_dir/nuget-dlls.sha256"
        rm -f "$dll"
    done < <(find "$net10_dir" -maxdepth 1 -type f -name '*.dll' -print0)

    rm -f "$DIST/tefloader.zip"
    info "Packaging tefloader.zip"
    (
        cd "$NET_STAGE"
        zip -9 -q -r "$DIST/tefloader.zip" net452 net472 net10.0-windows
    )
    [[ -s "$DIST/tefloader.zip" ]] || die "failed to create tefloader.zip"
fi

if ((BUILD_LOADER_ANDROID)); then
    need_command javac
    info "Building tefloader Android DEX"
    (
        cd "$ROOT/tefloader/android-java"
        bash ./build.sh
    )
    copy_required \
        "$ROOT/tefloader/android-java/build/output/tefloader-android.dex" \
        "$DIST/tefloader-android.dex"
fi

info "Build artifacts"
for artifact in \
    "$DIST/tefkernel.zip" \
    "$DIST/tefloader.zip" \
    "$DIST/tefloader-android.dex"; do
    if [[ -s "$artifact" ]]; then
        if command -v sha256sum >/dev/null 2>&1; then
            sha256sum "$artifact"
        else
            shasum -a 256 "$artifact"
        fi
    fi
done
