#!/usr/bin/env bash
# Copyright 2026 The Cobalt Authors. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Verifies the Lean 4 specification and proofs for Starboard's application
# lifecycle state machine under starboard/shared/starboard/lean/app_lifecycle/.
#
# Usage:
#   starboard/shared/starboard/lean/verify.sh [--fetch]
#
# Environment overrides:
#   LEAN_BIN        Path to a `lean` executable (takes precedence over PATH).
#   LEAN_STDLIB_DIR Path to Lean's `lib/lean` directory when using a custom
#                   `LEAN_BIN` whose stdlib is not adjacent to `bin/lean`.
#   LEAN_CACHE_DIR  Directory used by `--fetch` to cache the pinned toolchain
#                   (default: ${HOME}/.cache/cobalt-lean).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP_LIFECYCLE_DIR="${SCRIPT_DIR}/app_lifecycle"
TOOLCHAIN_FILE="${SCRIPT_DIR}/lean-toolchain"

TOOLCHAIN_SPEC="$(tr -d '[:space:]' < "${TOOLCHAIN_FILE}")"
LEAN_VERSION="${TOOLCHAIN_SPEC#*:}"
LEAN_VER_NUM="${LEAN_VERSION#v}"
LEAN_DIR_NAME="lean-${LEAN_VER_NUM}-linux"
LEAN_ARCHIVE="${LEAN_DIR_NAME}.tar.zst"
LEAN_URL="https://github.com/leanprover/lean4/releases/download/${LEAN_VERSION}/${LEAN_ARCHIVE}"
LEAN_SHA256="890afd185370f85666025b883914ab4f4b339136f8c96167b69cfb62aecaf235"

FETCH=0
for arg in "$@"; do
  case "${arg}" in
    --fetch) FETCH=1 ;;
    -h|--help)
      sed -n '16,28p' "${BASH_SOURCE[0]}"
      exit 0
      ;;
    *)
      echo "Unknown argument: ${arg}" >&2
      exit 2
      ;;
  esac
done

CACHE_DIR="${LEAN_CACHE_DIR:-${HOME}/.cache/cobalt-lean}"
CACHED_DIR="${CACHE_DIR}/${LEAN_DIR_NAME}"
CACHED_LEAN="${CACHED_DIR}/bin/lean"

fetch_lean() {
  if [[ -x "${CACHED_LEAN}" ]]; then
    return 0
  fi
  local os arch
  os="$(uname -s)"
  arch="$(uname -m)"
  if [[ "${os}" != "Linux" || "${arch}" != "x86_64" ]]; then
    echo "Error: --fetch only supports Linux x86_64 (detected ${os} ${arch})." >&2
    echo "Install Lean per ${TOOLCHAIN_FILE} or set LEAN_BIN." >&2
    exit 1
  fi
  if ! command -v zstd >/dev/null 2>&1; then
    echo "Error: zstd is required to extract ${LEAN_ARCHIVE}." >&2
    exit 1
  fi
  mkdir -p "${CACHE_DIR}"
  local tmp_archive="${CACHE_DIR}/${LEAN_ARCHIVE}.tmp.$$"
  local tmp_extract="${CACHE_DIR}/.${LEAN_DIR_NAME}.tmp.$$"
  echo "Fetching pinned Lean ${LEAN_VERSION} toolchain..."
  curl -fsSL --retry 3 -o "${tmp_archive}" "${LEAN_URL}"
  local actual_sha
  actual_sha="$(sha256sum "${tmp_archive}" | awk '{print $1}')"
  if [[ "${actual_sha}" != "${LEAN_SHA256}" ]]; then
    rm -f "${tmp_archive}"
    echo "SHA-256 mismatch for ${LEAN_ARCHIVE}:" >&2
    echo "  expected: ${LEAN_SHA256}" >&2
    echo "  actual:   ${actual_sha}" >&2
    exit 1
  fi
  mkdir -p "${tmp_extract}"
  if ! tar --zstd -xf "${tmp_archive}" -C "${tmp_extract}"; then
    rm -rf "${tmp_archive}" "${tmp_extract}"
    exit 1
  fi
  rm -f "${tmp_archive}"
  if [[ ! -x "${CACHED_LEAN}" ]]; then
    mv "${tmp_extract}/${LEAN_DIR_NAME}" "${CACHED_DIR}"
  fi
  rm -rf "${tmp_extract}"
}

if [[ "${FETCH}" -eq 1 ]]; then
  fetch_lean
  LEAN_BIN="${CACHED_LEAN}"
elif [[ -n "${LEAN_BIN:-}" ]]; then
  :
elif command -v lean >/dev/null 2>&1; then
  LEAN_BIN="$(command -v lean)"
elif [[ -x "${CACHED_LEAN}" ]]; then
  LEAN_BIN="${CACHED_LEAN}"
else
  echo "Error: Lean 4 (${LEAN_VERSION}) not found." >&2
  echo "Install Lean per ${SCRIPT_DIR}/lean-toolchain, set LEAN_BIN, or run with --fetch." >&2
  exit 1
fi

echo "Using Lean: $("${LEAN_BIN}" --version)"

# 1. Enforce trusted-spec import isolation: the trusted Lean specification must
#    never import the untrusted implementation or proofs.
if grep -En '^[[:space:]]*import[[:space:]]+(Machine|Proofs)\b' \
    "${APP_LIFECYCLE_DIR}/trusted/Types.lean" \
    "${APP_LIFECYCLE_DIR}/trusted/Spec.lean"; then
  echo "Error: trusted/Types.lean and trusted/Spec.lean must not import Machine or Proofs." >&2
  exit 1
fi

# Build .olean outputs in a temporary directory cleaned up on exit so the
# working tree stays clean, and prepend it to LEAN_PATH for Steps 2 and 3.
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT
BUILD_DIR="${TMP_DIR}/build"
mkdir -p "${BUILD_DIR}/trusted"

if [[ -n "${LEAN_STDLIB_DIR:-}" ]]; then
  export LEAN_PATH="${BUILD_DIR}:${LEAN_STDLIB_DIR}"
elif [[ -n "${LEAN_PATH:-}" ]]; then
  export LEAN_PATH="${BUILD_DIR}:${LEAN_PATH}"
else
  export LEAN_PATH="${BUILD_DIR}"
fi

# 2. Type-check and verify all modules with zero trust and warnings-as-errors.
#    Compiling trusted/{Types,Spec}.lean before Machine and Proofs enforces
#    isolation at compile time as well.
LEAN_FLAGS=(--trust=0 -DwarningAsError=true -R "${APP_LIFECYCLE_DIR}")
"${LEAN_BIN}" "${LEAN_FLAGS[@]}" -o "${BUILD_DIR}/trusted/Types.olean" \
  "${APP_LIFECYCLE_DIR}/trusted/Types.lean"
"${LEAN_BIN}" "${LEAN_FLAGS[@]}" -o "${BUILD_DIR}/trusted/Spec.olean" \
  "${APP_LIFECYCLE_DIR}/trusted/Spec.lean"
"${LEAN_BIN}" "${LEAN_FLAGS[@]}" -o "${BUILD_DIR}/Machine.olean" \
  "${APP_LIFECYCLE_DIR}/Machine.lean"
"${LEAN_BIN}" "${LEAN_FLAGS[@]}" -o "${BUILD_DIR}/Proofs.olean" \
  "${APP_LIFECYCLE_DIR}/Proofs.lean"

# 3. Verify both WHAT was proved and HOW it was proved:
#    - The `example` checks lock down the theorem statements (so Proofs.lean
#      cannot prove weaker dummy statements under the same names).
#    - `#print axioms` locks down the proof foundations (rejecting custom
#      `axiom` declarations, `sorryAx`, and `native_decide` /
#      `Lean.ofReduceBool`, which can otherwise satisfy the type checks).
AXIOM_OUT="$(
  "${LEAN_BIN}" --trust=0 --stdin <<'EOF'
import trusted.Spec
import Machine
import Proofs

-- Statement check: Proofs.lean proves AppLifecyclePhysics for Machine.plan.
example : Starboard.AppLifecycle.AppLifecyclePhysics Starboard.AppLifecycle.plan :=
  Starboard.AppLifecycle.machine_satisfies_physics

-- Statement check: Proofs.lean proves Machine.atomicNextState matches Spec.legalEdge.
example : ∀ s ev,
    Starboard.AppLifecycle.atomicNextState s ev =
    Starboard.AppLifecycle.legalEdge s ev :=
  Starboard.AppLifecycle.atomicNextState_eq_legalEdge

-- Foundation check: print every axiom each theorem transitively depends on.
#print axioms Starboard.AppLifecycle.machine_satisfies_physics
#print axioms Starboard.AppLifecycle.atomicNextState_eq_legalEdge
EOF
)"
EXPECTED_AXIOMS="$(printf '%s\n%s' \
  "'Starboard.AppLifecycle.machine_satisfies_physics' depends on axioms: [propext, Quot.sound]" \
  "'Starboard.AppLifecycle.atomicNextState_eq_legalEdge' depends on axioms: [propext]")"

if [[ "${AXIOM_OUT}" != "${EXPECTED_AXIOMS}" ]]; then
  echo "Error: Unexpected axioms detected!" >&2
  echo "Expected:" >&2
  echo "${EXPECTED_AXIOMS}" >&2
  echo "Actual:" >&2
  echo "${AXIOM_OUT}" >&2
  exit 1
fi
echo "Axiom audit passed:"
echo "${AXIOM_OUT}"
