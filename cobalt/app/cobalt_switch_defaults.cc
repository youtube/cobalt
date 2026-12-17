// Copyright 2025 The Cobalt Authors. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "cobalt/app/cobalt_switch_defaults.h"

#include <algorithm>
#include <string>
#include <string_view>

#include "base/base_switches.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/logging.h"
#include "base/strings/strcat.h"
#include "build/buildflag.h"
#include "cobalt/shell/common/shell_switches.h"
#include "content/public/common/content_switches.h"
#include "third_party/blink/public/common/switches.h"

#if BUILDFLAG(IS_ANDROID)
#include "base/features.h"
#include "base/strings/string_split.h"
#include "cobalt/browser/features.h"
#include "gpu/config/gpu_finch_features.h"
#include "media/base/media_switches.h"
#endif

namespace {

constexpr base::CommandLine::StringViewType kDefaultSwitchPrefix = "--";
constexpr base::CommandLine::CharType kSwitchValueSeparator[] =
    FILE_PATH_LITERAL("=");

void MergeFeatures(base::CommandLine* cmd_line,
                   std::string_view switch_name,
                   const base::CommandLine::SwitchMap& switch_defaults,
                   bool prepend_defaults = false) {
  if (!cmd_line->HasSwitch(switch_name)) {
    return;
  }
  std::string features = cmd_line->GetSwitchValueASCII(switch_name);
  const auto old_value = switch_defaults.find(switch_name);
  if (old_value != switch_defaults.end() && !old_value->second.empty()) {
    if (features.empty()) {
      features = old_value->second;
    } else if (prepend_defaults) {
      features = base::StrCat({old_value->second, ",", features});
    } else {
      base::StrAppend(&features, {",", old_value->second});
    }
    cmd_line->AppendSwitchASCII(switch_name, features);
  }
}

#if BUILDFLAG(IS_ANDROID)
bool FeatureListContains(std::string_view list, std::string_view feature_name) {
  for (std::string_view token : base::SplitStringPiece(
           list, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (!token.empty() && token.front() == '*') {
      token.remove_prefix(1);
    }
    const size_t sep = token.find_first_of(":</");
    if (sep != std::string_view::npos) {
      token = token.substr(0, sep);
    }
    if (token == feature_name) {
      return true;
    }
  }
  return false;
}

// Returns the trigger source if Android TV multi-process mode should be
// enabled, or nullptr if single-process mode should be kept.
const char* GetAndroidMultiProcessTrigger(const base::CommandLine& cmd_line) {
  // Explicit --single-process always wins.
  if (cmd_line.HasSwitch(::switches::kSingleProcess)) {
    return nullptr;
  }
  const std::string_view mp_feature =
      cobalt::features::kCobaltAndroidMultiProcess.name;
  const std::string disable_features =
      cmd_line.GetSwitchValueASCII(::switches::kDisableFeatures);
  // Explicit --disable-features=CobaltAndroidMultiProcess overrides both
  // --cobalt-multi-process (including CachedFlag carry-over) and
  // --enable-features so control arms cannot bleed over from a prior run.
  if (FeatureListContains(disable_features, mp_feature)) {
    return nullptr;
  }
  if (cmd_line.HasSwitch(cobalt::switches::kCobaltMultiProcess)) {
    return "--cobalt-multi-process (CLI or CachedFlag)";
  }
  const std::string enable_features =
      cmd_line.GetSwitchValueASCII(::switches::kEnableFeatures);
  if (FeatureListContains(enable_features, mp_feature)) {
    return "--enable-features=CobaltAndroidMultiProcess";
  }
  return nullptr;
}
#endif

}  // namespace

namespace cobalt {

// static
void CommandLinePreprocessor::ApplyDefaults(base::CommandLine* cmd_line) {
  CHECK(cmd_line);

#if BUILDFLAG(IS_ANDROID)
  const char* android_multi_process_trigger =
      GetAndroidMultiProcessTrigger(*cmd_line);
  const bool enable_android_multi_process =
      android_multi_process_trigger != nullptr;
  if (enable_android_multi_process) {
    LOG(INFO) << "Android TV multi-process mode enabled via "
              << android_multi_process_trigger
              << " (omitting --single-process, enabling --in-process-gpu)";
  }
#endif

  // Toggle-switch defaults are just turned on by default.
  for (const auto& cobalt_switch : GetCobaltToggleSwitches()) {
#if BUILDFLAG(IS_ANDROID)
    if (enable_android_multi_process &&
        std::string_view(cobalt_switch) == ::switches::kSingleProcess) {
      continue;
    }
#endif
    cmd_line->AppendSwitch(cobalt_switch);
  }

  const auto& cobalt_param_switch_defaults = GetCobaltParamSwitchDefaults();

  // Handle special-case switches with parameters, such as:
  // * Duplicate switches with arguments.
  // * Inconsistent settings across related switches.

  // Merge feature and V8 flag lists with their defaults so that
  // caller/experiment overrides (e.g. JavaSwitches) always take precedence over
  // Cobalt defaults:
  // - --enable-features / --disable-features / --enable-blink-features:
  //   [Existing],[Defaults]
  //   base::FeatureList::RegisterOverride is first-wins (ignores duplicate
  //   keys), so defaults are appended after existing flags
  //   (prepend_defaults = false).
  MergeFeatures(cmd_line, ::switches::kDisableFeatures,
                cobalt_param_switch_defaults);
  MergeFeatures(cmd_line, ::switches::kEnableFeatures,
                cobalt_param_switch_defaults);

  MergeFeatures(cmd_line, ::switches::kEnableBlinkFeatures,
                cobalt_param_switch_defaults);

  // - --js-flags: [Defaults],[Existing]
  //   V8's flag parser (SetFlagsFromString) is last-wins (overwrites on each
  //   assignment), so defaults are prepended before existing flags
  //   (prepend_defaults = true).
  MergeFeatures(cmd_line, blink::switches::kJavaScriptFlags,
                cobalt_param_switch_defaults, /*prepend_defaults=*/true);

  // Override kContentShellHostWindowSize if the user sets kWindowSize.
  if (cmd_line->HasSwitch(switches::kWindowSize)) {
    std::string window_size =
        cmd_line->GetSwitchValueASCII(switches::kWindowSize);
    std::replace(window_size.begin(), window_size.end(), ',', 'x');
    cmd_line->AppendSwitchASCII(::switches::kContentShellHostWindowSize,
                                window_size);
  }

  // Any remaining parameter switches are set to their defaults.
  for (const auto& iter : cobalt_param_switch_defaults) {
    const auto& switch_key = iter.first;
    const auto& switch_val = iter.second;
    if (!cmd_line->HasSwitch(iter.first)) {
      cmd_line->AppendSwitchNative(switch_key, switch_val);
    }
  }

#if BUILDFLAG(IS_ANDROID)
  if (enable_android_multi_process) {
    cmd_line->AppendSwitch(::switches::kInProcessGPU);
    // Force-disable single-process-only raw-pointer GPU and media shortcuts so
    // the out-of-process renderer uses standard serialized IPC.
    const std::string forced_disables = base::StrCat({
        ::features::kCobaltInProcessDirectRaster.name,
        ",",
        base::features::kCobaltInProcessImageTransferCache.name,
        ",",
        media::kCobaltBypassMojoForMedia.name,
    });
    const std::string existing_disables =
        cmd_line->GetSwitchValueASCII(::switches::kDisableFeatures);
    cmd_line->AppendSwitchASCII(
        ::switches::kDisableFeatures,
        existing_disables.empty()
            ? forced_disables
            : base::StrCat({forced_disables, ",", existing_disables}));
  }
#endif
}

CommandLinePreprocessor::CommandLinePreprocessor(int argc,
                                                 const char* const* argv)
    : CommandLinePreprocessor(base::CommandLine(argc, argv)) {}

CommandLinePreprocessor::CommandLinePreprocessor(
    const base::CommandLine& command_line)
    : cmd_line_(command_line) {
  ApplyDefaults(&cmd_line_);

  // Fix any remaining conflicts with the initial URL.
  const auto initial_url = switches::GetInitialURL(cmd_line_);

  // Collect all non-switch arguments.
  const auto nonswitch_args = cmd_line_.GetArgs();

  if (nonswitch_args.empty()) {
    startup_url_ = initial_url;
  } else {
    const auto& first_arg = nonswitch_args.front();
    if (first_arg != initial_url) {
      LOG(INFO) << "First argument differs from initial URL: \"" << first_arg
                << "\" vs. \"" << initial_url << "\"";
      // Always prefer the first argument.
      // The warning indicates that `--url` will be ignored.
      LOG(WARNING) << "Overriding initial URL with first argument";
      cmd_line_.AppendSwitchNative(cobalt::switches::kInitialURL, first_arg);
    }
    startup_url_ = first_arg;
  }
  CHECK(!startup_url_.empty());
}

const base::CommandLine::StringVector CommandLinePreprocessor::argv() const {
  // Reconstruct as well formatted string: PROGRAM [SWITCHES...] [ARGS...]
  base::CommandLine::StringVector out_argv;
  out_argv.push_back(cmd_line_.GetProgram().value());

  for (const auto& switch_arg : cmd_line_.GetSwitches()) {
    const auto& key = switch_arg.first;
    const auto& value = switch_arg.second;
    const std::string switch_str =
        value.empty() ? base::StrCat({kDefaultSwitchPrefix, key})
                      : base::StrCat({kDefaultSwitchPrefix, key,
                                      kSwitchValueSeparator, value});
    out_argv.push_back(switch_str);
  }

  // Only forward the desired startup URL argument to Cobalt.
  // Note: this is also duplicated in the --url argument.
  out_argv.push_back(startup_url_);

  return out_argv;
}

}  // namespace cobalt
