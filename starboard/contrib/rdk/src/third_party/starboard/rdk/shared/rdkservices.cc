//
// Copyright 2020 Comcast Cable Communications Management, LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// SPDX-License-Identifier: Apache-2.0

#ifndef MODULE_NAME
#define MODULE_NAME CobaltRDKServices
#endif

#include "third_party/starboard/rdk/shared/rdkservices.h"

#include <atomic>
#include <chrono>
#include <string>
#include <cstring>
#include <algorithm>
#include <memory>
#include <mutex>

#include <websocket/JSONRPCLink.h>

#include <interfaces/json/JsonData_HDRProperties.h>
#include <interfaces/json/JsonData_PlayerProperties.h>

#ifdef HAS_SECURITY_AGENT
#include <securityagent/securityagent.h>
#endif

#include "starboard/audio_sink.h"
#include "starboard/event.h"
#include "starboard/media.h"
#include "starboard/common/once.h"
#include "starboard/common/media.h"
#include "starboard/extension/accessibility.h"
#include "starboard/common/file.h"
#include "starboard/shared/starboard/media/mime_supportability_cache.h"

#include "third_party/starboard/rdk/shared/accessibility_data.h"
#include "third_party/starboard/rdk/shared/log_override.h"
#include "third_party/starboard/rdk/shared/application_rdk.h"
#include "third_party/starboard/rdk/shared/player/player_internal.h"
#include "third_party/starboard/rdk/shared/time_constants.h"

MODULE_NAME_DECLARATION(BUILD_REFERENCE);

using namespace WPEFramework;

namespace third_party {
namespace starboard {
namespace rdk {
namespace shared {

using ::starboard::ApplicationRdk;
using ::starboard::ScopedFile;
using ::starboard::AudioConfigurationChanged;
using ::starboard::GetMediaAudioConnectorName;
using ::starboard::MimeSupportabilityCache;

namespace {

const uint32_t kDefaultTimeoutMs = 100;
const char kDisplayInfoCallsign[] = "DisplayInfo.1";
const char kPlayerInfoCallsign[] = "PlayerInfo.1";
const char kNetworkCallsign[] = "org.rdk.Network.1";
const char kTTSCallsign[] = "org.rdk.TextToSpeech.1";
const char kAuthServiceCallsign[] = "org.rdk.AuthService.1";
const char kUserSetingsCallsign[] = "org.rdk.UserSettings.1";
const char kUserPreferencesCallsign[] = "org.rdk.UserPreferences.1";
const char kDeviceInfoCallsign[] = "DeviceInfo.1";
const char kBluetoothCallsign[] = "org.rdk.Bluetooth.1";
const char kSystemCallsign[] = "org.rdk.System.1";

const char kAuthServiceExperienceFile[] = "/opt/www/authService/experience.dat";

const uint32_t kPriviligedRequestErrorCode = -32604U;

class ServiceLink {
  std::unique_ptr<JSONRPC::LinkType<Core::JSON::IElement>> link_;
  std::string callsign_;

#ifdef HAS_SECURITY_AGENT
  static Core::OptionalType<std::string> getToken() {
    if (getenv("THUNDER_SECURITY_OFF") != nullptr)
      return { };

    const uint32_t kMaxBufferSize = 2 * 1024;
    const std::string payload = "https://www.youtube.com";

    Core::OptionalType<std::string> token;
    std::vector<uint8_t> buffer;
    buffer.resize(kMaxBufferSize);

    for(int i = 0; i < 5; ++i) {
      uint32_t inputLen = std::min(kMaxBufferSize, payload.length());
      ::memcpy (buffer.data(), payload.c_str(), inputLen);

      int outputLen = GetToken(kMaxBufferSize, inputLen, buffer.data());
      SB_DCHECK(outputLen != 0);

      if (outputLen > 0) {
        token = std::string(reinterpret_cast<const char*>(buffer.data()), outputLen);
        break;
      }
      else if (outputLen < 0) {
        uint32_t rc = -outputLen;
        if (rc == Core::ERROR_TIMEDOUT && i < 5) {
          SB_LOG(ERROR) << "Failed to get token, trying again. rc = " << rc << " ( " << Core::ErrorToString(rc) << " )";
          continue;
        }
        SB_LOG(ERROR) << "Failed to get token, give up. rc = " << rc << " ( " << Core::ErrorToString(rc) << " )";
      }
      break;
    }
    return token;
  }
#endif

  static std::string buildQuery() {
    std::string query;
#ifdef HAS_SECURITY_AGENT
    static const auto token = getToken();
    if (token.IsSet() && !token.Value().empty())
      query = "token=" + token.Value();
#endif
    return query;
  }

public:
  static bool enableEnvOverrides() {
    static bool enable_env_overrides = ([]() {
      std::string envValue;
      if ((Core::SystemInfo::GetEnvironment("COBALT_ENABLE_OVERRIDES", envValue) == true) && (envValue.empty() == false)) {
        return envValue.compare("1") == 0 || envValue.compare("true") == 0;
      }
      return false;
    })();
    return enable_env_overrides;
  }

  ServiceLink(const std::string callsign) : callsign_(callsign) {
  }

  template <typename PARAMETERS>
  uint32_t Get(const uint32_t waitTime, const string& method, PARAMETERS& sendObject) {
    if (enableEnvOverrides()) {
      std::string envValue;
      std::string envName = Core::JSONRPC::Message::Callsign(callsign_) + "_" + method;
      envName.erase(std::remove(envName.begin(), envName.end(), '.'), envName.end());
      if (Core::SystemInfo::GetEnvironment(envName, envValue) == true) {
        return sendObject.FromString(envValue) ? Core::ERROR_NONE : Core::ERROR_GENERAL;
      }
    }
    if (!EnsureLink())
      return Core::ERROR_UNAVAILABLE;
    return link_->template Get<PARAMETERS>(waitTime, method, sendObject);
  }

  template <typename PARAMETERS, typename HANDLER, typename REALOBJECT>
  uint32_t Dispatch(const uint32_t waitTime, const string& method, const PARAMETERS& parameters, const HANDLER& callback, REALOBJECT* objectPtr) {
    if (!EnsureLink())
      return Core::ERROR_UNAVAILABLE;
    return link_->template Dispatch<PARAMETERS, HANDLER, REALOBJECT>(waitTime, method, parameters, callback, objectPtr);
  }

  template <typename HANDLER, typename REALOBJECT>
  uint32_t Dispatch(const uint32_t waitTime, const string& method, const HANDLER& callback, REALOBJECT* objectPtr) {
    if (!EnsureLink())
      return Core::ERROR_UNAVAILABLE;
    return link_->template Dispatch<void, HANDLER, REALOBJECT>(waitTime, method, callback, objectPtr);
  }

  template <typename INBOUND, typename METHOD, typename REALOBJECT>
  uint32_t Subscribe(const uint32_t waitTime, const string& eventName, const METHOD& method, REALOBJECT* objectPtr) {
    if (!EnsureLink())
      return enableEnvOverrides() ? Core::ERROR_NONE : Core::ERROR_UNAVAILABLE;
    return link_->template Subscribe<INBOUND, METHOD, REALOBJECT>(waitTime, eventName, method, objectPtr);
  }

  void Unsubscribe(const uint32_t waitTime, const string& eventName) {
    if (!link_)
      return;
    return link_->Unsubscribe(waitTime, eventName);
  }

  void Teardown() {
    link_.reset();
  }

  bool EnsureLink() {
    if (!link_) {
      static const bool kHasThunderAccessEnv = (getenv("THUNDER_ACCESS") != nullptr);
      if (kHasThunderAccessEnv)
        link_.reset(new JSONRPC::LinkType<Core::JSON::IElement>(callsign_, nullptr, false, buildQuery()));
    }
    return !!link_;
  }
};

struct VariableTimeout {
  const uint32_t min_ms;   // milliseconds
  const uint64_t deadline; // ticks
  VariableTimeout(uint32_t min, uint32_t max)
    : min_ms(min), deadline(Core::Time::Now().Ticks() + max * Core::Time::TicksPerMillisecond) {
  }
  uint32_t value() const {
    auto now = Core::Time::Now().Ticks();
    return (now < deadline)
      ? std::max(static_cast<uint32_t>((deadline - now) / Core::Time::TicksPerMillisecond), min_ms)
      : min_ms;
  }
};

struct AccessibilityImpl {
private:
  mutable std::mutex mutex_;
  SbAccessibilityDisplaySettings display_settings_ { };
  SbAccessibilityCaptionSettings caption_settings_ { };
  bool is_voice_guidance_enabled_ { false };

public:
  AccessibilityImpl() {
    memset(&display_settings_, 0, sizeof(display_settings_));
    memset(&caption_settings_, 0, sizeof(caption_settings_));

    display_settings_.has_high_contrast_text_setting = true;
    caption_settings_.supports_is_enabled = true;

    if (ServiceLink::enableEnvOverrides()) {
      std::string envValue;
      if (Core::SystemInfo::GetEnvironment("AccessibilitySettings_json", envValue) == true) {
        SetSettings(envValue, false);

        std::string test;
        bool r = GetSettings(test);
        SB_LOG(INFO) << "Initialized from 'AccessibilitySettings_json',"
                     << " env variable json: '" << envValue << "',"
                     << " conversion result: " << r << ","
                     << " accessibility setting json: '" << test << "'";
      }
    }
  }

  void SetSettings(const std::string& json, bool notify_app) {
    SB_LOG(INFO) << "Updating accessibility settings: " << json;

    JsonData::Accessibility::AccessibilityData settings;
    Core::OptionalType<Core::JSON::Error> error;
    if ( !settings.FromString(json, error) ) {
      SB_LOG(ERROR) << "Failed to parse accessibility settings, error: "
                    << (error.IsSet() ? Core::JSON::ErrorDisplayMessage(error.Value()): "Unknown");
      return;
    }

    std::lock_guard lock(mutex_);

    bool was_cc_enabled = caption_settings_.is_enabled;
    bool was_highcontrast_enabled = display_settings_.is_high_contrast_text_enabled;

    memset(&display_settings_, 0, sizeof(display_settings_));
    memset(&caption_settings_, 0, sizeof(caption_settings_));

    const auto& cc = settings.ClosedCaptions;

    caption_settings_.supports_is_enabled = true;
    caption_settings_.supports_set_enabled = false;
    caption_settings_.is_enabled = cc.IsEnabled.Value();

    if (cc.BackgroundColor.IsSet()) {
      caption_settings_.background_color = cc.BackgroundColor.Value();
      caption_settings_.background_color_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.BackgroundOpacity.IsSet()) {
      caption_settings_.background_opacity = cc.BackgroundOpacity.Value();
      caption_settings_.background_opacity_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.CharacterEdgeStyle.IsSet()) {
      caption_settings_.character_edge_style = cc.CharacterEdgeStyle.Value();
      caption_settings_.character_edge_style_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.FontColor.IsSet()) {
      caption_settings_.font_color = cc.FontColor.Value();
      caption_settings_.font_color_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.FontFamily.IsSet()) {
      caption_settings_.font_family = cc.FontFamily.Value();
      caption_settings_.font_family_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.FontOpacity.IsSet()) {
      caption_settings_.font_opacity = cc.FontOpacity.Value();
      caption_settings_.font_opacity_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.FontSize.IsSet()) {
      caption_settings_.font_size = cc.FontSize.Value();
      caption_settings_.font_size_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.WindowColor.IsSet()) {
      caption_settings_.window_color = cc.WindowColor.Value();
      caption_settings_.window_color_state = kSbAccessibilityCaptionStateSet;
    }
    if (cc.WindowOpacity.IsSet()) {
      caption_settings_.window_opacity = cc.WindowOpacity.Value();
      caption_settings_.window_opacity_state = kSbAccessibilityCaptionStateSet;
    }

    if (settings.TextDisplay.IsHighContrastTextEnabled.IsSet()) {
      display_settings_.has_high_contrast_text_setting = true;
      display_settings_.is_high_contrast_text_enabled =
        settings.TextDisplay.IsHighContrastTextEnabled.Value();
    }

    if (!notify_app)
      return;

    if (auto* app = ::starboard::ApplicationRdk::Get(); app != nullptr) {
      if (was_cc_enabled != caption_settings_.is_enabled)
        app->InjectAccessibilityCaptionSettingsChanged();

      if (was_highcontrast_enabled != display_settings_.is_high_contrast_text_enabled)
        app->InjectAccessibilitySettingsChanged();
    }
  }

  bool GetSettings(std::string& out_json) {
    JsonData::Accessibility::AccessibilityData settings;

    {
      std::lock_guard lock(mutex_);
      if (caption_settings_.supports_is_enabled) {
        auto& cc = settings.ClosedCaptions;
        cc.IsEnabled = caption_settings_.is_enabled;
        if (caption_settings_.background_color_state)
          cc.BackgroundColor = caption_settings_.background_color;
        if (caption_settings_.background_opacity_state)
          cc.BackgroundOpacity = caption_settings_.background_opacity;
        if (caption_settings_.character_edge_style_state)
          cc.CharacterEdgeStyle = caption_settings_.character_edge_style;
        if (caption_settings_.font_color_state)
          cc.FontColor = caption_settings_.font_color;
        if (caption_settings_.font_family_state)
          cc.FontFamily = caption_settings_.font_family;
        if (caption_settings_.font_opacity_state)
          cc.FontOpacity = caption_settings_.font_opacity;
        if (caption_settings_.font_size_state)
          cc.FontSize = caption_settings_.font_size;
        if (caption_settings_.window_color_state)
          cc.WindowColor = caption_settings_.window_color;
        if (caption_settings_.window_opacity_state)
          cc.WindowOpacity = caption_settings_.window_opacity;
      }

      if (display_settings_.has_high_contrast_text_setting)
        settings.TextDisplay.IsHighContrastTextEnabled = display_settings_.is_high_contrast_text_enabled;
    }

    return settings.ToString(out_json);
  }

  bool GetCaptionSettings(SbAccessibilityCaptionSettings& out) const {
    std::lock_guard lock(mutex_);
    memcpy(&out, &caption_settings_, sizeof(caption_settings_));
    return true;
  }

  bool GetDisplaySettings(SbAccessibilityDisplaySettings& out) const {
    std::lock_guard lock(mutex_);
    memcpy(&out, &display_settings_, sizeof(display_settings_));
    return true;
  }

  void SetCaptionEnabled(bool enabled, bool notify_on_change = true) {
    {
      std::lock_guard lock(mutex_);
      notify_on_change &= (caption_settings_.is_enabled != enabled);
      caption_settings_.is_enabled = enabled;
    }
    if (notify_on_change && ApplicationRdk::Get()) {
      SB_LOG(INFO) << "Accessibility closed caption setting changed, enabled = " << enabled;
      ApplicationRdk::Get()->InjectAccessibilityCaptionSettingsChanged();
    }
  }

  void SetHighContrastEnabled(bool enabled, bool notify_on_change = true) {
    {
      std::lock_guard lock(mutex_);
      notify_on_change &= (display_settings_.is_high_contrast_text_enabled != enabled);
      display_settings_.is_high_contrast_text_enabled = enabled;
    }
    if (notify_on_change && ApplicationRdk::Get()) {
      SB_LOG(INFO) << "Accessibility high contrast text setting changed, enabled = " << enabled;
      ApplicationRdk::Get()->InjectAccessibilitySettingsChanged();
    }
  }

  void SetVoiceGuidanceEnabled(bool enabled, bool notify_on_change = true) {
    {
      std::lock_guard lock(mutex_);
      notify_on_change &= (is_voice_guidance_enabled_ != enabled);
      is_voice_guidance_enabled_ = enabled;
    }
    if (notify_on_change && ApplicationRdk::Get()) {
      SB_LOG(INFO) << "Accessibility voice guidance setting changed, enabled = " << enabled;
      ApplicationRdk::Get()->InjectAccessibilityTextToSpeechSettingsChanged(enabled);
    }
  }

  bool GetVoiceGuidanceEnabled() const {
    std::lock_guard lock(mutex_);
    return is_voice_guidance_enabled_;
  }
};

SB_ONCE_INITIALIZE_FUNCTION(AccessibilityImpl, GetAccessibility);

struct TextToSpeechImpl {
private:
  std::atomic_bool is_enabled_ { false };
  std::atomic_bool needs_refresh_ { true };
  std::atomic_bool did_subscribe_ { false };
  int64_t speech_id_ { -1 };
  int32_t speech_request_num_ { 0 };
  ServiceLink tts_link_ { kTTSCallsign };
  std::mutex mutex_;
  std::condition_variable condition_;
  std::string client_id_;

  struct IsTTSEnabledInfo : public Core::JSON::Container {
    IsTTSEnabledInfo()
      : Core::JSON::Container() {
      Add(_T("isenabled"), &IsEnabled);
    }
    IsTTSEnabledInfo(const IsTTSEnabledInfo&) = delete;
    IsTTSEnabledInfo& operator=(const IsTTSEnabledInfo&) = delete;

    Core::JSON::Boolean IsEnabled;
  };

  struct SpeakResult : public Core::JSON::Container {
    SpeakResult()
      : Core::JSON::Container()
      , SpeechId(-1) {
      Add(_T("speechid"), &SpeechId);
    }
    SpeakResult(const SpeakResult&) = delete;
    SpeakResult& operator=(const SpeakResult&) = delete;

    Core::JSON::DecSInt64 SpeechId;
  };

  struct StateInfo : public Core::JSON::Container {
    StateInfo()
      : Core::JSON::Container()
      , State(false) {
      Add(_T("state"), &State);
    }
    StateInfo(const StateInfo& other)
      : Core::JSON::Container()
      , State(other.State) {
      Add(_T("state"), &State);
    }
    StateInfo& operator=(const StateInfo&) = delete;

    Core::JSON::Boolean State;
  };

  void OnCancelResult(const Core::JSON::String&, const Core::JSONRPC::Error*) {
  }

  void OnStateChanged(const StateInfo& info) {
    is_enabled_.store( info.State.Value() );
    GetAccessibility()->SetVoiceGuidanceEnabled( info.State.Value() );
  }

  void OnSpeakResult(const SpeakResult& result, const Core::JSONRPC::Error* err) {
    std::lock_guard lock(mutex_);
    if (err) {
      SB_LOG(ERROR)
          << "TTS speak request failed. Error code: "
          << err->Code.Value()
          << " message: "
          << err->Text.Value();
      speech_id_ = -1;
    }
    else {
      speech_id_ = result.SpeechId;
    }
    --speech_request_num_;
    condition_.notify_all();
  }

public:
  TextToSpeechImpl() = default;

  void Speak(const std::string &text) {
    if (!IsEnabled())
      return;

    JsonObject params;
    params.Set(_T("text"), text);
    params.Set(_T("callsign"), client_id_ );

    uint64_t rc = tts_link_.Dispatch(kDefaultTimeoutMs, "speak", params, &TextToSpeechImpl::OnSpeakResult, this);
    if (Core::ERROR_NONE == rc) {
      std::lock_guard lock(mutex_);
      ++speech_request_num_;
    }
  }

  void Cancel() {
    int64_t speechId = -1;

    {
      std::unique_lock lock(mutex_);
      if (speech_request_num_ != 0) {
        if (condition_.wait_for(lock, std::chrono::microseconds(kSbTimeMillisecond)) == std::cv_status::timeout || speech_request_num_ != 0)
          return;
      }
      speechId = std::exchange(speech_id_, -1);
    }

    if (speechId < 0)
      return;

    JsonObject params;
    params.Set(_T("speechid"), speechId);

    tts_link_.Dispatch(kDefaultTimeoutMs, "cancel", params, &TextToSpeechImpl::OnCancelResult, this);
  }

  bool IsEnabled() {
    Refresh();
    return is_enabled_.load() || GetAccessibility()->GetVoiceGuidanceEnabled();
  }

  bool IsAvailable() {
    return true;
  }

  void Refresh() {
    if (!needs_refresh_.load())
      return;

    uint32_t rc;
    if (!did_subscribe_.load()) {
      bool old_val = did_subscribe_.exchange(true);
      if (old_val == false) {
        rc = tts_link_.Subscribe<StateInfo>(kDefaultTimeoutMs, "onttsstatechanged", &TextToSpeechImpl::OnStateChanged, this);
        if (Core::ERROR_UNAVAILABLE == rc || kPriviligedRequestErrorCode == rc) {
          needs_refresh_.store(false);
          SB_LOG(ERROR) << "Failed to subscribe to '" << kTTSCallsign
                        << ".onstatechanged' event, rc=" << rc
                        << " ( " << Core::ErrorToString(rc) << " )";
          return;
        }
        if (Core::ERROR_NONE != rc && Core::ERROR_DUPLICATE_KEY != rc) {
          did_subscribe_.store(false);
          SB_LOG(ERROR) << "Failed to subscribe to '" << kTTSCallsign
                        << ".onstatechanged' event, rc=" << rc
                        << " ( " << Core::ErrorToString(rc) << " )."
                        << " Going to try again next time.";
          return;
        }
      }
    }

    IsTTSEnabledInfo info;
    rc = tts_link_.Get(kDefaultTimeoutMs, "isttsenabled", info);
    if (Core::ERROR_NONE == rc) {
      is_enabled_.store( info.IsEnabled.Value() );
    }
    if (Core::SystemInfo::GetEnvironment(_T("CLIENT_IDENTIFIER"), client_id_) == true) {
      std::string::size_type pos = client_id_.find(',');
      if (pos != std::string::npos)
        client_id_.erase(pos, std::string::npos);
    } else {
      client_id_ = "Cobalt";
    }

    needs_refresh_.store(false);
  }

  void Teardown() {
    if (did_subscribe_.load()) {
      tts_link_.Unsubscribe(kDefaultTimeoutMs, "onttsstatechanged");
      did_subscribe_.store(false);
    }
    tts_link_.Teardown();
    needs_refresh_.store(true);
    is_enabled_.store(false);
  }
};

SB_ONCE_INITIALIZE_FUNCTION(TextToSpeechImpl, GetTextToSpeech);

struct AuthServiceImpl {
  bool IsAvailable() const {
    return is_available_;
  }

  bool GetExperience(std::string &out) {
    if (!IsAvailable())
      return false;

    std::lock_guard lock(mutex_);
    if (!experience_.empty()) {
      out = experience_;
      return true;
    }

    JsonObject data;
    uint32_t rc = ServiceLink(kAuthServiceCallsign)
      .Get(kDefaultTimeoutMs, "getExperience", data);
    if (Core::ERROR_NONE == rc && data.Get("success").Boolean()) {
      experience_ = data.Get("experience").Value();
      out = experience_;
      return true;
    }

    // Try to read directly from file
    ScopedFile file(kAuthServiceExperienceFile, O_RDONLY);
    if ( file.IsValid() ) {
      const int kBufferSize = 128;
      char buffer[kBufferSize];
      int bytes_read = file.ReadAll(buffer, kBufferSize);
      bytes_read = std::min(bytes_read, kBufferSize - 1);
      buffer[bytes_read] = '\0';
      experience_.assign(buffer);
      out = experience_;
      return true;
    }

    is_available_ = false;
    return false;
  }

private:
  std::mutex mutex_;
  bool is_available_ { true };
  std::string experience_;
};

SB_ONCE_INITIALIZE_FUNCTION(AuthServiceImpl, GetAuthService);

struct ResolutionInfo {
  ResolutionInfo() {}
  ResolutionInfo(int32_t w, int32_t h)
    : Width(w), Height(h) {}
  int32_t Width { 1920 };
  int32_t Height { 1080 };
};

enum HdrCaps : uint8_t {
  kHdrNone        = 0u,
  kHdr10          = (1u << 0),
  kHdr10Plus      = (1u << 1),
  kHdrHlg         = (1u << 2),
  kHdrDolbyVision = (1u << 3),
  kHdrTechnicolor = (1u << 4),
};

struct DisplayInfoImpl {
  ResolutionInfo GetResolution() {
    Refresh();
    return resolution_info_;
  }
  uint32_t GetHDRCaps() {
    Refresh();
    return hdr_caps_;
  }
  float GetDiagonalSizeInInches() {
    Refresh();
    return diagonal_size_in_inches_;
  }
  void Teardown() {
    if (did_subscribe_.load()) {
      display_info_.Unsubscribe(kDefaultTimeoutMs, "updated");
      did_subscribe_.store(false);
    }
    display_info_.Teardown();
    needs_refresh_.store(true);
  }

private:
  void Refresh();
  void OnUpdated(const Core::JSON::String&);
  void ForceNeedsRefresh() {  needs_refresh_.store(true); }

  ServiceLink display_info_ { kDisplayInfoCallsign };
  ResolutionInfo resolution_info_ { };
  uint32_t hdr_caps_ { HdrCaps::kHdrNone };
  float diagonal_size_in_inches_ { 0.f };
  std::atomic_bool needs_refresh_ { true };
  std::atomic_bool did_subscribe_ { false };
};

SB_ONCE_INITIALIZE_FUNCTION(DisplayInfoImpl, GetDisplayInfo);

void DisplayInfoImpl::Refresh() {
  if (!needs_refresh_.load())
    return;

  VariableTimeout timeout(kDefaultTimeoutMs, 1000);
  uint32_t rc;

  if (!did_subscribe_.load()) {
    bool old_val = did_subscribe_.exchange(true);
    if (old_val == false) {
      rc = display_info_.Subscribe<Core::JSON::String>(timeout.value(), "updated", &DisplayInfoImpl::OnUpdated, this);
      if (Core::ERROR_UNAVAILABLE == rc || kPriviligedRequestErrorCode == rc) {
        needs_refresh_.store(false);
        SB_LOG(ERROR) << "Failed to subscribe to '" << kDisplayInfoCallsign
                      << ".updated' event, rc=" << rc
                      << " ( " << Core::ErrorToString(rc) << " )";
        return;
      }
      if (Core::ERROR_NONE != rc && Core::ERROR_DUPLICATE_KEY != rc) {
        did_subscribe_.store(false);
        SB_LOG(ERROR) << "Failed to subscribe to '" << kDisplayInfoCallsign
                      << ".updated' event, rc=" << rc
                      << " ( " << Core::ErrorToString(rc) << " )."
                      << " Going to try again next time.";
        return;
      }
    }
  }

  bool needs_refresh = false;

  Core::JSON::String resolution;
  rc = ServiceLink(kPlayerInfoCallsign).Get(timeout.value(), "resolution", resolution);
  if (Core::ERROR_NONE == rc && resolution.IsSet()) {
    if (resolution.Value().find("Resolution2160") != std::string::npos) {
      resolution_info_ = ResolutionInfo { 3840 , 2160 };
    } else {
      resolution_info_ = ResolutionInfo { 1920 , 1080 };
    }
  } else {
    needs_refresh |= (Core::ERROR_ASYNC_FAILED == rc || Core::ERROR_TIMEDOUT  == rc);
    resolution_info_ = ResolutionInfo { 1920 , 1080 };
    SB_LOG(ERROR) << "Failed to get 'resolution', rc=" << rc << " ( " << Core::ErrorToString(rc) << " )";
  }

  Core::JSON::DecUInt16 widthincentimeters, heightincentimeters;
  rc = display_info_.Get(timeout.value(), "widthincentimeters", widthincentimeters);
  if (Core::ERROR_NONE != rc) {
    needs_refresh |= (Core::ERROR_ASYNC_FAILED == rc);
    widthincentimeters.Clear();
    SB_LOG(ERROR) << "Failed to get 'DisplayInfo.widthincentimeters', rc=" << rc << " ( " << Core::ErrorToString(rc) << " )";
  }

  rc = display_info_.Get(timeout.value(), "heightincentimeters", heightincentimeters);
  if (Core::ERROR_NONE != rc) {
    needs_refresh |= (Core::ERROR_ASYNC_FAILED == rc);
    heightincentimeters.Clear();
    SB_LOG(ERROR) << "Failed to get 'DisplayInfo.heightincentimeters', rc=" << rc << " ( " << Core::ErrorToString(rc) << " )";
  }

  if (widthincentimeters && heightincentimeters) {
    diagonal_size_in_inches_ = sqrtf(powf(widthincentimeters, 2) + powf(heightincentimeters, 2)) / 2.54f;
  } else {
    diagonal_size_in_inches_ = 0.f;
  }

  auto detectHdrCaps = [&](const char* method)
  {
    using HdrTypes = Core::JSON::ArrayType<Core::JSON::EnumType<Exchange::IHDRProperties::HDRType>>;

    HdrTypes types;

    uint32_t rc = display_info_.Get(timeout.value(), method, types);
    if (Core::ERROR_NONE != rc) {
      needs_refresh |= (Core::ERROR_ASYNC_FAILED == rc || Core::ERROR_TIMEDOUT  == rc);
      SB_LOG(ERROR) << "Failed to get '" << method << "', rc=" << rc << " ( " << Core::ErrorToString(rc) << " )";
      return 0u;
    }

    uint32_t result = 0u;
    auto index(types.Elements());
    while (index.Next()) {
      switch(index.Current()) {
        case Exchange::IHDRProperties::HDR_10:
          result |= HdrCaps::kHdr10;
          break;
        case Exchange::IHDRProperties::HDR_10PLUS:
          result |= HdrCaps::kHdr10Plus;
          break;
        case Exchange::IHDRProperties::HDR_HLG:
          result |= HdrCaps::kHdrHlg;
          break;
        case Exchange::IHDRProperties::HDR_DOLBYVISION:
          result |= HdrCaps::kHdrDolbyVision;
          break;
        case Exchange::IHDRProperties::HDR_TECHNICOLOR:
          result |= HdrCaps::kHdrTechnicolor;
          break;
        default:
          break;
      }
    }
    return result;
  };

  uint32_t tv_caps = detectHdrCaps("tvcapabilities");
  uint32_t stb_caps = detectHdrCaps("stbcapabilities");

  hdr_caps_ = tv_caps & stb_caps;

  needs_refresh_.store(false);

  if (needs_refresh) {
    SbEventSchedule([](void* data) {
      MimeSupportabilityCache::GetInstance()->ClearCachedMimeSupportabilities();
      GetDisplayInfo()->ForceNeedsRefresh();
    }, nullptr, kSbTimeSecond);
  }

  SB_LOG(INFO) << "Display info updated, resolution: "
               << resolution_info_.Width << 'x' << resolution_info_.Height
               << ", hdr caps: 0x" << std::hex << hdr_caps_
               << " (tvcaps: 0x"<< std::hex << tv_caps
               << ", stbcaps: 0x" << std::hex << stb_caps << ")"
               << ", diagonal size in inches: " << std::dec << diagonal_size_in_inches_;
}

void DisplayInfoImpl::OnUpdated(const Core::JSON::String&) {
  if (needs_refresh_.load() == false) {
    needs_refresh_.store(true);
    SbEventSchedule([](void* data) {
      // Clear mime cache until display info is updated
      MimeSupportabilityCache::GetInstance()->ClearCachedMimeSupportabilities();
      ApplicationRdk::Get()->DisplayInfoChanged();
    }, nullptr, 0);
  }
}

struct NetworkInfoImpl {
private:
  ServiceLink network_link_ { kNetworkCallsign };
  std::atomic_bool needs_refresh_ { true };
  std::atomic_bool did_subscribe_ { false };
  std::atomic_bool is_connected_  { false };
  std::atomic_bool is_connection_type_wireless_ { false };
  std::mutex mutex_;
  SbEventId event_id_ { kSbEventIdInvalid };

  struct InterfaceInfo : public Core::JSON::Container {
    InterfaceInfo()
      : Core::JSON::Container() {
      Init();
    }
    InterfaceInfo(const InterfaceInfo& other)
      : Core::JSON::Container()
      , InterfaceName(other.InterfaceName)
      , IsConnected(other.IsConnected)  {
      Init();
    }
    InterfaceInfo& operator=(const InterfaceInfo& rhs) {
      InterfaceName = rhs.InterfaceName;
      IsConnected = rhs.IsConnected;
      return *this;
    }
    Core::JSON::String  InterfaceName;
    Core::JSON::Boolean IsConnected;
  private:
    void Init() {
      Add(_T("interface"), &InterfaceName);
      Add(_T("connected"), &IsConnected);
    }
  };

  struct InterfacesInfo : public Core::JSON::Container {
    InterfacesInfo(const InterfacesInfo&) = delete;
    InterfacesInfo& operator=(const InterfacesInfo&) = delete;
    InterfacesInfo()
      : Core::JSON::Container() {
      Add(_T("interfaces"), &Interfaces);
    }
    Core::JSON::ArrayType<InterfaceInfo> Interfaces;
  };

  void ScheduleRefresh(int64_t timeout) {
    std::lock_guard lock(mutex_);
    if (event_id_ == kSbEventIdInvalid) {
      needs_refresh_.store(true);
      event_id_ = SbEventSchedule([](void* data) {
        auto& self = *static_cast<NetworkInfoImpl*>(data);
        self.mutex_.lock();
        self.event_id_ = kSbEventIdInvalid;
        self.mutex_.unlock();
        self.Refresh();
      }, this, timeout);
    }
  }

  void Refresh() {
    if (!needs_refresh_.load())
      return;

    uint32_t rc;
    if (!did_subscribe_.load()) {
      bool old_val = did_subscribe_.exchange(true);
      if (old_val == false) {
        rc = network_link_.Subscribe<Core::JSON::String>(
          kDefaultTimeoutMs, "onConnectionStatusChanged",
          &NetworkInfoImpl::OnConnectionStatusChanged, this);
        if (Core::ERROR_NONE != rc && Core::ERROR_DUPLICATE_KEY != rc) {
          SB_LOG(ERROR) << "Failed to subscribe to '" << kNetworkCallsign
                        << ".onConnectionStatusChanged' event, rc = " << rc
                        << " ( " << Core::ErrorToString(rc) << " )";
          did_subscribe_.store(false);
        }
      }
    }

    InterfacesInfo info;
    rc = network_link_.Get(kDefaultTimeoutMs, "getInterfaces", info);
    if (Core::ERROR_UNAVAILABLE == rc || kPriviligedRequestErrorCode == rc) {
      SB_LOG(ERROR) << "'" << kNetworkCallsign << ".getInterfaces' failed, rc = " << rc
                    << " ( " << Core::ErrorToString(rc) << " )";
      needs_refresh_.store(false);
      return;
    }
    else if (Core::ERROR_NONE != rc) {
      SB_LOG(ERROR) << "'" << kNetworkCallsign << ".getInterfaces' failed, rc = " << rc
                    << " ( " << Core::ErrorToString(rc) << " ). Trying again in 5 seconds.";
      ScheduleRefresh(5 * kSbTimeSecond);
    }
    else {
      needs_refresh_.store(false);

      bool has_connected_interface = false;
      auto index(info.Interfaces.Elements());
      while (index.Next()) {
        const auto& it = index.Current();
        if (it.IsConnected) {
          SB_LOG(INFO) << "Found connected interface: " << it.InterfaceName.Value();
          has_connected_interface = true;
          break;
        }
      }
      if (!has_connected_interface) {
        SB_LOG(INFO) << "All interfaces are disconnected...";
      }

      if (is_connected_.load() != has_connected_interface) {
        is_connected_.store(has_connected_interface);
        if (has_connected_interface)
          ApplicationRdk::Get()->InjectOsNetworkConnectedEvent();
        else
          ApplicationRdk::Get()->InjectOsNetworkDisconnectedEvent();
      }
    }

    InterfaceInfo default_interface;
    rc = network_link_.Get(kDefaultTimeoutMs, "getDefaultInterface", default_interface);
    if (Core::ERROR_NONE == rc) {
      std::string connection_type = default_interface.InterfaceName.Value();
      SB_LOG(INFO) << "Default connection type: " << connection_type;
      is_connection_type_wireless_.store(0 == connection_type.compare("WIFI"));
    }
    else {
      SB_LOG(INFO) << "Failed to get default interface, rc = " << rc
                   << " ( " << Core::ErrorToString(rc) << " )";
    }
  }

  void OnConnectionStatusChanged(const Core::JSON::String&) {
    ScheduleRefresh(100 * kSbTimeMillisecond);
  }

public:
  void Initialize() {
    Refresh();
  }

  bool IsDisconnected() {
    Refresh();
    return !is_connected_.load();
  }

  bool IsConnectionTypeWireless() {
    Refresh();
    return is_connection_type_wireless_.load();
  }

  void Teardown() {
    if (did_subscribe_.load()) {
      network_link_.Unsubscribe(kDefaultTimeoutMs, "onConnectionStatusChanged");
      did_subscribe_.store(false);
    }
    network_link_.Teardown();
    needs_refresh_.store(true);
    std::lock_guard lock(mutex_);
    if (event_id_ != kSbEventIdInvalid) {
      SbEventCancel(event_id_);
      event_id_ = kSbEventIdInvalid;
    }
  }
};

SB_ONCE_INITIALIZE_FUNCTION(NetworkInfoImpl, GetNetworkInfo);

struct DeviceInfoImpl {

  bool GetAudioConfiguration(int index, SbMediaAudioConfiguration* out_audio_configuration);

  void Teardown() {
    if (did_subscribe_.load()) {
      bluetooth_.Unsubscribe(kDefaultTimeoutMs, "onStatusChanged");
      did_subscribe_.store(false);
    }
    device_info_.Teardown();
    bluetooth_.Teardown();
    {
      std::lock_guard link_lock(system_link_mutex_);
      bool was_subscribed = false;
      {
        std::lock_guard state_lock(friendly_name_state_mutex_);
        was_subscribed = friendly_name_subscribed_;
        friendly_name_subscribed_ = false;
      }
      if (was_subscribed) {
        system_.Unsubscribe(kDefaultTimeoutMs, "onFriendlyNameChanged");
      }
      friendly_name_subscribe_failed_ = false;
      system_.Teardown();
      std::lock_guard state_lock(friendly_name_state_mutex_);
      friendly_name_.reset();
      friendly_name_unavailable_ = false;
      friendly_name_last_fetch_.reset();
    }
    needs_refresh_.store(true);
  }

  std::optional<std::string> GetBrandName();
  std::optional<std::string> GetChipset();
  std::optional<std::string> GetFirmwareVersion();
  std::optional<std::string> GetDeviceType();
  std::optional<std::string> GetFriendlyName();

private:
  struct DeviceDetailsData : public Core::JSON::Container {
    DeviceDetailsData()
      : Core::JSON::Container() {
      Init();
    }
    DeviceDetailsData(const DeviceDetailsData& other)
      : Core::JSON::Container()
      , Name(other.Name)
      , Devicetype(other.Devicetype) {
      Init();
    }
    DeviceDetailsData& operator=(const DeviceDetailsData& rhs) {
      Name = rhs.Name;
      Devicetype = rhs.Devicetype;
      return *this;
    }
    Core::JSON::String Name;
    Core::JSON::String Devicetype;
  private:
    void Init() {
      Add(_T("name"), &Name);
      Add(_T("deviceType"), &Devicetype);
    }
  };

  struct ConnectedDevicesData : public Core::JSON::Container {
    ConnectedDevicesData()
      : Core::JSON::Container() {
      Add(_T("connectedDevices"), &Connecteddevices);
    }
    ConnectedDevicesData(const ConnectedDevicesData&) = delete;
    ConnectedDevicesData& operator=(const ConnectedDevicesData&) = delete;
    Core::JSON::ArrayType<DeviceDetailsData> Connecteddevices;
  };

  struct StatusChangedData : public Core::JSON::Container {
    StatusChangedData()
      : Core::JSON::Container() {
      Init();
    }
    StatusChangedData(const StatusChangedData& other)
      : Core::JSON::Container()
      , Name(other.Name)
      , Newstatus(other.Newstatus)
      , Devicetype(other.Devicetype)
      , Connected(other.Connected) {
      Init();
    }
    StatusChangedData& operator=(const StatusChangedData& rhs) {
      Name = rhs.Name;
      Devicetype = rhs.Devicetype;
      Newstatus = rhs.Newstatus;
      Connected = rhs.Connected;
      return *this;
    }
    Core::JSON::String Name;
    Core::JSON::String Newstatus;
    Core::JSON::String Devicetype;
    Core::JSON::Boolean Connected;
  private:
    void Init() {
      Add(_T("name"), &Name);
      Add(_T("newStatus"), &Newstatus);
      Add(_T("deviceType"), &Devicetype);
      Add(_T("connected"), &Connected);
    }
  };

  struct SupportedaudioportsData : public Core::JSON::Container {
    SupportedaudioportsData()
      : Core::JSON::Container() {
      Add(_T("supportedAudioPorts"), &SupportedAudioPorts);
    }
    SupportedaudioportsData(const SupportedaudioportsData&) = delete;
    SupportedaudioportsData& operator=(const SupportedaudioportsData&) = delete;

    Core::JSON::ArrayType<Core::JSON::String> SupportedAudioPorts;
  };

  struct FriendlyNameChangedInfo : public Core::JSON::Container {
    FriendlyNameChangedInfo() : Core::JSON::Container() {
      Add(_T("friendlyName"), &FriendlyName);
    }
    FriendlyNameChangedInfo(const FriendlyNameChangedInfo& other)
        : Core::JSON::Container(), FriendlyName(other.FriendlyName) {
      Add(_T("friendlyName"), &FriendlyName);
    }
    FriendlyNameChangedInfo& operator=(const FriendlyNameChangedInfo&) = delete;

    Core::JSON::String FriendlyName;
  };

  void OnBluetoothStatusChanged(const StatusChangedData&);
  void OnFriendlyNameChanged(const FriendlyNameChangedInfo& info);
  void Refresh();
  void ForceNeedsRefresh() {  needs_refresh_.store(true); }
  void InitAudioConfigurationForAudioPort(const std::string& port_name, SbMediaAudioConfiguration* out);

  static bool IsAudioOutputDeviceType(const std::string& type) {
    return (strcasestr(type.c_str(), "audio") ||
            strcasestr(type.c_str(), "headset") ||
            strcasestr(type.c_str(), "headphones") ||
            strcasestr(type.c_str(), "loudspeaker") ||
            strcasestr(type.c_str(), "handsfree"));
  };

  static constexpr auto kFriendlyNameCacheTTL = std::chrono::seconds(2);

  ServiceLink device_info_ { kDeviceInfoCallsign };
  ServiceLink bluetooth_ { kBluetoothCallsign };

  std::atomic_bool did_subscribe_ { false };
  std::atomic_bool needs_refresh_ { true };
  std::atomic_bool has_bluetooth_audio_connected_ { false };
  std::mutex mutex_;

  // Separate locks for org.rdk.System.1 friendlyName:
  // - |system_link_mutex_| serializes ServiceLink RPC / Subscribe / Teardown
  //   calls and is never acquired from Thunder event callbacks.
  // - |friendly_name_state_mutex_| guards cached state and is never held
  //   across Thunder calls.
  std::mutex system_link_mutex_;
  ServiceLink system_{kSystemCallsign};
  bool friendly_name_subscribe_failed_ = false;

  std::mutex friendly_name_state_mutex_;
  std::optional<std::string> friendly_name_;
  bool friendly_name_subscribed_ = false;
  bool friendly_name_unavailable_ = false;
  std::optional<std::chrono::steady_clock::time_point>
      friendly_name_last_fetch_;

  std::vector<SbMediaAudioConfiguration> audio_configurations_;
  std::optional<std::string> brand_name_;
  std::optional<std::string> chipset_;
  std::optional<std::string> firmware_version_;
  std::optional<std::string> device_type_;

  static constexpr SbMediaAudioConnector kAudioConnectorUnknown = static_cast<SbMediaAudioConnector>(0);
};

SB_ONCE_INITIALIZE_FUNCTION(DeviceInfoImpl, GetDeviceInfo);

void DeviceInfoImpl::InitAudioConfigurationForAudioPort(const std::string& port_name, SbMediaAudioConfiguration* audio_configuration)
{
  if (!audio_configuration)
    return;

  const auto& connectorType = [](const std::string& name) {
    if (strncasecmp(name.c_str(), "hdmi", 4) == 0)
      return kSbMediaAudioConnectorHdmi;
    else if (strncasecmp(name.c_str(), "spdif", 5) == 0)
      return kSbMediaAudioConnectorSpdif;
    else if (strncasecmp(name.c_str(), "bluetooth", 9) == 0)
      return kSbMediaAudioConnectorBluetooth;
    else if (strncasecmp(name.c_str(), "speaker", 7) == 0)
      return kSbMediaAudioConnectorBuiltIn;
    return kAudioConnectorUnknown;
  };

  memset(audio_configuration, 0, sizeof(SbMediaAudioConfiguration));

  audio_configuration->connector = connectorType(port_name);
  audio_configuration->coding_type = kSbMediaAudioCodingTypePcm;
  audio_configuration->number_of_channels = SbAudioSinkGetMaxChannels();
  return;
}

void DeviceInfoImpl::OnBluetoothStatusChanged(const StatusChangedData& data) {
  const char kConnectionChange[] = "CONNECTION_CHANGE";

  SB_LOG(INFO) << "Bluetooth status changed, new status: " << data.Newstatus.Value();

  if (data.Newstatus.Value().compare(0, sizeof(kConnectionChange), kConnectionChange) != 0)
    return;

  if (!IsAudioOutputDeviceType(data.Devicetype.Value()))
    return;

  SB_LOG(INFO) << "Audio device change."
               << " name: '" << data.Name.Value() << "',"
               << " type: '" << data.Devicetype.Value() << "',"
               << " connected: " << (data.Connected.Value() ? "yes" : "no");

  const auto& hasBluetoothConnector = [&]() -> bool {
    std::lock_guard lock(mutex_);
    return std::find_if(audio_configurations_.begin(), audio_configurations_.end(), [](const SbMediaAudioConfiguration& cfg) {
      return cfg.connector == kSbMediaAudioConnectorBluetooth;
    }) != audio_configurations_.end();
  };

  has_bluetooth_audio_connected_.store(data.Connected.Value());

  ForceNeedsRefresh();

  // Interrupt player only if new wireless device got connected
  if (data.Connected.Value() && !hasBluetoothConnector()) {
    SbEventSchedule([](void*) {
      AudioConfigurationChanged();
    }, nullptr, 0);
  }
}

void DeviceInfoImpl::Refresh() {
  if ( !needs_refresh_.load() || !needs_refresh_.exchange( false ) )
    return;

  std::vector<SbMediaAudioConfiguration> audio_configs;

  uint32_t rc;
  bool needs_refresh = false;
  VariableTimeout timeout { kDefaultTimeoutMs, 1000 };

  if (did_subscribe_.load() == false && did_subscribe_.exchange(true) == false) {
    rc = bluetooth_.Subscribe<StatusChangedData>(timeout.value(), "onStatusChanged", &DeviceInfoImpl::OnBluetoothStatusChanged, this);
    if (Core::ERROR_NONE != rc && Core::ERROR_DUPLICATE_KEY != rc) {
      SB_LOG(ERROR) << "Failed to subscribe to '" << kBluetoothCallsign
                    << ".onStatusChanged' event, rc=" << rc
                    << " ( " << Core::ErrorToString(rc) << " )";
    }
  }

  SupportedaudioportsData audio_ports;
  rc = device_info_.Get(timeout.value(), "supportedaudioports", audio_ports);
  if (Core::ERROR_NONE != rc) {
    SB_LOG(ERROR) << "'" << kDeviceInfoCallsign << ".supportedaudioports' failed, rc = " << rc
                  << " ( " << Core::ErrorToString(rc) << " )";
    needs_refresh |= (Core::ERROR_ASYNC_FAILED == rc || Core::ERROR_TIMEDOUT  == rc);
  } else if (audio_ports.SupportedAudioPorts.Length() == 0) {
    SB_LOG(INFO) << "No supported audio ports.";
  } else {
    auto index(audio_ports.SupportedAudioPorts.Elements());
    while (index.Next()) {
      const auto& port_name = index.Current().Value();
      SB_LOG(INFO) << "Supported audio port name: " << port_name;
      SbMediaAudioConfiguration configuration;
      InitAudioConfigurationForAudioPort(port_name, &configuration);
      if (configuration.connector != kAudioConnectorUnknown)
        audio_configs.push_back(std::move(configuration));
    }
  }

  if (has_bluetooth_audio_connected_.load()) {
    SbMediaAudioConfiguration configuration;
    InitAudioConfigurationForAudioPort("bluetooth", &configuration);
    audio_configs.push_back(std::move(configuration));
  } else {
    ConnectedDevicesData connected_devices;
    rc = bluetooth_.Get(timeout.value(), "getConnectedDevices", connected_devices);
    if (Core::ERROR_NONE != rc) {
      SB_LOG(ERROR) << "'" << kBluetoothCallsign << ".getConnectedDevices' failed, rc = " << rc
                    << " ( " << Core::ErrorToString(rc) << " )";
      needs_refresh |= (Core::ERROR_ASYNC_FAILED == rc || Core::ERROR_TIMEDOUT  == rc);
    } else if (connected_devices.Connecteddevices.Length() == 0) {
      SB_LOG(INFO) << "No bluetooth connected devices.";
    } else {
      auto index(connected_devices.Connecteddevices.Elements());
      while (index.Next()) {
        const auto& device_details = index.Current();
        SB_LOG(INFO) << "Bluetooth device name: " << device_details.Name.Value() << ", type: " << device_details.Devicetype.Value();
        if (IsAudioOutputDeviceType(device_details.Devicetype.Value())) {
          SbMediaAudioConfiguration configuration;
          InitAudioConfigurationForAudioPort("bluetooth", &configuration);
          audio_configs.push_back(std::move(configuration));
          break;
        }
      }
    }
  }

  if (audio_configs.empty()) {
    SbMediaAudioConfiguration configuration;
    InitAudioConfigurationForAudioPort("", &configuration);
    audio_configs.push_back(std::move(configuration));
  }

  if (needs_refresh) {
    SbEventSchedule([](void* data) {
      GetDeviceInfo()->ForceNeedsRefresh();
    }, nullptr, kSbTimeSecond);
  }

  SB_LOG(INFO) << "Updated audio configuration:";
  for (const auto& config : audio_configs) {
    SB_LOG(INFO) << " connector: " << (uint32_t) config.connector << " (" << GetMediaAudioConnectorName(config.connector) << ")";
  }

  std::lock_guard lock(mutex_);
  std::swap(audio_configurations_, audio_configs);
}

bool DeviceInfoImpl::GetAudioConfiguration(int output_index, SbMediaAudioConfiguration* out_configuration) {
  SB_DCHECK(output_index >= 0);
  SB_DCHECK(out_configuration);

  if (!out_configuration || output_index < 0)
    return false;

  Refresh();

  std::lock_guard lock(mutex_);
  size_t index = output_index;
  if (index < audio_configurations_.size()) {
    *out_configuration = audio_configurations_[index];
    return true;
  }
  else if (index == 0) {
    InitAudioConfigurationForAudioPort("", out_configuration);
    return true;
  }

  return false;
}

std::optional<std::string> DeviceInfoImpl::GetBrandName() {
  if (!brand_name_.has_value()) {
    struct BrandNameInfo : public Core::JSON::Container {
      BrandNameInfo() : Core::JSON::Container() {
          Add(_T("brand"), &BrandName);
      }
      Core::JSON::String BrandName;
    } info;
    uint32_t rc = device_info_.Get(kDefaultTimeoutMs, "brandname", info);
    if (Core::ERROR_NONE != rc) {
      SB_LOG(ERROR) << "Failed to get '" << kDeviceInfoCallsign
                    << ".brandname', rc=" << rc
                    << " ( " << Core::ErrorToString(rc) << " ).";
      if (rc != Core::ERROR_TIMEDOUT) {
        brand_name_ = "";
      }
    } else {
      brand_name_ = info.BrandName.Value();
      SB_LOG(INFO) << "Device brandname: " << brand_name_.value();
    }
  }
  return brand_name_;
}

std::optional<std::string> DeviceInfoImpl::GetChipset() {
  if (!chipset_.has_value()) {
    struct ChipsetInfo : public Core::JSON::Container {
      ChipsetInfo() : Core::JSON::Container() {
          Add(_T("chipset"), &Chipset);
      }
      Core::JSON::String Chipset;
    } info;
    uint32_t rc = device_info_.Get(kDefaultTimeoutMs, "chipset", info);
    if (Core::ERROR_NONE != rc) {
      SB_LOG(ERROR) << "Failed to get '" << kDeviceInfoCallsign
                    << ".chipset', rc=" << rc
                    << " ( " << Core::ErrorToString(rc) << " ).";
      if (rc != Core::ERROR_TIMEDOUT) {
        chipset_ = "";
      }
    } else {
      chipset_ = info.Chipset.Value();
      SB_LOG(INFO) << "Device chipset: " << chipset_.value();
    }
  }
  return chipset_;
}

std::optional<std::string> DeviceInfoImpl::GetFirmwareVersion() {
  if (!firmware_version_.has_value()) {
    struct FirmwareVersionInfo : public Core::JSON::Container {
      FirmwareVersionInfo() : Core::JSON::Container() {
          Add(_T("releaseversion"), &FirmwareVersion);
      }
      Core::JSON::String FirmwareVersion;
    } info;
    uint32_t rc = device_info_.Get(kDefaultTimeoutMs, "releaseversion", info);
    if (Core::ERROR_NONE != rc) {
      SB_LOG(ERROR) << "Failed to get '" << kDeviceInfoCallsign
                    << ".firmwareversion', rc=" << rc
                    << " ( " << Core::ErrorToString(rc) << " ).";
      if (rc != Core::ERROR_TIMEDOUT) {
        firmware_version_ = "";
      }
    } else {
      firmware_version_ = info.FirmwareVersion.Value();
      SB_LOG(INFO) << "Device firmwareversion: " << firmware_version_.value();
    }
  }
  return firmware_version_;
}

std::optional<std::string> DeviceInfoImpl::GetDeviceType() {
  if (!device_type_.has_value()) {
    struct DeviceTypeInfo : public Core::JSON::Container {
      DeviceTypeInfo() : Core::JSON::Container() {
          Add(_T("devicetype"), &DeviceType);
      }
      Core::JSON::String DeviceType;
    } info;
    uint32_t rc = device_info_.Get(kDefaultTimeoutMs, "devicetype", info);
    if (Core::ERROR_NONE != rc) {
      SB_LOG(ERROR) << "Failed to get '" << kDeviceInfoCallsign
                    << ".devicetype', rc=" << rc
                    << " ( " << Core::ErrorToString(rc) << " ).";
      if (rc != Core::ERROR_TIMEDOUT) {
        device_type_ = "";
      }
    } else {
      if (strncasecmp(info.DeviceType.Value().c_str(), "tv", 2) == 0 ||
          strncasecmp(info.DeviceType.Value().c_str(), "IpTv", 4) == 0) {
        device_type_ = "TV";
      }
      else if (strncasecmp(info.DeviceType.Value().c_str(), "stb", 3) == 0 ||
               strncasecmp(info.DeviceType.Value().c_str(), "IpStb", 5) == 0 ||
               strncasecmp(info.DeviceType.Value().c_str(), "QamIpStb", 8) == 0) {
        device_type_ = "STB";
      }
      else {
        device_type_ = "";
      }
      SB_LOG(INFO) << "Device type: " << device_type_.value();
    }
  }
  return device_type_;
}

void DeviceInfoImpl::OnFriendlyNameChanged(
    const FriendlyNameChangedInfo& info) {
  if (!info.FriendlyName.IsSet()) {
    return;
  }
  const std::string name = info.FriendlyName.Value();
  {
    std::lock_guard state_lock(friendly_name_state_mutex_);
    friendly_name_ = name;
  }
  SB_DLOG(INFO) << "Device friendlyName changed: " << name;
}

std::optional<std::string> DeviceInfoImpl::GetFriendlyName() {
  auto try_get_cached = [&](std::optional<std::string>* out) -> bool {
    std::lock_guard state_lock(friendly_name_state_mutex_);
    if (friendly_name_unavailable_) {
      return true;
    }
    if (friendly_name_.has_value() &&
        (friendly_name_subscribed_ ||
         (friendly_name_last_fetch_.has_value() &&
          std::chrono::steady_clock::now() - *friendly_name_last_fetch_ <
              kFriendlyNameCacheTTL))) {
      if (!friendly_name_->empty()) {
        *out = *friendly_name_;
      }
      return true;
    }
    return false;
  };

  std::optional<std::string> cached;
  if (try_get_cached(&cached)) {
    return cached;
  }

  std::lock_guard link_lock(system_link_mutex_);
  if (try_get_cached(&cached)) {
    return cached;
  }

  if (!friendly_name_subscribe_failed_) {
    bool is_subscribed = false;
    {
      std::lock_guard state_lock(friendly_name_state_mutex_);
      is_subscribed = friendly_name_subscribed_;
    }
    if (!is_subscribed) {
      uint32_t sub_rc = system_.Subscribe<FriendlyNameChangedInfo>(
          kDefaultTimeoutMs, "onFriendlyNameChanged",
          &DeviceInfoImpl::OnFriendlyNameChanged, this);
      if (Core::ERROR_NONE == sub_rc || Core::ERROR_DUPLICATE_KEY == sub_rc) {
        std::lock_guard state_lock(friendly_name_state_mutex_);
        friendly_name_subscribed_ = true;
      } else {
        SB_LOG(ERROR) << "Failed to subscribe to '" << kSystemCallsign
                      << ".onFriendlyNameChanged' event, rc=" << sub_rc << " ( "
                      << Core::ErrorToString(sub_rc) << " ).";
        if (Core::ERROR_UNAVAILABLE == sub_rc ||
            kPriviligedRequestErrorCode == sub_rc) {
          std::lock_guard state_lock(friendly_name_state_mutex_);
          friendly_name_unavailable_ = true;
          return {};
        }
        friendly_name_subscribe_failed_ = true;
      }
    }
  }

  struct FriendlyNameInfo : public Core::JSON::Container {
    FriendlyNameInfo() : Core::JSON::Container() {
      Add(_T("friendlyName"), &FriendlyName);
      Add(_T("success"), &Success);
    }
    Core::JSON::String FriendlyName;
    Core::JSON::Boolean Success;
  } info;
  uint32_t rc = system_.Get(kDefaultTimeoutMs, "getFriendlyName", info);
  if (Core::ERROR_NONE != rc) {
    SB_LOG(ERROR) << "Failed to get '" << kSystemCallsign
                  << ".getFriendlyName', rc=" << rc << " ( "
                  << Core::ErrorToString(rc) << " ).";
    if (Core::ERROR_UNAVAILABLE == rc || kPriviligedRequestErrorCode == rc) {
      std::lock_guard state_lock(friendly_name_state_mutex_);
      friendly_name_unavailable_ = true;
    }
    return {};
  }
  if (!info.Success.Value()) {
    return {};
  }

  const std::string name =
      info.FriendlyName.IsSet() ? info.FriendlyName.Value() : std::string();
  {
    std::lock_guard state_lock(friendly_name_state_mutex_);
    friendly_name_ = name;
    friendly_name_last_fetch_ = std::chrono::steady_clock::now();
  }
  SB_DLOG(INFO) << "Device friendlyName: " << name;
  return name.empty() ? std::optional<std::string>() : name;
}

struct UserSettingsImpl {
private:
  std::mutex mutex_;
  std::vector<std::string> subscriptions_ { };
  bool needs_refresh_ { true };
  ServiceLink link_ { kUserSetingsCallsign };
  std::string presentation_language_;

  struct StateChangedInfo : public Core::JSON::Container {
    StateChangedInfo()
      : Core::JSON::Container()
      , Enabled(false) {
      Add(_T("enabled"), &Enabled);
    }
    StateChangedInfo(const StateChangedInfo& other)
      : Core::JSON::Container()
      , Enabled(other.Enabled) {
      Add(_T("enabled"), &Enabled);
    }
    StateChangedInfo& operator=(const StateChangedInfo&) = delete;

    Core::JSON::Boolean Enabled;
  };

  void OnPresentationLanguageChanged(const Core::JSON::String& info) {
    std::lock_guard lock(mutex_);
    presentation_language_ = info.Value();
    SB_LOG(INFO) << "User setting changed. presentation language = " << presentation_language_;
  }

  void OnVoiceGuidanceChanged(const StateChangedInfo& info) {
    bool is_voice_guidance_enabled = info.Enabled.Value();
    SB_LOG(INFO) << "User setting changed. voice guidance enabled = " << is_voice_guidance_enabled;
    GetAccessibility()->SetVoiceGuidanceEnabled(is_voice_guidance_enabled);
  };

  void OnHighContrastChanged(const StateChangedInfo& info) {
    bool is_highcontrast_enabled = info.Enabled.Value();
    SB_LOG(INFO) << "User setting changed. highcontrast enabled = " << is_highcontrast_enabled;
    GetAccessibility()->SetHighContrastEnabled(is_highcontrast_enabled);
  };

  void OnCaptionsChanged(const StateChangedInfo& info) {
    bool is_cc_enabled = info.Enabled.Value();
    SB_LOG(INFO) << "User setting changed. cc enabled = " << is_cc_enabled;
    GetAccessibility()->SetCaptionEnabled(is_cc_enabled);
  };

  bool RefreshSubscriptions() {
    using NotificationHandlerCb = void(UserSettingsImpl::*)(const StateChangedInfo&);

    const std::map<std::string, NotificationHandlerCb> kNotificationHandlers = {
      {"onVoiceGuidanceChanged", &UserSettingsImpl::OnVoiceGuidanceChanged },
      {"onHighContrastChanged", &UserSettingsImpl::OnHighContrastChanged },
      {"onCaptionsChanged", &UserSettingsImpl::OnCaptionsChanged },
    };

    uint32_t rc;


    for (const auto& kv : kNotificationHandlers) {
      const auto& name = kv.first;
      const auto& callback = kv.second;

      if (std::find(subscriptions_.begin(), subscriptions_.end(), name)
          != subscriptions_.end())
        continue;

      rc = link_.Subscribe<StateChangedInfo>(
        kDefaultTimeoutMs, name, callback, this);

      if (Core::ERROR_UNAVAILABLE == rc || kPriviligedRequestErrorCode == rc) {
        needs_refresh_ = false;
        SB_LOG(ERROR) << "Failed to subscribe to '" << kUserSetingsCallsign
                      << "." << name << "' event, rc = " << rc
                      << " ( " << Core::ErrorToString(rc) << " )";
        return false;
      }

      if (Core::ERROR_NONE != rc && Core::ERROR_DUPLICATE_KEY != rc) {
        SB_LOG(ERROR) << "Failed to subscribe to '" << kUserSetingsCallsign
                      << "." << name << "' event, rc = " << rc
                      << " ( " << Core::ErrorToString(rc) << " ).";
        continue;
      }

      subscriptions_.push_back(name);
    }

    if (std::find(subscriptions_.begin(), subscriptions_.end(), "onPresentationLanguageChanged")
        == subscriptions_.end()) {
      rc = link_.Subscribe<Core::JSON::String>(
        kDefaultTimeoutMs, "onPresentationLanguageChanged", &UserSettingsImpl::OnPresentationLanguageChanged, this);
      if (Core::ERROR_NONE == rc || Core::ERROR_DUPLICATE_KEY == rc) {
        subscriptions_.push_back("onPresentationLanguageChanged");
      }
    }

    return true;
  }

public:
  UserSettingsImpl() = default;

  void Refresh() {
    std::lock_guard lock(mutex_);
    if (!needs_refresh_)
      return;

    if (!RefreshSubscriptions())
      return;

    bool is_voice_guidance_enabled = false;
    bool is_cc_enabled = false;
    bool is_highcontrast_enabled = false;

    const std::map<std::string, bool*> kSettings = {
      {"getVoiceGuidance", &is_voice_guidance_enabled},
      {"getHighContrast", &is_highcontrast_enabled},
      {"getCaptions", &is_cc_enabled},
    };

    for (const auto& kv: kSettings) {
      uint32_t rc;
      Core::JSON::Boolean result;

      rc = link_.Get(kDefaultTimeoutMs, kv.first, result);

      if (Core::ERROR_NONE == rc) {
        SB_LOG(INFO) << "User setting: " << kv.first << " = " << result.Value();
        (*kv.second) = result.Value();
      } else {
        SB_LOG(ERROR) << "Failed to get user setting '" << kv.first<< ", rc=" << rc
                      << " ( " << Core::ErrorToString(rc) << " ).";
      }
    }

    Core::JSON::String lang_info;
    uint32_t lang_rc = link_.Get(kDefaultTimeoutMs, "getPresentationLanguage", lang_info);
    if (Core::ERROR_NONE == lang_rc && lang_info.IsSet() && !lang_info.Value().empty()) {
      presentation_language_ = lang_info.Value();
      SB_LOG(INFO) << "User setting: getPresentationLanguage = " << presentation_language_;
    }

    needs_refresh_ = false;

    auto *accessibility = GetAccessibility();
    accessibility->SetVoiceGuidanceEnabled(is_voice_guidance_enabled, false);
    accessibility->SetCaptionEnabled(is_cc_enabled, false);
    accessibility->SetHighContrastEnabled(is_highcontrast_enabled, false);
  }

  bool GetPresentationLanguage(std::string& out_lang) {
    Refresh();
    {
      std::lock_guard lock(mutex_);
      if (!presentation_language_.empty()) {
        out_lang = presentation_language_;
        return true;
      }
    }

    Core::JSON::String info;
    uint32_t rc = link_.Get(kDefaultTimeoutMs, "getPresentationLanguage", info);
    if (Core::ERROR_NONE == rc && info.IsSet() && !info.Value().empty()) {
      std::lock_guard lock(mutex_);
      presentation_language_ = info.Value();
      out_lang = presentation_language_;
      return true;
    }

    std::lock_guard lock(mutex_);
    if (!presentation_language_.empty()) {
      out_lang = presentation_language_;
      return true;
    }
    return false;
  }

  void Teardown() {
    std::lock_guard lock(mutex_);
    for (const auto& subscription : subscriptions_)
      link_.Unsubscribe(kDefaultTimeoutMs, subscription.c_str());
    link_.Teardown();
    needs_refresh_ = true;
    presentation_language_.clear();
    subscriptions_.clear();
  }
};

SB_ONCE_INITIALIZE_FUNCTION(UserSettingsImpl, GetUserSettings);

struct UserPreferencesImpl {
private:
  static constexpr auto kUILanguageCacheTTL = std::chrono::seconds(2);

  std::mutex mutex_;
  ServiceLink link_ { kUserPreferencesCallsign };
  std::string ui_language_;
  std::chrono::steady_clock::time_point last_query_time_;
  bool subscribed_ { false };

  void OnUILanguageChanged(const Core::JSON::String& info) {
    std::lock_guard lock(mutex_);
    ui_language_ = info.Value();
    last_query_time_ = std::chrono::steady_clock::now();
    SB_LOG(INFO) << "User preference changed. ui language = " << ui_language_;
  }

  struct UILanguageInfo : public Core::JSON::Container {
    UILanguageInfo()
      : Core::JSON::Container()
      , UILanguage()
      , Success(false) {
      Add(_T("ui_language"), &UILanguage);
      Add(_T("success"), &Success);
    }
    UILanguageInfo(const UILanguageInfo& other)
      : Core::JSON::Container()
      , UILanguage(other.UILanguage)
      , Success(other.Success) {
      Add(_T("ui_language"), &UILanguage);
      Add(_T("success"), &Success);
    }
    UILanguageInfo& operator=(const UILanguageInfo&) = delete;

    Core::JSON::String UILanguage;
    Core::JSON::Boolean Success;
  };

public:
  bool GetUILanguage(std::string& out_lang) {
    {
      std::lock_guard lock(mutex_);
      if (!subscribed_) {
        link_.Subscribe<Core::JSON::String>(
            kDefaultTimeoutMs, "onUILanguageChanged",
            &UserPreferencesImpl::OnUILanguageChanged, this);
        subscribed_ = true;
      }

      auto now = std::chrono::steady_clock::now();
      if (!ui_language_.empty() && (now - last_query_time_ < kUILanguageCacheTTL)) {
        out_lang = ui_language_;
        return true;
      }
    }

    UILanguageInfo info;
    uint32_t rc = link_.Get(kDefaultTimeoutMs, "getUILanguage", info);
    if (Core::ERROR_NONE == rc && info.Success.Value() && info.UILanguage.IsSet() && !info.UILanguage.Value().empty()) {
      std::lock_guard lock(mutex_);
      ui_language_ = info.UILanguage.Value();
      last_query_time_ = std::chrono::steady_clock::now();
      out_lang = ui_language_;
      return true;
    }

    std::lock_guard lock(mutex_);
    if (!ui_language_.empty()) {
      out_lang = ui_language_;
      return true;
    }
    return false;
  }

  void Teardown() {
    std::lock_guard lock(mutex_);
    if (subscribed_) {
      link_.Unsubscribe(kDefaultTimeoutMs, "onUILanguageChanged");
      subscribed_ = false;
    }
    link_.Teardown();
    ui_language_.clear();
  }
};

SB_ONCE_INITIALIZE_FUNCTION(UserPreferencesImpl, GetUserPreferences);

void TeardownJSONRPCLink() {
  GetDisplayInfo()->Teardown();
  GetTextToSpeech()->Teardown();
  GetNetworkInfo()->Teardown();
  GetDeviceInfo()->Teardown();
  GetUserSettings()->Teardown();
  GetUserPreferences()->Teardown();
}

}  // namespace

void Accessibility::SetSettings(const std::string& json, bool notify_app) {
  GetAccessibility()->SetSettings(json, notify_app);
}

bool Accessibility::GetSettings(std::string& out_json) {
  return GetAccessibility()->GetSettings(out_json);
}

bool UserPreferences::GetUILanguage(std::string& out_lang) {
  return GetUserPreferences()->GetUILanguage(out_lang);
}

bool UserSettings::GetPresentationLanguage(std::string& out_lang) {
  return GetUserSettings()->GetPresentationLanguage(out_lang);
}

namespace platform {

std::optional<Resolution> RDKServicesInterface::RDKDevice::video_resolution() {
  const auto& res = GetDisplayInfo()->GetResolution();
  return Resolution{res.Width, res.Height};
}

std::optional<float> RDKServicesInterface::RDKDevice::diagonal_size_in_inches() {
  return GetDisplayInfo()->GetDiagonalSizeInInches();
}

std::optional<HDRFormat> RDKServicesInterface::RDKDevice::hdr() {
  auto hdr_caps = GetDisplayInfo()->GetHDRCaps();
  HDRFormat out;
  out.hdr10 = (hdr_caps & HdrCaps::kHdr10) == HdrCaps::kHdr10;
  out.hdr10Plus = (hdr_caps & HdrCaps::kHdr10Plus) == HdrCaps::kHdr10Plus;
  out.dolbyVision = (hdr_caps & HdrCaps::kHdrDolbyVision) ==  HdrCaps::kHdrDolbyVision;
  out.hlg = (hdr_caps & HdrCaps::kHdrHlg) == HdrCaps::kHdrHlg;
  return out;
}

std::optional<bool> RDKServicesInterface::RDKDevice::audio_configuration(
  int index,
  SbMediaAudioConfiguration* out_audio_configuration) {
  return GetDeviceInfo()->GetAudioConfiguration(index, out_audio_configuration);
}

std::optional<std::string> RDKServicesInterface::RDKDevice::brand_name() {
  return GetDeviceInfo()->GetBrandName();
}

std::optional<std::string> RDKServicesInterface::RDKDevice::chipset() {
  return GetDeviceInfo()->GetChipset();
}

std::optional<std::string> RDKServicesInterface::RDKDevice::device_type() {
  if (auto device_type = GetDeviceInfo()->GetDeviceType();
      device_type.has_value() && !device_type->empty()) {
    return device_type;
  }
  if (std::string prop; GetAuthService()->GetExperience(prop) && prop == "Flex") {
    return "OTT";
  }
  return { };
}

std::optional<std::string> RDKServicesInterface::RDKDevice::firmware_version() {
  return GetDeviceInfo()->GetFirmwareVersion();
}

std::optional<std::string> RDKServicesInterface::RDKDevice::friendly_name() {
  return GetDeviceInfo()->GetFriendlyName();
}

std::optional<bool> RDKServicesInterface::RDKDevice::is_connection_type_wireless() {
  return GetNetworkInfo()->IsConnectionTypeWireless();
}

std::optional<bool> RDKServicesInterface::RDKDevice::is_disconnected() {
  return GetNetworkInfo()->IsDisconnected();
}

std::optional<bool> RDKServicesInterface::RDKTextToSpeech::cancel() {
  GetTextToSpeech()->Cancel();
  return true;
}

std::optional<bool> RDKServicesInterface::RDKTextToSpeech::speak(const std::string& text) {
  GetTextToSpeech()->Speak(text);
  return true;
}

std::optional<bool> RDKServicesInterface::RDKTextToSpeech::is_available() {
  return GetTextToSpeech()->IsAvailable();
}

std::optional<bool> RDKServicesInterface::RDKTextToSpeech::is_enabled() {
  GetUserSettings()->Refresh();
  return GetTextToSpeech()->IsEnabled();
}

std::optional<bool> RDKServicesInterface::RDKAccessibility::display_settings(SbAccessibilityDisplaySettings& out) {
  GetUserSettings()->Refresh();
  return GetAccessibility()->GetDisplaySettings(out);
}

std::optional<bool> RDKServicesInterface::RDKAccessibility::caption_settings(SbAccessibilityCaptionSettings& out) {
  GetUserSettings()->Refresh();
  return GetAccessibility()->GetCaptionSettings(out);
}

std::optional<Ifa> RDKServicesInterface::RDKAdvertising::advertising_id() {
  return {};
}

RDKServicesInterface::RDKServicesInterface() = default;

// static
bool RDKServicesInterface::is_available() {
  return getenv("THUNDER_ACCESS") != nullptr || getenv("COBALT_ENABLE_OVERRIDES") != nullptr;
}

void RDKServicesInterface::teardown() {
  TeardownJSONRPCLink();
}

void RDKServicesInterface::suspend() {
  TeardownJSONRPCLink();
}

void RDKServicesInterface::resume() {
}

}  // namespace platform
}  // namespace shared
}  // namespace rdk
}  // namespace starboard
}  // namespace third_party
