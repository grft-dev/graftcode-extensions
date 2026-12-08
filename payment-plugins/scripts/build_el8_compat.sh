#!/usr/bin/env bash
# Builds a payment plugin in an AlmaLinux 8 container (glibc 2.28) with GCC Toolset 14 and the C++ runtime
# linked statically, runs its unit tests, packages the plugin-runtime component as <plugin>-rhel-8-x64.tar.gz,
# then checks that the shared libraries need neither GLIBC newer than 2.28 nor any GLIBCXX_/CXXABI_ symbol.
#
# Usage (repository mounted at /work):
#   docker run --rm -v "$PWD:/work" -w /work almalinux:8 bash payment-plugins/scripts/build_el8_compat.sh zevio [output_dir]
set -euo pipefail

plugin_name="${1:?missing plugin name (for example zevio)}"
output_dir="${2:-/work/release-payloads}"

repo_path="/work"
plugin_path="${repo_path}/payment-plugins/${plugin_name}"
build_path="${plugin_path}/out/el8"
package_suffix="rhel-8-x64"
vcpkg_root="${VCPKG_ROOT:-/opt/vcpkg}"

case "${plugin_name}" in
  zevio)
    plugin_stem="payment_zevio"
    tests_option="-DZEVIO_BUILD_TESTS=ON"
    tests_executable="${build_path}/ZevioPlugin/payment_zevio_tests"
    ;;
  *)
    echo "ERROR: unknown payment plugin: ${plugin_name}" >&2
    exit 1
    ;;
esac

# OpenSSL Configure (built by vcpkg for curl) needs the split-out RHEL Perl modules: perl-IPC-Cmd is the one
# the vcpkg port checks explicitly, perl-core pulls the others. vcpkg's bootstrap downloads with curl; the
# AlmaLinux 8 image ships the package as "curl" (there is no curl-minimal there).
dnf install -y \
  gcc-toolset-14-gcc \
  gcc-toolset-14-gcc-c++ \
  gcc-toolset-14-binutils \
  make \
  git \
  zip \
  unzip \
  tar \
  gzip \
  python3.12 \
  python3.12-pip \
  perl-IPC-Cmd \
  perl-core \
  pkgconf-pkg-config \
  binutils \
  curl \
  ca-certificates

set +u
source /opt/rh/gcc-toolset-14/enable
set -u

# EL8 cmake is older than the project's CMake baseline, and vcpkg's Meson needs a newer Python than 3.6.
# patchelf (not in the EL8 base repos) lets the plugin-runtime install set $ORIGIN, like the Ubuntu job.
ln -sfn /usr/bin/python3.12 /usr/local/bin/python3
python3.12 -m pip install --upgrade cmake ninja patchelf
export PATH="/usr/local/bin:${HOME}/.local/bin:${PATH}"

# Full clone: the manifest's builtin-baseline must be reachable in the vcpkg history.
if [ ! -x "${vcpkg_root}/vcpkg" ]; then
  if [ ! -d "${vcpkg_root}/.git" ]; then
    git clone https://github.com/microsoft/vcpkg "${vcpkg_root}"
  fi
  "${vcpkg_root}/bootstrap-vcpkg.sh" -disableMetrics
fi

static_runtime_flags="-static-libstdc++ -static-libgcc"
cmake \
  -S "${plugin_path}" \
  -B "${build_path}" \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="${vcpkg_root}/scripts/buildsystems/vcpkg.cmake" \
  -DCMAKE_SHARED_LINKER_FLAGS="${static_runtime_flags}" \
  -DCMAKE_EXE_LINKER_FLAGS="${static_runtime_flags}" \
  ${tests_option}

cmake --build "${build_path}" --config Release

"${tests_executable}"

# Package like the Ubuntu job: only the shared libraries of the plugin-runtime component, flattened.
staging="$(mktemp -d)"
flat="$(mktemp -d)"
cmake --install "${build_path}" --config Release --prefix "${staging}" --component plugin-runtime
find "${staging}" \( -type f -o -type l \) \( -name '*.so' -o -name '*.so.*' \) -exec cp -a {} "${flat}/" \;

plugin_lib="${flat}/lib${plugin_stem}.so"
if [ ! -e "${plugin_lib}" ]; then
  echo "ERROR: plugin shared library lib${plugin_stem}.so was not installed" >&2
  find "${staging}" -print >&2
  exit 1
fi

shopt -s nullglob
shared_libs=("${flat}"/*.so "${flat}"/*.so.*)
shopt -u nullglob

python3 - "${shared_libs[@]}" <<'PY'
import re
import subprocess
import sys

failed = False
for path in sys.argv[1:]:
    symbols = subprocess.check_output(["objdump", "-T", path], text=True, errors="ignore")
    glibc = sorted({tuple(int(p) for p in m.groups(default="0"))
                    for m in re.finditer(r"\bGLIBC_(\d+)\.(\d+)(?:\.(\d+))?", symbols)})
    cxx = sorted(set(re.findall(r"\b(?:GLIBCXX|CXXABI)_[0-9.]+", symbols)))
    max_glibc = max(glibc, default=(0, 0, 0))
    print(f"{path}: max GLIBC {'.'.join(map(str, max_glibc))}, GLIBCXX/CXXABI: {cxx or 'none'}")
    if max_glibc > (2, 28, 0):
        print(f"ERROR: {path} requires GLIBC newer than 2.28")
        failed = True
    if cxx:
        print(f"ERROR: {path} needs the system libstdc++ ({', '.join(cxx)})")
        failed = True
sys.exit(1 if failed else 0)
PY

mkdir -p "${output_dir}"
package="${output_dir}/${plugin_name}-${package_suffix}.tar.gz"
tar -czf "${package}" -C "${flat}" .
echo "Packaged shared libraries:"
ls -l "${flat}"
echo "Package: ${package}"