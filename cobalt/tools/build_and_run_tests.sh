#!/bin/bash

# Exit immediately if any command fails, to prevent running a stale executable.
set -e

# --- Argument Parsing and Variable Setup ---

# Check if the user provided both platform and test suite name.
if [ "$#" -ne 2 ]; then
  echo "Error: Incorrect number of arguments."
  echo "Usage: $0 <platform> <test_suite_name>"
  echo "Example: $0 linux-x64x11_devel unittests"
  echo "Example: $0 evergreen-x64_devel net_unittests_loader" # Added example
  exit 1
fi

# Assign command-line arguments to variables for clarity.
PLATFORM="$1"
TEST_SUITE="$2"

# Derive the platform name for the filter path (e.g., "linux-x64x11_devel" -> "linux-x64x11").
# This removes the suffix starting with the last underscore.
FILTER_PLATFORM=${PLATFORM%_*}
BUILD_DIR="out/${PLATFORM}"

# Check if the TEST_SUITE string ends with "_loader"
if [[ "$TEST_SUITE" == *_loader ]]; then
  if [[ "$PLATFORM" == evergreen* ]]; then
    # Construct the Python script path
    EXECUTABLE_PATH="./${BUILD_DIR}/${TEST_SUITE}.py"
  else
    EXECUTABLE_PATH="./${BUILD_DIR}/${TEST_SUITE}"
  fi
else
  # Construct the C++ executable path
  EXECUTABLE_PATH="./${BUILD_DIR}/${TEST_SUITE}"
fi

# --- Build Step ---
echo "🔨 Building ${TEST_SUITE} for ${PLATFORM}..."
autoninja -C "${BUILD_DIR}" "${TEST_SUITE}"

# --- Run Step ---
echo "🚀 Running ${TEST_SUITE}..."

gtest_args=()

# Evaluate test filter using centralized test_filter utility.
FILTER_DIR="cobalt/testing/filters/${FILTER_PLATFORM}"
if ! TEST_FILTER=$(python3 cobalt/devinfra/github/test_filter.py --filter-dir "${FILTER_DIR}" --target "${TEST_SUITE}"); then
  echo "⚠️ Warning: failed to parse test filter for ${TEST_SUITE} in ${FILTER_DIR}; falling back to '*'." >&2
  TEST_FILTER="*"
fi
if [ -n "$TEST_FILTER" ] && [ "$TEST_FILTER" != "*" ]; then
  gtest_args+=("--gtest_filter=${TEST_FILTER}")
  echo "🔬 Applying gtest_filter: --gtest_filter=${TEST_FILTER}"
fi

# Check if the C++ executable exists before trying to run it
if [ -f "$EXECUTABLE_PATH" ]; then
  echo "Executing C++ test: ${EXECUTABLE_PATH} --single-process-tests ${gtest_args[*]}"
  "${EXECUTABLE_PATH}" --single-process-tests "${gtest_args[@]}"
else
    echo "❌ Error: test executable not found at ${EXECUTABLE_PATH}"
    exit 1
fi

echo "✅ Done."
