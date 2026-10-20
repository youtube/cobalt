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

#include "cobalt/renderer/cobalt_content_renderer_client.h"

#include <memory>
#include <string>
#include <tuple>
#include <variant>

#include "base/functional/callback_helpers.h"
#include "base/task/bind_post_task.h"
#include "base/threading/hang_watcher.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "cobalt/media/service/mojom/platform_window_provider.mojom.h"
#include "cobalt/renderer/cobalt_render_frame_observer.h"
#include "cobalt/shell/common/url_constants.h"
#include "components/cdm/renderer/widevine_key_system_info.h"
#include "components/js_injection/renderer/js_communication.h"
#include "content/public/renderer/render_frame.h"
#include "content/public/renderer/render_thread.h"
#include "media/base/decoder_buffer.h"
#include "media/base/key_systems_support_registration.h"
#include "media/base/media_log.h"
#include "media/base/renderer_factory.h"
#include "media/base/starboard/experimental_features.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/mojo/clients/starboard/starboard_renderer_client_factory.h"
#include "media/starboard/starboard_media_external_memory_allocator.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "starboard/player.h"
#include "third_party/blink/public/common/thread_safe_browser_interface_broker_proxy.h"
#include "third_party/blink/public/platform/browser_interface_broker_proxy.h"
#include "third_party/blink/public/platform/platform.h"
#include "third_party/blink/public/platform/web_runtime_features.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_security_policy.h"
#include "third_party/blink/public/web/web_view.h"
#include "third_party/blink/public/web/web_view_observer.h"
#include "ui/gfx/geometry/size_conversions.h"

#if BUILDFLAG(IS_STARBOARD)
#include "base/command_line.h"
#include "cobalt/renderer/renderer_thread_parker.h"
#include "content/public/common/content_switches.h"
#endif  // BUILDFLAG(IS_STARBOARD)

#if BUILDFLAG(IS_IOS_TVOS)
#include "media/starboard/url_player_demuxer.h"
#if defined(COBALT_INTERNAL_BUILD)
#include "cobalt/internal/cobalt/components/cdm/renderer/starboard/platform_drm_key_system_info.h"
#endif  // defined(COBALT_INTERNAL_BUILD)
#endif  // BUILDFLAG(IS_IOS_TVOS)

namespace cobalt {

namespace {
using ::media::ExperimentalFeatures;

const char kWidevineL3KeySystem[] = "com.youtube.widevine.l3";

ExperimentalFeatures ParseH5vccSettings(mojom::SettingsPtr settings) {
  ExperimentalFeatures::Map h5vcc_settings;
  for (auto& [key, value] : settings->settings) {
    if (!value) {
      continue;
    }
    if (value->is_int_value()) {
      h5vcc_settings.emplace(key, value->get_int_value());
    } else if (value->is_string_value()) {
      h5vcc_settings.emplace(key, std::move(value->get_string_value()));
    } else {
      NOTREACHED();
    }
  }
  return ExperimentalFeatures(std::move(h5vcc_settings));
}

// TODO(b/376542844): Eliminate the usage of hardcoded MIME string once we
// support to query codec capabilities with configs. The profile information
// gets lost with hardcoded MIME string. This can sometimes cause issues. For
// example, vp9 profile 2 indicates hdr support, so an implementation accepts
// "codecs=vp9" may reject "codecs=vp9.2".
std::string GetMimeFromVideoType(const ::media::VideoType& type) {
  // The MIME string is for very basic video codec supportability check.
  switch (type.codec) {
    case ::media::VideoCodec::kH264:
      return "video/mp4; codecs=\"avc1.4d4015\"";
    case ::media::VideoCodec::kVP9:
      return "video/webm; codecs=\"vp9\"";
    case ::media::VideoCodec::kAV1:
      return "video/mp4; codecs=\"av01.0.08M.08\"";
    default:
      return "";
  }
}

// TODO(b/376542844): Eliminate the usage of hardcoded MIME string once we
// support to query codec capabilities with configs.
std::string GetMimeFromAudioType(const ::media::AudioType& type) {
  // The MIME string is for very basic audio codec supportability check.
  switch (type.codec) {
    case ::media::AudioCodec::kAAC:
      return "audio/mp4; codecs=\"mp4a.40.2\"";
    case ::media::AudioCodec::kAC3:
      return "audio/mp4; codecs=\"ac-3\"";
    case ::media::AudioCodec::kEAC3:
      return "audio/mp4; codecs=\"ec-3\"";
    case ::media::AudioCodec::kOpus:
      return "audio/webm; codecs=\"opus\"";
    // TODO(b/375232937): Support IAMF
    default:
      return "";
  }
}

::media::SupportedCodecs GetStarboardEmeSupportedCodecs() {
  ::media::SupportedCodecs codecs =
      ::media::EME_CODEC_AAC | ::media::EME_CODEC_AVC1 |
      ::media::EME_CODEC_VP9_PROFILE0 | ::media::EME_CODEC_VP9_PROFILE2 |
      ::media::EME_CODEC_VP8 | ::media::EME_CODEC_OPUS |
      ::media::EME_CODEC_VORBIS | ::media::EME_CODEC_MPEG_H_AUDIO |
      ::media::EME_CODEC_FLAC | ::media::EME_CODEC_HEVC_PROFILE_MAIN |
      ::media::EME_CODEC_HEVC_PROFILE_MAIN10 | ::media::EME_CODEC_AC3 |
      ::media::EME_CODEC_EAC3;

#if BUILDFLAG(ENABLE_AV1_DECODER)
  codecs |= ::media::EME_CODEC_AV1;
#endif

  // TODO(b/375232937) Add IAMF
  return codecs;
}

class CobaltWidevineL3KeySystemInfo : public cdm::WidevineKeySystemInfo {
 public:
  using cdm::WidevineKeySystemInfo::WidevineKeySystemInfo;

  std::string GetBaseKeySystemName() const override {
    return kWidevineL3KeySystem;
  }

  bool IsSupportedKeySystem(const std::string& key_system) const override {
    return key_system == kWidevineL3KeySystem;
  }
};

// Holds a deferred media load until the page is visible again, then runs it.
// Deletes itself once the load has run, or when the WebView is destroyed.
class MediaLoadDeferrer : public blink::WebViewObserver {
 public:
  MediaLoadDeferrer(blink::WebView* web_view, base::OnceClosure load_cb)
      : blink::WebViewObserver(web_view), load_cb_(std::move(load_cb)) {}

  MediaLoadDeferrer(const MediaLoadDeferrer&) = delete;
  MediaLoadDeferrer& operator=(const MediaLoadDeferrer&) = delete;

  // blink::WebViewObserver implementation.
  void OnDestruct() override { delete this; }

  void OnPageVisibilityChanged(
      blink::mojom::PageVisibilityState visibility_state) override {
    if (visibility_state != blink::mojom::PageVisibilityState::kVisible) {
      return;
    }
    std::move(load_cb_).Run();
    delete this;
  }

 private:
  ~MediaLoadDeferrer() override = default;

  base::OnceClosure load_cb_;
};

}  // namespace

void CobaltContentRendererClient::EnsureH5vccSettingsRemoteInitialized() {
  CHECK(content::RenderThread::IsMainThread());
  if (h5vcc_settings_remote_) {
    return;
  }

  h5vcc_settings_remote_ = {
      new mojo::Remote<cobalt::mojom::H5vccSettings>(),
      base::OnTaskRunnerDeleter(
          base::SequencedTaskRunner::GetCurrentDefault())};
  content::RenderThread::Get()->BindHostReceiver(
      h5vcc_settings_remote_->BindNewPipeAndPassReceiver());
}

CobaltContentRendererClient::CobaltContentRendererClient()
    : media_memory_allocator_(
          std::make_unique<::media::StarboardMediaExternalMemoryAllocator>()),
      h5vcc_settings_remote_(nullptr, base::OnTaskRunnerDeleter(nullptr)) {
  CHECK_CALLED_ON_VALID_THREAD(main_thread_checker_);
}

CobaltContentRendererClient::~CobaltContentRendererClient() {
  CHECK_CALLED_ON_VALID_THREAD(main_thread_checker_);
}

void CobaltContentRendererClient::RenderFrameCreated(
    content::RenderFrame* render_frame) {
  CHECK(content::RenderThread::IsMainThread());
  if (!main_task_runner_) {
    main_task_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
  }
  new js_injection::JsCommunication(render_frame);
  if (render_frame->IsMainFrame()) {
    new CobaltRenderFrameObserver(
        render_frame,
        base::BindRepeating(
            &CobaltContentRendererClient::OnMainFrameHiddenOrDestroyed,
            weak_factory_.GetWeakPtr(), render_frame),
        base::BindRepeating(&CobaltContentRendererClient::OnMainFrameShown,
                            weak_factory_.GetWeakPtr(), render_frame));
  } else {
    new CobaltRenderFrameObserver(render_frame);
  }
  if (render_frame->GetWebView()) {
    viewport_size_ =
        gfx::ToCeiledSize(render_frame->GetWebView()->VisualViewportSize());
  } else {
    LOG(WARNING) << "RenderFrameCreated is called with no webview.";
  }

  // Only mark the main frame visible and request the SbWindow handle at frame
  // creation if the WebView is already visible. When the app starts in
  // Preloading or Concealed state (GetVisibilityState() != kVisible), no native
  // SbWindow exists yet, and CobaltRenderFrameObserver::WasShown() will request
  // the handle when the main frame becomes visible on reveal.
  if (render_frame->IsMainFrame() && render_frame->GetWebView() &&
      render_frame->GetWebView()->GetVisibilityState() ==
          blink::mojom::PageVisibilityState::kVisible) {
    OnMainFrameShown(render_frame);
  }

  EnsureH5vccSettingsRemoteInitialized();
}

void CobaltContentRendererClient::OnMainFrameShown(
    content::RenderFrame* render_frame) {
  CHECK(content::RenderThread::IsMainThread());
  if (!render_frame) {
    return;
  }
  if (!main_task_runner_) {
    main_task_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
  }
  visible_main_frames_.insert(render_frame);
  RequestSbWindowHandle(render_frame);
}

void CobaltContentRendererClient::OnMainFrameHiddenOrDestroyed(
    content::RenderFrame* render_frame) {
  CHECK(content::RenderThread::IsMainThread());
  visible_main_frames_.erase(render_frame);
  // In --single-process mode, splash_screen_web_contents_ and the main
  // web_contents_ share this renderer client and deliver WasHidden()/WasShown()
  // over independent Widget Mojo pipes. Only invalidate the shared SbWindow
  // handle once no main frame remains visible.
  if (visible_main_frames_.empty()) {
    ResetSbWindowHandle();
  }
}

void CobaltContentRendererClient::BindPlatformWindowProvider(
    content::RenderFrame* render_frame,
    mojo::PendingReceiver<media::mojom::PlatformWindowProvider> receiver) {
  CHECK(content::RenderThread::IsMainThread());
  render_frame->GetBrowserInterfaceBroker().GetInterface(std::move(receiver));
}

void CobaltContentRendererClient::RequestSbWindowHandle(
    content::RenderFrame* render_frame) {
  CHECK(content::RenderThread::IsMainThread());
  if (!render_frame || sb_window_handle_.load() != 0 ||
      window_handle_requested_) {
    return;
  }
  window_handle_requested_ = true;
  const uint64_t request_id = ++window_handle_request_id_;
  mojo::Remote<media::mojom::PlatformWindowProvider> window_provider;
  BindPlatformWindowProvider(render_frame,
                             window_provider.BindNewPipeAndPassReceiver());

  auto* window_provider_ptr = window_provider.get();
  window_provider_ptr->GetSbWindow(
      base::BindPostTaskToCurrentDefault(base::BindOnce(
          [](base::WeakPtr<CobaltContentRendererClient> client,
             mojo::Remote<media::mojom::PlatformWindowProvider> remote,
             uint64_t request_id, uint64_t handle) {
            if (client) {
              client->OnGetSbWindow(request_id, handle);
            }
          },
          weak_factory_.GetWeakPtr(), std::move(window_provider), request_id)));
}

void CobaltContentRendererClient::ResetSbWindowHandle() {
  CHECK(content::RenderThread::IsMainThread());
  ++window_handle_request_id_;
  sb_window_handle_ = 0;
  window_handle_requested_ = false;
}

void CobaltContentRendererClient::GetSbWindowHandle(
    ::media::SbWindowHandleReadyCallback callback) {
  const uint64_t handle = sb_window_handle_.load();
  if (handle != 0) {
    std::move(callback).Run(handle);
    return;
  }
  if (!main_task_runner_) {
    std::move(callback).Run(0);
    return;
  }
  // Using base::Unretained(this) is safe here because
  // CobaltContentRendererClient is a process-global singleton that outlives
  // the media pipeline.
  main_task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(
          &CobaltContentRendererClient::GetSbWindowHandleOnMainThread,
          base::Unretained(this),
          base::BindPostTaskToCurrentDefault(std::move(callback))));
}

void CobaltContentRendererClient::GetSbWindowHandleOnMainThread(
    ::media::SbWindowHandleReadyCallback callback) {
  CHECK(content::RenderThread::IsMainThread());
  const uint64_t handle = sb_window_handle_.load();
  if (handle != 0) {
    std::move(callback).Run(handle);
    return;
  }
  pending_window_handle_callbacks_.push_back(std::move(callback));
  if (!window_handle_requested_ && !visible_main_frames_.empty()) {
    RequestSbWindowHandle(*visible_main_frames_.begin());
  }
}

void CobaltContentRendererClient::OnGetSbWindow(uint64_t request_id,
                                                uint64_t handle) {
  CHECK(content::RenderThread::IsMainThread());
  if (request_id != window_handle_request_id_) {
    return;
  }
  window_handle_requested_ = false;
  if (!handle) {
    LOG(ERROR) << "Renderer received invalid SbWindow handle.";
    return;
  }

  LOG(INFO) << "Renderer received SbWindow handle: "
            << reinterpret_cast<void*>(handle);
  sb_window_handle_ = handle;
  auto callbacks = std::move(pending_window_handle_callbacks_);
  pending_window_handle_callbacks_.clear();
  for (auto& callback : callbacks) {
    std::move(callback).Run(handle);
  }
}

void CobaltContentRendererClient::RenderThreadStarted() {
  CHECK(content::RenderThread::IsMainThread());
  if (!main_task_runner_) {
    main_task_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
  }

#if BUILDFLAG(IS_STARBOARD)
  // The in-process renderer main thread is not joined at shutdown, so let
  // teardown park it.
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          ::switches::kSingleProcess)) {
    RegisterCurrentThreadAsRendererForParking();
  }
#endif  // BUILDFLAG(IS_STARBOARD)

  // Register h5vcc scheme for renders to use Fetch API.
  blink::WebSecurityPolicy::RegisterURLSchemeAsSupportingFetchAPI(
      blink::WebString::FromASCII(content::kH5vccEmbeddedScheme));

  // Register platform-specific DRM init data type string.
#if BUILDFLAG(IS_IOS_TVOS) && defined(COBALT_INTERNAL_BUILD)
  RegisterPlatformInitDataTypes();
#endif  // BUILDFLAG(IS_IOS_TVOS) && defined(COBALT_INTERNAL_BUILD)
}

void CobaltContentRendererClient::
    SetRuntimeFeaturesDefaultsBeforeBlinkInitialization() {
  // Cobalt deliberately skips construction of several Content services (see
  // the IS_COBALT carve-outs in content/browser/browser_main_loop.cc). Any web
  // API whose backing service is absent must also be hidden from script.
  // Leaving the API visible makes feature detection report support that does
  // not exist, and the resulting call reaches a browser-side handler that has
  // no service behind it.
  //
  // SpeechRecognitionManagerImpl is not created for Cobalt, so hide the Web
  // Speech *recognition* entry points. `webkitSpeechRecognition` is a
  // LegacyWindowAlias gated on this feature, and the `SpeechRecognition`
  // interface itself is [LegacyNoInterfaceObject], so disabling the feature
  // removes the only way to construct one. Script then observes a catchable
  // ReferenceError/TypeError, which is what callers that feature-detect expect.
  //
  // This is the only guard: SpeechRecognitionDispatcherHost is left unmodified
  // and would dereference the null manager if a session were started. Command
  // line switches are applied after this function, so
  // --enable-blink-features=ScriptedSpeechRecognition would re-expose the API;
  // Cobalt does not pass that switch, and release builds ignore intent-supplied
  // command line arguments.
  //
  // Note this does not affect speech *synthesis* (ScriptedSpeechSynthesis),
  // which Cobalt still supports.
  blink::WebRuntimeFeatures::EnableFeatureFromString(
      "ScriptedSpeechRecognition", /*enable=*/false);
}

void AddStarboardCmaKeySystems(::media::KeySystemInfos* key_system_infos) {
  ::media::SupportedCodecs codecs = GetStarboardEmeSupportedCodecs();

  using Robustness = cdm::WidevineKeySystemInfo::Robustness;

  const base::flat_set<::media::EncryptionScheme> kEncryptionSchemes = {
      ::media::EncryptionScheme::kCenc, ::media::EncryptionScheme::kCbcs};

  const base::flat_set<::media::CdmSessionType> kSessionTypes = {
      ::media::CdmSessionType::kTemporary};

#if !BUILDFLAG(IS_IOS_TVOS)
  key_system_infos->push_back(std::make_unique<cdm::WidevineKeySystemInfo>(
      codecs,                        // Regular codecs.
      kEncryptionSchemes,            // Encryption schemes.
      kSessionTypes,                 // Session types.
      codecs,                        // Hardware secure codecs.
      kEncryptionSchemes,            // Hardware secure encryption schemes.
      kSessionTypes,                 // Hardware secure session types.
      Robustness::HW_SECURE_CRYPTO,  // Max audio robustness.
      Robustness::HW_SECURE_ALL,     // Max video robustness.
      ::media::EmeFeatureSupport::ALWAYS_ENABLED,    // Persistent state.
      ::media::EmeFeatureSupport::ALWAYS_ENABLED));  // Distinctive identifier.

#endif  // !BUILDFLAG(IS_IOS_TVOS)

  key_system_infos->push_back(std::make_unique<CobaltWidevineL3KeySystemInfo>(
      codecs,                                        // Regular codecs.
      kEncryptionSchemes,                            // Encryption schemes.
      kSessionTypes,                                 // Session types.
      ::media::SupportedCodecs{},                    // Hardware secure codecs.
      base::flat_set<::media::EncryptionScheme>{},   // Hardware secure
                                                     // encryption schemes.
      base::flat_set<::media::CdmSessionType>{},     // Hardware secure session
                                                     // types.
      Robustness::SW_SECURE_CRYPTO,                  // Max audio robustness.
      Robustness::SW_SECURE_DECODE,                  // Max video robustness.
      ::media::EmeFeatureSupport::ALWAYS_ENABLED,    // Persistent state.
      ::media::EmeFeatureSupport::ALWAYS_ENABLED));  // Distinctive
                                                     // identifier.

#if BUILDFLAG(IS_IOS_TVOS) && defined(COBALT_INTERNAL_BUILD)
  key_system_infos->push_back(std::make_unique<cdm::PlatformDrmKeySystemInfo>(
      codecs,                                        // Regular codecs.
      kEncryptionSchemes,                            // Encryption schemes.
      codecs,                                        // Hardware secure codecs.
      ::media::EmeFeatureSupport::ALWAYS_ENABLED,    // Persistent state.
      ::media::EmeFeatureSupport::ALWAYS_ENABLED));  // Distinctive
                                                     // identifier.

  // A separate decode backend, not a sub-name of the key system above.
  key_system_infos->push_back(
      std::make_unique<cdm::PlatformDrmSbdlKeySystemInfo>(
          kEncryptionSchemes,                            // Encryption schemes.
          ::media::EmeFeatureSupport::ALWAYS_ENABLED,    // Persistent state.
          ::media::EmeFeatureSupport::ALWAYS_ENABLED));  // Distinctive
                                                         // identifier.
#endif  // BUILDFLAG(IS_IOS_TVOS) && defined(COBALT_INTERNAL_BUILD)
}

std::unique_ptr<::media::KeySystemSupportRegistration>
CobaltContentRendererClient::GetSupportedKeySystems(
    content::RenderFrame* render_frame,
    ::media::GetSupportedKeySystemsCB cb) {
  ::media::KeySystemInfos key_systems;
  AddStarboardCmaKeySystems(&key_systems);
  std::move(cb).Run(std::move(key_systems));
  return nullptr;
}

bool CobaltContentRendererClient::IsDecoderSupportedAudioType(
    const ::media::AudioType& type) {
  std::string mime = GetMimeFromAudioType(type);
  SbMediaSupportType support_type = kSbMediaSupportTypeNotSupported;
  if (!mime.empty()) {
    support_type = ::media::GetSbMediaInterface()->CanPlayMimeAndKeySystem(
        mime.c_str(), "");
  }
  bool result = support_type != kSbMediaSupportTypeNotSupported;
  LOG(INFO) << __func__ << "(" << type.codec << ") -> "
            << (result ? "true" : "false");
  return result;
}

bool CobaltContentRendererClient::IsDecoderSupportedVideoType(
    const ::media::VideoType& type) {
  std::string mime = GetMimeFromVideoType(type);
  SbMediaSupportType support_type = kSbMediaSupportTypeNotSupported;
  if (!mime.empty()) {
    support_type = ::media::GetSbMediaInterface()->CanPlayMimeAndKeySystem(
        mime.c_str(), "");
  }
  bool result = support_type != kSbMediaSupportTypeNotSupported;
  LOG(INFO) << __func__ << "(" << type.codec << ") -> "
            << (result ? "true" : "false");
  return result;
}

::media::ExternalMemoryAllocator*
CobaltContentRendererClient::GetMediaAllocator() {
  // The external memory pool allocates from DecoderBufferAllocator, which is
  // not installed when kCobaltDisableDecoderBufferAllocator is enabled.
  return ::media::DecoderBuffer::Allocator::Get()
             ? media_memory_allocator_.get()
             : nullptr;
}

void CobaltContentRendererClient::RunScriptsAtDocumentStart(
    content::RenderFrame* render_frame) {
  CHECK(content::RenderThread::IsMainThread());
  js_injection::JsCommunication* communication =
      js_injection::JsCommunication::Get(render_frame);
  communication->RunScriptsAtDocumentStart();
}

void CobaltContentRendererClient::GetStarboardRendererFactoryTraits(
    ::media::RendererFactoryTraits* renderer_factory_traits) {
  CHECK(content::RenderThread::IsMainThread());
  if (!main_task_runner_) {
    main_task_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
  }

  // TODO(b/383327725) - Cobalt: Inject these values from the web app.
  // Note: The local audio write duration intentionally differs from
  // |kSbPlayerWriteDurationLocal| (0.5s) to align with Cobalt C25 and earlier,
  // which use 1s. It can be overridden by the "CobaltAudioWriteDuration"
  // feature for experiments (e.g., 0.5s). See b/433993748.
  renderer_factory_traits->audio_write_duration_local = base::Seconds(1);
  renderer_factory_traits->audio_write_duration_remote =
      base::Microseconds(kSbPlayerWriteDurationRemote);
  renderer_factory_traits->viewport_size = viewport_size_;
#if BUILDFLAG(IS_STARBOARD)
  // Using base::Unretained(this) is safe here because
  // CobaltContentRendererClient is a process-global singleton that outlives
  // the media pipeline, and GetSbWindowHandle() reads only the atomic
  // sb_window_handle_ and the already-initialized main_task_runner_ off the
  // main thread.
  renderer_factory_traits->get_sb_window_handle_callback = base::BindRepeating(
      &CobaltContentRendererClient::GetSbWindowHandle, base::Unretained(this));
#endif  // BUILDFLAG(IS_STARBOARD)

  EnsureH5vccSettingsRemoteInitialized();

  cobalt::mojom::SettingsPtr settings;
  ExperimentalFeatures experimental_features;
  if ((*h5vcc_settings_remote_)->GetSettings(&settings) && settings) {
    experimental_features = ParseH5vccSettings(std::move(settings));
  }
  renderer_factory_traits->experimental_features = experimental_features;
}

void CobaltContentRendererClient::PostSandboxInitialized() {
  CHECK(content::RenderThread::IsMainThread());

  // Register the current thread (which is the InProcessRendererThread in
  // single-process mode) for hang watching. HangWatcher is a leaky singleton,
  // and InProcessRendererThread runs for the duration of the web application.
  // Release the ScopedClosureRunner instead of storing it on
  // CobaltContentRendererClient (which is destroyed on the main thread during
  // shutdown), and avoid thread_local ScopedClosureRunner which pulls in
  // __cxa_thread_atexit_impl (an illegal API leak in Evergreen).
  // Check GetInstance() rather than IsEnabled() so hidden/preload startup
  // registers the renderer thread without reporting hangs while hidden; once
  // visible, HangWatcher starts detecting on this thread.
  if (base::HangWatcher::GetInstance()) {
    // Use kRendererThread as the type for this in-process renderer thread.
    base::ScopedClosureRunner unregister_thread_closure =
        base::HangWatcher::RegisterThread(
            base::HangWatcher::ThreadType::kRendererThread);
    std::ignore = unregister_thread_closure.Release();
  }
}

std::unique_ptr<::media::Demuxer>
CobaltContentRendererClient::OverrideDemuxerForUrl(
    content::RenderFrame* render_frame,
    const GURL& url,
    scoped_refptr<base::SequencedTaskRunner> task_runner) {
#if BUILDFLAG(IS_IOS_TVOS)
  if (::media::IsHlsUrl(url)) {
    return std::make_unique<::media::UrlPlayerDemuxer>(std::move(task_runner),
                                                       url);
  }
#endif  // BUILDFLAG(IS_IOS_TVOS)
  return nullptr;
}

bool CobaltContentRendererClient::DeferMediaLoad(
    content::RenderFrame* render_frame,
    bool has_played_media_before,
    base::OnceClosure closure) {
  CHECK(content::RenderThread::IsMainThread());
  // The page is hidden while the app is concealed or preloading, when there is
  // no window to create an SbPlayer on, so hold every media load until the
  // page is visible again (b/568868974). Unlike Chrome, this includes pages
  // that have played media before. Players that already exist are suspended
  // by ShellPlatformDelegate::OnConceal().
  blink::WebView* web_view = render_frame->GetWebView();
  if (web_view && web_view->GetVisibilityState() !=
                      blink::mojom::PageVisibilityState::kVisible) {
    new MediaLoadDeferrer(web_view, std::move(closure));
    return true;
  }
  std::move(closure).Run();
  return false;
}

}  // namespace cobalt
