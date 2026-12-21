# Paste one arm into the case "${{ matrix.plugin }}" in
# .github/workflows/communication-plugins-release.yml, before the *) fallback.
# Also add <id> to the detect job filters and full plugin JSON list.
# Do not add VCPKG_OVERLAY_TRIPLETS.

# In-process plugin. CONFIGURE_ARGS stays empty.
            <id>)
              echo "DIRECTORY=communication-plugins/<id>" >> "$GITHUB_ENV"
              echo "ARTIFACT_PATH=communication-plugins/<id>/build/<Stem>" >> "$GITHUB_ENV"
              echo "CONFIGURE_ARGS=" >> "$GITHUB_ENV"
              if [ "${{ runner.os }}" = "Linux" ]; then
                echo "INSTALL_PACKAGES=build-essential cmake git patchelf" >> "$GITHUB_ENV"
              elif [ "${{ runner.os }}" = "macOS" ]; then
                echo "INSTALL_PACKAGES=cmake" >> "$GITHUB_ENV"
              else
                echo "INSTALL_PACKAGES=cmake" >> "$GITHUB_ENV"
              fi
              ;;

# vcpkg plugin. Replace the in-process arm with this one.
# Linux and macOS keep CONFIGURE_ARGS empty unless the port needs a toolchain there.
# Windows uses the static triplet. Add the port's system packages to INSTALL_PACKAGES.
            <id>)
              echo "DIRECTORY=communication-plugins/<id>" >> "$GITHUB_ENV"
              echo "ARTIFACT_PATH=communication-plugins/<id>/build/<Stem>" >> "$GITHUB_ENV"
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
