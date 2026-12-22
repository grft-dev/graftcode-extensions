# Standard in-process plugins are auto-discovered from
# communication-plugins/<id>/CMakeLists.txt and use the default workflow arm.
# Add a workflow arm only for a vcpkg or otherwise custom plugin.
# Paste it into the case "${plugin}" in
# .github/workflows/communication-plugins-release.yml, before the *) fallback.
# If the artifact stem is not <Capitalized>Plugin, add a stem override too.
# Do not add VCPKG_OVERLAY_TRIPLETS.

# vcpkg plugin. Linux and macOS keep CONFIGURE_ARGS empty unless the port needs a toolchain there.
# Windows uses the static triplet. Add the port's system packages to INSTALL_PACKAGES.
            <id>)
              toolchain="-DCMAKE_TOOLCHAIN_FILE=${VCPKG_INSTALLATION_ROOT}/scripts/buildsystems/vcpkg.cmake"
              if [ "${{ runner.os }}" = "Linux" ]; then
                echo "CONFIGURE_ARGS=" >> "$GITHUB_ENV"
                echo "INSTALL_PACKAGES=build-essential cmake git patchelf" >> "$GITHUB_ENV"
              elif [ "${{ runner.os }}" = "macOS" ]; then
                echo "CONFIGURE_ARGS=" >> "$GITHUB_ENV"
                echo "INSTALL_PACKAGES=cmake" >> "$GITHUB_ENV"
              else
                triplet="x64-windows-static"
                if [ "${{ matrix.platform }}" = "windows-11-arm" ]; then
                  triplet="arm64-windows-static"
                fi
                echo "CONFIGURE_ARGS=${toolchain} -DVCPKG_TARGET_TRIPLET=${triplet}" >> "$GITHUB_ENV"
                echo "INSTALL_PACKAGES=cmake" >> "$GITHUB_ENV"
              fi
              ;;
