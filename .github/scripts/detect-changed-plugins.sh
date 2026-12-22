#!/usr/bin/env bash
# Emit a JSON plugin matrix for the release workflows.
# Usage: detect-changed-plugins.sh <plugins-dir> [shared-path...]
set -euo pipefail

plugins_dir="${1:?plugins directory is required}"
shift
shared_paths=("$@")

discover_plugins() {
  local cmake
  for cmake in "${plugins_dir}"/*/CMakeLists.txt; do
    [[ -f "${cmake}" ]] || continue
    basename "$(dirname "${cmake}")"
  done | sort
}

to_json() {
  local first=1 item
  printf '['
  for item in "$@"; do
    [[ -n "${item}" ]] || continue
    [[ "${first}" -eq 1 ]] || printf ','
    first=0
    printf '"%s"' "${item}"
  done
  printf ']'
}

emit() {
  local json="$1"
  [[ -n "${GITHUB_OUTPUT:-}" ]] && echo "plugins=${json}" >> "${GITHUB_OUTPUT}"
  echo "plugins=${json}"
}

mapfile -t all_plugins < <(discover_plugins)
if [[ "${#all_plugins[@]}" -eq 0 ]]; then
  echo "No plugins discovered under ${plugins_dir}" >&2
  exit 1
fi

if [[ "${GITHUB_EVENT_NAME:-}" == "workflow_dispatch" || "${GITHUB_REF_TYPE:-}" == "tag" ]]; then
  emit "$(to_json "${all_plugins[@]}")"
  exit 0
fi

changed=""
diff_ok=0
if [[ -n "${GITHUB_EVENT_PATH:-}" && -f "${GITHUB_EVENT_PATH}" ]]; then
  if [[ "${GITHUB_EVENT_NAME:-}" == "pull_request" ]]; then
    base="$(jq -r '.pull_request.base.sha // empty' "${GITHUB_EVENT_PATH}")"
    if [[ -n "${base}" ]]; then
      git cat-file -e "${base}^{commit}" 2>/dev/null || git fetch --no-tags --depth=1 origin "${base}" || true
      if git cat-file -e "${base}^{commit}" 2>/dev/null; then
        if changed="$(git diff --name-only --no-renames "${base}...HEAD")"; then
          diff_ok=1
        fi
      fi
    fi
  elif [[ "${GITHUB_EVENT_NAME:-}" == "push" ]]; then
    before="$(jq -r '.before // empty' "${GITHUB_EVENT_PATH}")"
    if [[ -n "${before}" && "${before}" != "0000000000000000000000000000000000000000" ]]; then
      git cat-file -e "${before}^{commit}" 2>/dev/null || git fetch --no-tags --depth=1 origin "${before}" || true
      if git cat-file -e "${before}^{commit}" 2>/dev/null; then
        if changed="$(git diff --name-only --no-renames "${before}" "${GITHUB_SHA}")"; then
          diff_ok=1
        fi
      fi
    fi
  fi
fi

if [[ "${diff_ok}" -ne 1 ]]; then
  echo "Could not determine the changed-file range; building every plugin."
  emit "$(to_json "${all_plugins[@]}")"
  exit 0
fi

is_shared() {
  local path="$1" shared
  for shared in "${shared_paths[@]}"; do
    [[ "${path}" == "${shared}" || "${path}" == "${shared}/"* ]] && return 0
  done
  return 1
}

declare -A selected=()
while IFS= read -r path || [[ -n "${path}" ]]; do
  [[ -z "${path}" ]] && continue
  if is_shared "${path}"; then
    echo "Shared path changed (${path}); building every plugin."
    emit "$(to_json "${all_plugins[@]}")"
    exit 0
  fi
  if [[ "${path}" == "${plugins_dir}/"* ]]; then
    plugin="${path#"${plugins_dir}/"}"
    plugin="${plugin%%/*}"
    for known in "${all_plugins[@]}"; do
      [[ "${plugin}" == "${known}" ]] && selected["${plugin}"]=1
    done
  fi
done <<< "${changed}"

chosen=()
for plugin in "${all_plugins[@]}"; do
  [[ -n "${selected[${plugin}]:-}" ]] && chosen+=("${plugin}")
done

if [[ "${#chosen[@]}" -eq 0 ]]; then
  emit "[]"
else
  emit "$(to_json "${chosen[@]}")"
fi
