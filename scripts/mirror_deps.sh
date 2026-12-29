#!/usr/bin/env bash
# Mirror the pinned JieLi toolchain archives and AC707N SDK into a local directory.
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
#
# Usage: scripts/mirror_deps.sh [mirror_dir]
#   mirror_dir   Default: $T3_MIRROR_DIR, else .ref/mirror (git-ignored)
#
# Safe to re-run: files already mirrored are verified, not downloaded again.
# These are vendor files: keep the mirror private.
set -euo pipefail

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit 0
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MIRROR_DIR="${1:-${T3_MIRROR_DIR:-${REPO_ROOT}/.ref/mirror}}"
DOCKERFILE="${REPO_ROOT}/docker/Dockerfile.builder"
mkdir -p "${MIRROR_DIR}"

for name in TOOLCHAIN POSTBUILD; do
    url="$(sed -n "s/^ARG JIELI_${name}_URL=\"\(.*\)\"$/\1/p" "${DOCKERFILE}")"
    sha="$(sed -n "s/^ARG JIELI_${name}_SHA256=\"\(.*\)\"$/\1/p" "${DOCKERFILE}")"
    if [[ -z "${url}" || -z "${sha}" ]]; then
        echo "[mirror] ERROR: JIELI_${name}_URL/SHA256 not found in ${DOCKERFILE}." >&2
        exit 1
    fi
    file="${MIRROR_DIR}/${url##*/}"
    if [[ -f "${file}" ]] && echo "${sha}  ${file}" | sha256sum -c --status -; then
        echo "[mirror] OK (already mirrored): ${file##*/}"
        continue
    fi
    echo "[mirror] Downloading ${file##*/}..."
    curl -fL --retry 3 --retry-delay 5 "${url}" -o "${file}.part"
    echo "${sha}  ${file}.part" | sha256sum -c -
    mv "${file}.part" "${file}"
done

# fetch_sdk.py records finished subtrees in its cache, so the mirror needs its own.
python3 "${REPO_ROOT}/scripts/fetch_sdk.py" --dest "${MIRROR_DIR}/sdk/ac707n" --cache "${MIRROR_DIR}/sdk-chunks"

echo "[mirror] Done: ${MIRROR_DIR}"
