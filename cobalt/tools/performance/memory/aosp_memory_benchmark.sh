#!/bin/bash

# TODO(b/522305776): Rewrite this script in Python to share common helper methods
#
# Note: App memory-saving mode (--app-memory-saving-mode=true) appends 'aq=LM' to
# URLs. This requires an active Developer Access Code on the device to take effect:
# https://developers.google.com/youtube/devices/living-room/cobalt/cobalt-developer-mode#access-code

# TODO(rzanoni): group all adb calls one execution per iteration when possible to reduce
# the overhead.
# TODO(rzanoni): find a way to skip the profile selection screen

# Parse command-line arguments
APP_MEMORY_SAVING_MODE=false
URL_PARAMS=""
SERIAL="${ANDROID_SERIAL:-}"
PACKAGE="dev.cobalt.coat"
ACTIVITY="dev.cobalt.app.MainActivity"
EXTRA_ARGS=""
OUTPUT_FILE="memory_test_results_aosp_$(date +%Y%m%d_%H%M%S).txt"
INTERVAL=1
PROFILE_SELECT_DELAY=15
# Seconds between the expensive samples (full smaps for V8, dumpsys meminfo).
HEAVY_SAMPLE_INTERVAL=10
PLAYBACK_SCROLL_DOWN_AT=60
PLAYBACK_SCROLL_RIGHT_FROM=62

while [[ $# -gt 0 ]]; do
    case "$1" in
        --app-memory-saving-mode=*)
            val="${1#*=}"
            if [ "$val" = "true" ] || [ "$val" = "1" ]; then
                APP_MEMORY_SAVING_MODE=true
            elif [ "$val" = "false" ] || [ "$val" = "0" ]; then
                APP_MEMORY_SAVING_MODE=false
            else
                echo "Error: Invalid value for --app-memory-saving-mode: '$val'. Expected 'true' or 'false'."
                exit 1
            fi
            shift
            ;;
        --app-memory-saving-mode)
            if [[ "$2" == "true" || "$2" == "false" ]]; then
                APP_MEMORY_SAVING_MODE="$2"
                shift 2
            else
                APP_MEMORY_SAVING_MODE=true
                shift
            fi
            ;;
        --url-params=*)
            URL_PARAMS="${1#*=}"
            shift
            ;;
        --url-params)
            if [[ $# -lt 2 ]]; then
                echo "Error: --url-params requires an argument."
                exit 1
            fi
            URL_PARAMS="$2"
            shift 2
            ;;
        -h|--help)
            echo "Usage: $0 [OPTIONS]"
            echo ""
            echo "Options:"
            echo "  --app-memory-saving-mode=true|false"
            echo "                        Enable app memory-saving mode (appends 'aq=LM' to URLs, default: false)."
            echo "                        Note: Requires Developer Mode Access Code on device:"
            echo "                        https://developers.google.com/youtube/devices/living-room/cobalt/cobalt-developer-mode#access-code"
            echo "  --url-params=PARAMS   Add custom URL parameters (e.g. 'my_param=something' or 'build=hello')"
            echo "  -h, --help            Show this help message"
            exit 0
            ;;
        *)
            echo "Unknown option: $1"
            echo "Use -h or --help for usage information."
            exit 1
            ;;
    esac
done

# Build query parameters based on app-memory-saving-mode and url-params
QUERY_PARAMS=""
if [ "$APP_MEMORY_SAVING_MODE" = true ]; then
    QUERY_PARAMS="aq=LM"
fi

if [ -n "$URL_PARAMS" ]; then
    # Strip any leading '?' or '&' from URL_PARAMS
    URL_PARAMS="${URL_PARAMS#\?}"
    URL_PARAMS="${URL_PARAMS#\&}"
    if [ -n "$URL_PARAMS" ]; then
        if [ -n "$QUERY_PARAMS" ]; then
            QUERY_PARAMS="${QUERY_PARAMS}&${URL_PARAMS}"
        else
            QUERY_PARAMS="${URL_PARAMS}"
        fi
    fi
fi

# Initialize output file
echo "Memory Test Started at $(date)" > "$OUTPUT_FILE"
echo "App Memory-Saving Mode: $APP_MEMORY_SAVING_MODE" >> "$OUTPUT_FILE"
if [ -n "$QUERY_PARAMS" ]; then
    echo "Query Params: $QUERY_PARAMS" >> "$OUTPUT_FILE"
fi

echo "Memory Test Configuration:"
echo "  App Memory-Saving Mode: $APP_MEMORY_SAVING_MODE"
if [ "$APP_MEMORY_SAVING_MODE" = true ]; then
    echo "  Note:                   Memory-saving mode (aq=LM) requires an active Developer Access Code:"
    echo "                          https://developers.google.com/youtube/devices/living-room/cobalt/cobalt-developer-mode#access-code"
fi
if [ -n "$QUERY_PARAMS" ]; then
    echo "  Query Params:           $QUERY_PARAMS"
fi

# Store final results for each scenario using parallel arrays for compatibility
scenario_names_ordered=()
scenario_data_ordered=()
scenario_rounds_ordered=()

# Define scenarios: name|url|duration|rounds|action
# If rounds is omitted, it defaults to 1.
# Supported actions:
#   - scroll: Presses the 'right' key (sendkey right) every second.
#   - playback_scroll: Plays video for 1 minute, clicks down twice, then presses 'right' every second for 1 minutes.
SCENARIOS=(
    "Default Page|https://www.youtube.com/tv|60|5"
    "About Blank|about:blank|30|1"
    "4K Video Playback|https://www.youtube.com/tv#/watch?v=1La4QzGeaaQ|180|5"
    "1080p Video Playback|https://www.youtube.com/tv#/watch?v=ou0cmY8Fqd0|180|5"
    "Home Page Scroll|https://www.youtube.com/tv|120|5|scroll"
    "4K Playback Scroll|https://www.youtube.com/tv#/watch?v=1La4QzGeaaQ|120|5|playback_scroll"
    "1080p Playback Scroll|https://www.youtube.com/tv#/watch?v=ou0cmY8Fqd0|120|5|playback_scroll"
)

adb_cmd() {
    if [ -n "$SERIAL" ]; then
        adb -s "$SERIAL" "$@"
    else
        adb "$@"
    fi
}

if [ "$(adb_cmd get-state 2>/dev/null)" != "device" ]; then
    echo "Error: no adb device available."
    exit 1
fi

if ! adb_cmd shell pm path "$PACKAGE" 2>/dev/null | grep -q '^package:'; then
    echo "Error: package '$PACKAGE' is not installed."
    exit 1
fi

adb_runas() {
    adb_cmd shell run-as $PACKAGE "$@"
}

get_pid() {
    adb_cmd shell pidof "$PACKAGE" 2>/dev/null | tr -d '\r' | awk '{print $1}'
}

file_exists() {
    adb_runas test -f "$1"
}

directory_exists() {
    adb_runas test -d "$1"
}

launch_app() {
    local url="$1"
    local args="--url=$url"
    if [ -n "$EXTRA_ARGS" ]; then
        args="$args,$EXTRA_ARGS"
    fi
    echo "Launching $PACKAGE with commandLineArgs: $args"
    adb_cmd shell am start -n "$PACKAGE/$ACTIVITY" --esa commandLineArgs "'$args'" > /dev/null
    sleep 5
    PID=""
    local max_wait=10
    while [ -z "$PID" ] && [ $max_wait -gt 0 ]; do
        PID=$(get_pid)
        [ -n "$PID" ] && break
        sleep 1
        ((max_wait--))
    done
}

stop_app() {
    adb_cmd shell am force-stop "$PACKAGE"
    local max_wait=20
    while [ -n "$(get_pid)" ] && [ $max_wait -gt 0 ]; do
        sleep 1
        ((max_wait--))
    done
}

PENDING_KEY_PIDS=()

# Usage: send_key_after <seconds> <KEY>...
# Sends the keys in one 'input keyevent' call after <seconds>, in the background
# so key injection doesn't interfere with the sampling interval.
send_key_after() {
    local delay="$1"
    shift
    local keys=()
    local key
    for key in "$@"; do
        keys+=("KEYCODE_$key")
    done
    (
        sleep "$delay"
        echo "[${delay}s] Injecting key event: $*"
        adb_cmd shell input keyevent "${keys[@]}" > /dev/null 2>&1
    ) &
    PENDING_KEY_PIDS+=($!)
}

# Drops the key events not sent yet and waits for those being sent.
cancel_pending_keys() {
    kill "${PENDING_KEY_PIDS[@]}" 2>/dev/null
    wait "${PENDING_KEY_PIDS[@]}" 2>/dev/null
    PENDING_KEY_PIDS=()
}

sample_gpu() {
    adb_cmd shell dumpsys meminfo "$PACKAGE" 2>/dev/null | tr -d '\r' | awk '
        /^ *Graphics:/ {gfx=$3}
        END {printf "%d\n", gfx}'
}

# Function to calculate median
calculate_median() {
    local arr=($(printf '%s\n' "$@" | sort -n))
    local count=${#arr[@]}
    if [ "$count" -eq 0 ]; then echo "0"; return; fi
    if (( count % 2 == 1 )); then
        echo "${arr[$((count/2))]}"
    else
        local mid=$((count/2))
        local val1="${arr[$((mid-1))]}"
        local val2="${arr[$mid]}"
        # Use awk for calculation to avoid bc dependency
        echo "$val1 $val2" | awk '{print ($1 + $2) / 2}'
    fi
}

# Function to calculate peak
calculate_peak() {
    local arr=($(printf '%s\n' "$@" | sort -n))
    local count=${#arr[@]}
    if [ "$count" -eq 0 ]; then echo "0"; return; fi
    echo "${arr[$((count-1))]}"
}

# Function to convert KB to MB
kb_to_mb() {
    local kb=$1
    if [ -z "$kb" ]; then
        echo "0.00"
    else
        echo "$kb" | awk '{printf "%.2f", $1 / 1024}'
    fi
}

# Function to calculate average of an array
calculate_average() {
    local arr=("$@")
    local count=${#arr[@]}
    if [ "$count" -eq 0 ]; then echo "0"; return; fi
    printf '%s\n' "${arr[@]}" | awk '{sum+=$1} END {print sum/NR}'
}

# Function to append query parameters to a URL before any hash fragment
append_query_params_to_url() {
    local raw_url="$1"
    local query="$2"
    if [ -z "$query" ] || [ "$raw_url" = "about:blank" ]; then
        echo "$raw_url"
        return
    fi

    local base="${raw_url%%#*}"
    local fragment=""
    if [[ "$raw_url" == *"#"* ]]; then
        fragment="#${raw_url#*#}"
    fi

    if [[ "$base" == *"?"* ]]; then
        base="${base}&${query}"
    else
        base="${base}?${query}"
    fi

    echo "${base}${fragment}"
}

SMAPS_ROLLUP_AVAILABLE=false
if file_exists /proc/self/smaps_rollup; then
    SMAPS_ROLLUP_AVAILABLE=true
fi
SMAPS_AVAILABLE=false
if file_exists /proc/self/smaps; then
    SMAPS_AVAILABLE=true
fi
echo "  smaps_rollup available: $SMAPS_ROLLUP_AVAILABLE, smaps available: $SMAPS_AVAILABLE"

for scenario_info in "${SCENARIOS[@]}"; do
    IFS='|' read -r scenario_name scenario_command scenario_duration scenario_rounds scenario_action <<< "$scenario_info"

    # If rounds is omitted, it defaults to 1.
    if [ -z "$scenario_rounds" ]; then
        scenario_rounds=1
    fi

    scenario_command=$(append_query_params_to_url "$scenario_command" "$QUERY_PARAMS")

    echo ""
    echo "##########################################################"
    echo "SCENARIO: $scenario_name"
    echo "URL:      $scenario_command"
    echo "DURATION: $scenario_duration seconds"
    echo "ROUNDS:   $scenario_rounds"
    echo "##########################################################"

    round_smaps_median_rss=()
    round_smaps_peak_rss=()
    round_v8_median_rss=()
    round_v8_peak_rss=()
    round_status_median_rss=()
    round_status_peak_rss=()
    round_swap_median=()
    round_swap_peak=()
    round_rss_swap_median=()
    round_rss_swap_peak=()
    round_gpu_median_rss=()
    round_gpu_peak_rss=()

    for ((round=1; round<=$scenario_rounds; round++)); do
        echo "=========================================================="
        echo "Starting Round $round/$scenario_rounds"

        echo "Stopping $PACKAGE..."
        stop_app

        launch_app "$scenario_command"

        # If the process is not found, exit
        if [ -z "$PID" ]; then
              echo "Error: Process '$PACKAGE' not found."
              exit 1
        fi

        echo "Target PID: $PID"
        echo "Collecting samples for $scenario_duration seconds..."

        smaps_rss_samples=()
        v8_rss_samples=()
        status_rss_samples=()
        swap_samples=()
        rss_swap_samples=()
        gpu_rss_samples=()
        g_rss=0
        v8_rss=0
        round_start=$SECONDS
        next_heavy_sample=0

        # Pick the first profile on the "Who's watching" account picker.
        if [[ "$scenario_command" == *"#/watch"* ]]; then
            send_key_after "$PROFILE_SELECT_DELAY" DPAD_CENTER
        fi

        if [ "$scenario_action" = "scroll" ]; then
            for ((t = 0; t < scenario_duration; t++)); do
                send_key_after "$t" DPAD_RIGHT
            done
        elif [ "$scenario_action" = "playback_scroll" ]; then
            # Both presses must arrive together, the first shows the player
            # controls and the second moves focus to the shelf.
            send_key_after "$PLAYBACK_SCROLL_DOWN_AT" DPAD_DOWN DPAD_DOWN

            # Schedule a right press to every second after the scroll start
            # to keep navigating the shelf entries
            for ((t = PLAYBACK_SCROLL_RIGHT_FROM; t < scenario_duration; t++)); do
                send_key_after "$t" DPAD_RIGHT
            done
        fi

        # Using the current elapsed time instead of assuming each iteration would last one
        # second as the rdk script does because we can't still guarantee the iteration time.
        while (( SECONDS - round_start < scenario_duration )); do
            elapsed=$((SECONDS - round_start))
            if ! directory_exists /proc/$PID; then
                echo "Process $PID exited unexpectedly."
                break
            fi

            # --- smaps / smaps_rollup ---
            if [ "$SMAPS_ROLLUP_AVAILABLE" = true ]; then
                s_rss=$(adb_runas "awk '/^Rss:/ {rss+=\$2} END {printf \"%.0f\", rss}' /proc/$PID/smaps_rollup")
            else
                s_rss=$(adb_runas "awk '/^Rss:/ {rss+=\$2} END {printf \"%.0f\", rss}' /proc/$PID/smaps")
            fi

            # --- /proc/$PID/status ---
            # VmSwap is read along with VmRSS: under memory pressure the kernel swaps app pages out and that
            # lowers RSS without the app using less memory. Log RSS+Swap so we can get a better idea of the consumption.
            read -r t_rss t_swap <<< "$(adb_runas awk "'/^VmRSS:/ {r=\$2} /^VmSwap:/ {s=\$2} END {print r, s}' /proc/$PID/status 2>/dev/null" | tr -d '\r')"
            t_rss_swap=""
            if [[ "$t_rss" =~ ^[0-9]+$ ]] && [[ "$t_swap" =~ ^[0-9]+$ ]]; then
                t_rss_swap=$((t_rss + t_swap))
            fi

            # Record samples
            if [[ "$s_rss" =~ ^[0-9]+$ ]]; then smaps_rss_samples+=($s_rss); fi
            if [[ "$t_rss" =~ ^[0-9]+$ ]]; then status_rss_samples+=($t_rss); fi
            if [[ "$t_swap" =~ ^[0-9]+$ ]]; then swap_samples+=($t_swap); fi
            if [[ "$t_rss_swap" =~ ^[0-9]+$ ]]; then rss_swap_samples+=($t_rss_swap); fi

            # Parsing the full smaps (V8) and running dumpsys meminfo (GPU) are
            # time-consuming, so run them only every HEAVY_SAMPLE_INTERVAL seconds.
            if (( elapsed >= next_heavy_sample )); then
                next_heavy_sample=$((elapsed + HEAVY_SAMPLE_INTERVAL))
                # --- V8 RSS from smaps ---
                if [ "$SMAPS_AVAILABLE" = true ]; then
                    v8_rss=$(adb_runas "awk '/^[0-9a-f]+-[0-9a-f]+/ {if (tolower(\$0) ~ /v8/) is_v8=1; else is_v8=0} /^Rss:/ {if (is_v8) sum+=\$2} END {printf \"%.0f\", sum}' /proc/$PID/smaps")
                    if [[ "$v8_rss" =~ ^[0-9]+$ ]]; then v8_rss_samples+=($v8_rss); fi
                fi

                # --- GPU Memory ---
                g_rss=$(sample_gpu)
                gpu_rss_samples+=($g_rss)
            fi

            printf "[%3ds/%3ds] smaps: RSS %s MB | v8: %s MB | status: RSS %s MB, swap %s MB, RSS+swap %s MB | gpu: %s MB\n" \
                "$elapsed" "$scenario_duration" "$(kb_to_mb $s_rss)" "$(kb_to_mb $v8_rss)" "$(kb_to_mb $t_rss)" "$(kb_to_mb $t_swap)" "$(kb_to_mb $t_rss_swap)" "$(kb_to_mb $g_rss)"

            sleep $INTERVAL
        done

        # Drop the keys still pending if the round ended early (process exited).
        cancel_pending_keys

        # Calculate metrics for this round
        r_smaps_median=$(calculate_median "${smaps_rss_samples[@]}")
        r_smaps_peak=$(calculate_peak "${smaps_rss_samples[@]}")
        r_v8_median=$(calculate_median "${v8_rss_samples[@]}")
        r_v8_peak=$(calculate_peak "${v8_rss_samples[@]}")
        r_status_median=$(calculate_median "${status_rss_samples[@]}")
        r_status_peak=$(calculate_peak "${status_rss_samples[@]}")
        r_swap_median=$(calculate_median "${swap_samples[@]}")
        r_swap_peak=$(calculate_peak "${swap_samples[@]}")
        r_rss_swap_median=$(calculate_median "${rss_swap_samples[@]}")
        r_rss_swap_peak=$(calculate_peak "${rss_swap_samples[@]}")
        r_gpu_median=$(calculate_median "${gpu_rss_samples[@]}")
        r_gpu_peak=$(calculate_peak "${gpu_rss_samples[@]}")

        round_smaps_median_rss+=($r_smaps_median)
        round_smaps_peak_rss+=($r_smaps_peak)
        round_v8_median_rss+=($r_v8_median)
        round_v8_peak_rss+=($r_v8_peak)
        round_status_median_rss+=($r_status_median)
        round_status_peak_rss+=($r_status_peak)
        round_swap_median+=($r_swap_median)
        round_swap_peak+=($r_swap_peak)
        round_rss_swap_median+=($r_rss_swap_median)
        round_rss_swap_peak+=($r_rss_swap_peak)
        round_gpu_median_rss+=($r_gpu_median)
        round_gpu_peak_rss+=($r_gpu_peak)

        echo ""
        echo "Round $round Results:"
        echo "  smaps  RSS - Peak: $(kb_to_mb $r_smaps_peak) MB, Median: $(kb_to_mb $r_smaps_median) MB"
        echo "  v8     RSS - Peak: $(kb_to_mb $r_v8_peak) MB, Median: $(kb_to_mb $r_v8_median) MB"
        echo "  status RSS - Peak: $(kb_to_mb $r_status_peak) MB, Median: $(kb_to_mb $r_status_median) MB"
        echo "  swap       - Peak: $(kb_to_mb $r_swap_peak) MB, Median: $(kb_to_mb $r_swap_median) MB"
        echo "  RSS+swap   - Peak: $(kb_to_mb $r_rss_swap_peak) MB, Median: $(kb_to_mb $r_rss_swap_median) MB"
        echo "  gpu    MEM - Peak: $(kb_to_mb $r_gpu_peak) MB, Median: $(kb_to_mb $r_gpu_median) MB"

        echo "Stopping $PACKAGE to end the round..."
        stop_app

        sleep 5 # Cool down
    done

    # Calculate averages for this scenario
    avg_s_med=$(calculate_average "${round_smaps_median_rss[@]}")
    avg_s_peak=$(calculate_average "${round_smaps_peak_rss[@]}")
    avg_v_med=$(calculate_average "${round_v8_median_rss[@]}")
    avg_v_peak=$(calculate_average "${round_v8_peak_rss[@]}")
    avg_t_med=$(calculate_average "${round_status_median_rss[@]}")
    avg_t_peak=$(calculate_average "${round_status_peak_rss[@]}")
    avg_sw_med=$(calculate_average "${round_swap_median[@]}")
    avg_sw_peak=$(calculate_average "${round_swap_peak[@]}")
    avg_rs_med=$(calculate_average "${round_rss_swap_median[@]}")
    avg_rs_peak=$(calculate_average "${round_rss_swap_peak[@]}")
    avg_g_med=$(calculate_average "${round_gpu_median_rss[@]}")
    avg_g_peak=$(calculate_average "${round_gpu_peak_rss[@]}")

    # Store for final report
    scenario_names_ordered+=("$scenario_name")
    scenario_rounds_ordered+=("$scenario_rounds")
    scenario_data_ordered+=("smaps_median:$avg_s_med;smaps_peak:$avg_s_peak;v8_median:$avg_v_med;v8_peak:$avg_v_peak;status_median:$avg_t_med;status_peak:$avg_t_peak;gpu_median:$avg_g_med;gpu_peak:$avg_g_peak;swap_median:$avg_sw_med;swap_peak:$avg_sw_peak;rss_swap_median:$avg_rs_med;rss_swap_peak:$avg_rs_peak")
done

{
echo ""
echo "=========================================================="
echo "FINAL TEST REPORT"
echo "=========================================================="

for ((i=0; i<${#scenario_names_ordered[@]}; i++)); do
    scenario_name="${scenario_names_ordered[$i]}"
    scenario_rounds="${scenario_rounds_ordered[$i]}"
    report_data="${scenario_data_ordered[$i]}"

    # Extract values from report_data string using awk for BusyBox compatibility
    avg_s_med=$(echo "$report_data" | awk -F'[;:]' '{print $2}')
    avg_s_peak=$(echo "$report_data" | awk -F'[;:]' '{print $4}')
    avg_v_med=$(echo "$report_data" | awk -F'[;:]' '{print $6}')
    avg_v_peak=$(echo "$report_data" | awk -F'[;:]' '{print $8}')
    avg_t_med=$(echo "$report_data" | awk -F'[;:]' '{print $10}')
    avg_t_peak=$(echo "$report_data" | awk -F'[;:]' '{print $12}')
    avg_sw_med=$(echo "$report_data" | awk -F'[;:]' '{print $18}')
    avg_sw_peak=$(echo "$report_data" | awk -F'[;:]' '{print $20}')
    avg_rs_med=$(echo "$report_data" | awk -F'[;:]' '{print $22}')
    avg_rs_peak=$(echo "$report_data" | awk -F'[;:]' '{print $24}')
    avg_g_med=$(echo "$report_data" | awk -F'[;:]' '{print $14}')
    avg_g_peak=$(echo "$report_data" | awk -F'[;:]' '{print $16}')

    echo "Scenario: $scenario_name ($scenario_rounds rounds)"
    printf "  Source: smaps\n"
    printf "    Average Median RSS: %s MB\n" "$(kb_to_mb $avg_s_med)"
    printf "    Average Peak RSS:   %s MB\n" "$(kb_to_mb $avg_s_peak)"
    printf "  Source: v8\n"
    printf "    Average Median RSS: %s MB\n" "$(kb_to_mb $avg_v_med)"
    printf "    Average Peak RSS:   %s MB\n" "$(kb_to_mb $avg_v_peak)"
    printf "  Source: status\n"
    printf "    Average Median RSS: %s MB\n" "$(kb_to_mb $avg_t_med)"
    printf "    Average Peak RSS:   %s MB\n" "$(kb_to_mb $avg_t_peak)"
    printf "  Source: status swap (VmSwap)\n"
    printf "    Average Median:     %s MB\n" "$(kb_to_mb $avg_sw_med)"
    printf "    Average Peak:       %s MB\n" "$(kb_to_mb $avg_sw_peak)"
    printf "  Source: status RSS+swap\n"
    printf "    Average Median:     %s MB\n" "$(kb_to_mb $avg_rs_med)"
    printf "    Average Peak:       %s MB\n" "$(kb_to_mb $avg_rs_peak)"
    printf "  Source: gpu\n"
    printf "    Average Median RSS: %s MB\n" "$(kb_to_mb $avg_g_med)"
    printf "    Average Peak RSS:   %s MB\n" "$(kb_to_mb $avg_g_peak)"
    echo "----------------------------------------------------------"
done
echo "=========================================================="
} | tee -a "$OUTPUT_FILE"
echo "All results saved to $OUTPUT_FILE"
