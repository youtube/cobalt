// Copyright 2026 The Cobalt Authors. All Rights Reserved.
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

#include "third_party/blink/renderer/modules/cobalt/wasm/wasm_fetch_backend.h"

#include <stdint.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/location.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/strcat.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "net/base/net_errors.h"
#include "services/network/public/mojom/fetch_api.mojom-blink.h"
#include "services/network/public/mojom/referrer_policy.mojom-blink.h"
#include "third_party/blink/public/mojom/fetch/fetch_api_request.mojom-blink.h"
#include "third_party/blink/public/platform/task_type.h"
#include "third_party/blink/renderer/core/execution_context/execution_context.h"
#include "third_party/blink/renderer/core/loader/threadable_loader.h"
#include "third_party/blink/renderer/core/loader/threadable_loader_client.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/heap/member.h"
#include "third_party/blink/renderer/platform/loader/cors/cors.h"
#include "third_party/blink/renderer/platform/loader/fetch/bytes_consumer.h"
#include "third_party/blink/renderer/platform/loader/fetch/fetch_initiator_type_names.h"
#include "third_party/blink/renderer/platform/loader/fetch/fetch_utils.h"
#include "third_party/blink/renderer/platform/loader/fetch/resource_error.h"
#include "third_party/blink/renderer/platform/loader/fetch/resource_loader_options.h"
#include "third_party/blink/renderer/platform/loader/fetch/resource_request.h"
#include "third_party/blink/renderer/platform/loader/fetch/resource_response.h"
#include "third_party/blink/renderer/platform/network/encoded_form_data.h"
#include "third_party/blink/renderer/platform/network/http_header_map.h"
#include "third_party/blink/renderer/platform/network/http_header_set.h"
#include "third_party/blink/renderer/platform/network/http_parsers.h"
#include "third_party/blink/renderer/platform/weborigin/kurl.h"
#include "third_party/blink/renderer/platform/weborigin/security_origin.h"
#include "third_party/blink/renderer/platform/wtf/functional.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"
#include "third_party/blink/renderer/platform/wtf/text/wtf_string.h"
#include "third_party/blink/renderer/platform/wtf/vector.h"

namespace blink {

namespace {

using cobalt::wasm::CobaltFetchHeader;
using FetchClient = cobalt::wasm::FetchBackend::Client;

// The enums of a request have values that fetch.widl declares: the host code
// of //cobalt/wasm has checked them.

const char* MethodName(cobalt::wasm::CobaltFetchMethod method) {
  switch (method) {
    case cobalt::wasm::COBALT_FETCH_METHOD_GET:
      return "GET";
    case cobalt::wasm::COBALT_FETCH_METHOD_POST:
      return "POST";
    case cobalt::wasm::COBALT_FETCH_METHOD_HEAD:
      return "HEAD";
    case cobalt::wasm::COBALT_FETCH_METHOD_PUT:
      return "PUT";
    case cobalt::wasm::COBALT_FETCH_METHOD_DELETE:
      return "DELETE";
    case cobalt::wasm::COBALT_FETCH_METHOD_PATCH:
      return "PATCH";
    case cobalt::wasm::COBALT_FETCH_METHOD_OPTIONS:
      return "OPTIONS";
  }
  return "GET";
}

network::mojom::CredentialsMode ToCredentialsMode(
    cobalt::wasm::CobaltFetchCredentials credentials) {
  switch (credentials) {
    case cobalt::wasm::COBALT_FETCH_CREDENTIALS_OMIT:
      return network::mojom::CredentialsMode::kOmit;
    case cobalt::wasm::COBALT_FETCH_CREDENTIALS_SAME_ORIGIN:
      return network::mojom::CredentialsMode::kSameOrigin;
    case cobalt::wasm::COBALT_FETCH_CREDENTIALS_INCLUDE:
      return network::mojom::CredentialsMode::kInclude;
  }
  return network::mojom::CredentialsMode::kOmit;
}

// As Request of script maps the values of `cache`.
mojom::blink::FetchCacheMode ToCacheMode(cobalt::wasm::CobaltFetchCache cache) {
  switch (cache) {
    case cobalt::wasm::COBALT_FETCH_CACHE_DEFAULT:
      return mojom::blink::FetchCacheMode::kDefault;
    case cobalt::wasm::COBALT_FETCH_CACHE_NO_STORE:
      return mojom::blink::FetchCacheMode::kNoStore;
    case cobalt::wasm::COBALT_FETCH_CACHE_RELOAD:
      return mojom::blink::FetchCacheMode::kBypassCache;
    case cobalt::wasm::COBALT_FETCH_CACHE_NO_CACHE:
      return mojom::blink::FetchCacheMode::kValidateCache;
    case cobalt::wasm::COBALT_FETCH_CACHE_FORCE_CACHE:
      return mojom::blink::FetchCacheMode::kForceCache;
  }
  return mojom::blink::FetchCacheMode::kDefault;
}

mojom::blink::FetchPriorityHint ToPriorityHint(
    cobalt::wasm::CobaltFetchPriority priority) {
  switch (priority) {
    case cobalt::wasm::COBALT_FETCH_PRIORITY_AUTO:
      return mojom::blink::FetchPriorityHint::kAuto;
    case cobalt::wasm::COBALT_FETCH_PRIORITY_LOW:
      return mojom::blink::FetchPriorityHint::kLow;
    case cobalt::wasm::COBALT_FETCH_PRIORITY_HIGH:
      return mojom::blink::FetchPriorityHint::kHigh;
  }
  return mojom::blink::FetchPriorityHint::kAuto;
}

network::mojom::ReferrerPolicy ToReferrerPolicy(
    cobalt::wasm::CobaltFetchReferrerPolicy policy) {
  switch (policy) {
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_DEFAULT:
      return network::mojom::ReferrerPolicy::kDefault;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_NO_REFERRER:
      return network::mojom::ReferrerPolicy::kNever;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_NO_REFERRER_WHEN_DOWNGRADE:
      return network::mojom::ReferrerPolicy::kNoReferrerWhenDowngrade;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_SAME_ORIGIN:
      return network::mojom::ReferrerPolicy::kSameOrigin;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_ORIGIN:
      return network::mojom::ReferrerPolicy::kOrigin;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN:
      return network::mojom::ReferrerPolicy::kStrictOrigin;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_ORIGIN_WHEN_CROSS_ORIGIN:
      return network::mojom::ReferrerPolicy::kOriginWhenCrossOrigin;
    case cobalt::wasm::
        COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN_WHEN_CROSS_ORIGIN:
      return network::mojom::ReferrerPolicy::kStrictOriginWhenCrossOrigin;
    case cobalt::wasm::COBALT_FETCH_REFERRER_POLICY_UNSAFE_URL:
      return network::mojom::ReferrerPolicy::kAlways;
  }
  return network::mojom::ReferrerPolicy::kDefault;
}

// Makes the request of Blink of `request`, as FetchManager makes the one of
// a Request of script that has the mode "cors" and follows redirects.
// Request and Headers of script are not made here, so what they refuse is
// refused here: false if the URL is not one of http or https, if it has a
// user or a password, or if a header is not a header, or is one that script
// can't set.
//
// `request` is in the guest's memory. Each string and array of it is read
// once: get() checks the address each time (R16.36), and gives nothing if a
// fault has ended the instance, which the caller looks for.
bool ToResourceRequest(const cobalt::wasm::guest::CobaltFetchRequest& request,
                       const ExecutionContext& context,
                       ResourceRequest* out,
                       std::string* error) {
  const std::string_view url_text = request.url.get();
  const KURL url(String::FromUTF8(url_text));
  if (!url.IsValid()) {
    *error = base::StrCat({"Invalid URL: ", url_text});
    return false;
  }
  if (!url.ProtocolIsInHTTPFamily()) {
    *error = base::StrCat({"URL is not http(s): ", url_text});
    return false;
  }
  if (!url.User().empty() || !url.Pass().empty()) {
    // The URL is not in the message: it has the password.
    *error = "URL has credentials";
    return false;
  }
  out->SetUrl(url);
  out->SetRequestorOrigin(context.GetSecurityOrigin());
  out->SetRequestContext(mojom::blink::RequestContextType::FETCH);
  out->SetFetchLikeAPI(true);
  out->SetHttpMethod(AtomicString(MethodName(request.method)));
  out->SetMode(network::mojom::RequestMode::kCors);
  out->SetCredentialsMode(ToCredentialsMode(request.credentials));
  out->SetCacheMode(ToCacheMode(request.cache));
  out->SetRedirectMode(network::mojom::RedirectMode::kFollow);
  out->SetFetchPriorityHint(ToPriorityHint(request.priority));
  // The referrer stays that of the client, which is the default of a
  // request: the policy says how much of it is sent.
  out->SetReferrerPolicy(ToReferrerPolicy(request.referrer_policy));
  // The body of the response is given as a BytesConsumer, and not kept.
  out->SetUseStreamOnResponse(true);

  const base::span<const cobalt::wasm::guest::CobaltFetchHeader> headers =
      request.headers.get();
  for (const cobalt::wasm::guest::CobaltFetchHeader& header : headers) {
    const String name = String::FromUTF8(header.name.get());
    // A value can be empty. FromUTF8() gives a null string for a string of
    // no bytes, which has no address, so an empty value is not given to it.
    const std::string_view raw_value_bytes = header.value.get();
    const String raw_value = raw_value_bytes.empty()
                                 ? String("")
                                 : String::FromUTF8(raw_value_bytes);
    // A null string: the bytes are not UTF-8, or the name is empty.
    if (name.IsNull() || raw_value.IsNull()) {
      *error = "Invalid header";
      return false;
    }
    // As Headers of script takes a value: without the white space around it.
    const String value = FetchUtils::NormalizeHeaderValue(raw_value);
    if (!IsValidHTTPToken(name) || !IsValidHTTPHeaderValue(value)) {
      *error = base::StrCat({"Invalid header: ", name.Utf8()});
      return false;
    }
    if (cors::IsForbiddenRequestHeader(name, value)) {
      *error = base::StrCat({"Forbidden header: ", name.Utf8()});
      return false;
    }
    out->AddHttpHeaderField(AtomicString(name), AtomicString(value));
  }
  const base::span<const uint8_t> body = request.body.get();
  if (!body.empty()) {
    out->SetHttpBody(EncodedFormData::Create(body));
  }
  return true;
}

// The load of one request. It is the client of the ThreadableLoader of the
// request, which tells it the response, and of the BytesConsumer that has
// the body of the response, which it reads for the guest.
class WasmFetchLoader final : public GarbageCollected<WasmFetchLoader>,
                              public ThreadableLoaderClient,
                              public BytesConsumer::Client {
 public:
  WasmFetchLoader(FetchClient* client,
                  network::mojom::CredentialsMode credentials_mode)
      : client_(client), credentials_mode_(credentials_mode) {}

  // Starts the load. It can call the client before it returns.
  void Start(ExecutionContext& context, ResourceRequest request) {
    task_runner_ = context.GetTaskRunner(TaskType::kNetworking);
    ResourceLoaderOptions options(context.GetCurrentWorld());
    options.initiator_info.name = fetch_initiator_type_names::kFetch;
    options.data_buffering_policy = kDoNotBufferData;
    loader_ = MakeGarbageCollected<ThreadableLoader>(context, this, options);
    loader_->Start(std::move(request));
  }

  // The request is closed: the load stops, and the client is not called
  // again.
  void Cancel() {
    client_ = nullptr;
    if (BytesConsumer* consumer = consumer_.Release()) {
      consumer->ClearClient();
      consumer->Cancel();
    }
    if (ThreadableLoader* loader = loader_.Release()) {
      // It tells DidFail() with an error of cancellation, which does nothing
      // without the client.
      loader->Cancel();
    }
  }

  int32_t Read(base::span<uint8_t> data) {
    if (error_reported_ || body_error_) {
      return cobalt::wasm::COBALT_FETCH_READ_ERROR;
    }
    if (ended_) {
      return cobalt::wasm::COBALT_FETCH_READ_END;
    }
    if (!consumer_) {
      return 0;  // The response has not come yet.
    }
    size_t copied = 0;
    while (copied < data.size()) {
      // A span of the data pipe that the network service writes the body
      // to.
      base::span<const char> buffer;
      BytesConsumer::Result result = consumer_->BeginRead(buffer);
      if (result == BytesConsumer::Result::kOk) {
        const size_t size = std::min(buffer.size(), data.size() - copied);
        // The copy into the memory of the guest.
        data.subspan(copied, size)
            .copy_from(base::as_bytes(buffer.first(size)));
        copied += size;
        result = consumer_->EndRead(size);
      }
      // The consumer tells no change of its state that a read has caused,
      // so the end is kept from here, and an error is told from here.
      if (result == BytesConsumer::Result::kDone) {
        ended_ = true;
        break;
      }
      if (result == BytesConsumer::Result::kError) {
        OnBodyError();
        break;
      }
      if (result == BytesConsumer::Result::kShouldWait) {
        // The consumer calls OnStateChange() when it has more.
        break;
      }
    }
    if (copied > 0) {
      // The bytes first: the next read tells the end, or the error.
      return base::checked_cast<int32_t>(copied);
    }
    if (body_error_) {
      return cobalt::wasm::COBALT_FETCH_READ_ERROR;
    }
    if (ended_) {
      return cobalt::wasm::COBALT_FETCH_READ_END;
    }
    return 0;
  }

  // The headers of the response that the guest can read. Empty before the
  // response has come. They are valid for as long as this object exists.
  base::span<const CobaltFetchHeader> GetResponseHeaders() const {
    return response_headers_;
  }

  // ThreadableLoaderClient:
  void DidReceiveResponse(uint64_t, const ResourceResponse& response) override {
    if (!client_) {
      return;
    }
    KeepReadableHeaders(response);
    client_->OnResponse(response.HttpStatusCode());
  }

  void DidStartLoadingResponseBody(BytesConsumer& consumer) override {
    if (!client_) {
      consumer.Cancel();
      return;
    }
    consumer_ = &consumer;
    consumer_->SetClient(this);
    Probe();
  }

  void DidFinishLoading(uint64_t) override {
    if (!client_ || consumer_ || ended_ || error_reported_) {
      // With a consumer, the consumer tells the end of the body.
      return;
    }
    // The response has no body.
    ended_ = true;
    client_->OnReadable();
  }

  void DidFail(uint64_t, const ResourceError& error) override {
    ReportError(error.ErrorCode());
  }

  void DidFailRedirectCheck(uint64_t) override { ReportError(net::ERR_FAILED); }

  // BytesConsumer::Client:
  void OnStateChange() override { Probe(); }
  String DebugName() const override { return "WasmFetchLoader"; }

  void Trace(Visitor* visitor) const override {
    visitor->Trace(loader_);
    visitor->Trace(consumer_);
    ThreadableLoaderClient::Trace(visitor);
    BytesConsumer::Client::Trace(visitor);
  }

 private:
  // Keeps the headers of `response` that script of a page can read from the
  // response of fetch(): what FetchResponseData keeps in a basic and in a
  // CORS filtered response. The map of the response has each name once,
  // without regard to case, and in no order.
  void KeepReadableHeaders(const ResourceResponse& response) {
    switch (response.GetType()) {
      case network::mojom::FetchResponseType::kBasic:
      case network::mojom::FetchResponseType::kDefault:
        for (const auto& header : response.HttpHeaderFields()) {
          if (!FetchUtils::IsForbiddenResponseHeaderName(header.key)) {
            KeepHeader(header.key, header.value);
          }
        }
        break;
      case network::mojom::FetchResponseType::kCors: {
        const HTTPHeaderSet exposed = cors::ExtractCorsExposedHeaderNamesList(
            credentials_mode_, response);
        for (const auto& header : response.HttpHeaderFields()) {
          const String& name = header.key;
          if (cors::IsCorsSafelistedResponseHeader(name) ||
              (exposed.find(name.Ascii()) != exposed.end() &&
               !FetchUtils::IsForbiddenResponseHeaderName(name))) {
            KeepHeader(header.key, header.value);
          }
        }
        break;
      }
      default:
        // A response that script can't read. A request of the mode "cors"
        // gets none.
        break;
    }
  }

  void KeepHeader(const AtomicString& name, const AtomicString& value) {
    response_headers_.push_back({KeepText(name), KeepText(value)});
  }

  // The text of `string` in UTF-8, which is what a string of the guest is.
  // It is valid for as long as this object exists.
  std::string_view KeepText(const AtomicString& string) {
    if (string.empty()) {
      return std::string_view();
    }
    if (string.Is8Bit() && string.GetString().ContainsOnlyASCIIOrEmpty()) {
      // A string of 8 bits is in Latin-1, and ASCII is the same bytes in
      // Latin-1 and in UTF-8: the text is that of the string itself, which
      // is not copied. The string is kept, and with it its text, where it
      // is.
      header_strings_.push_back(string);
      return base::as_string_view(string.Span8());
    }
    converted_header_text_.push_back(
        std::make_unique<std::string>(string.Utf8()));
    return *converted_header_text_.back();
  }

  // Asks the consumer whether a read gives something now, without taking
  // bytes, and tells the client if so. If the consumer has nothing, it calls
  // OnStateChange() when it has.
  void Probe() {
    if (!client_ || !consumer_ || ended_ || error_reported_ || body_error_) {
      return;
    }
    base::span<const char> buffer;
    BytesConsumer::Result result = consumer_->BeginRead(buffer);
    if (result == BytesConsumer::Result::kOk) {
      result = consumer_->EndRead(0);
      if (result == BytesConsumer::Result::kOk) {
        client_->OnReadable();
        return;
      }
    }
    switch (result) {
      case BytesConsumer::Result::kDone:
        ended_ = true;
        client_->OnReadable();
        break;
      case BytesConsumer::Result::kError:
        OnBodyError();
        break;
      case BytesConsumer::Result::kOk:
      case BytesConsumer::Result::kShouldWait:
        break;
    }
  }

  // The consumer of the body has an error, which has no number: a read, or
  // Probe(), has found it. From now on a read gives READ_ERROR. When a load
  // fails in the middle of the body, the consumer is told first, and the
  // loader tells DidFail(), with the number of the error, later in the same
  // task. So the client is told from a task that follows: by then DidFail()
  // has told it, with its number, if it was going to.
  void OnBodyError() {
    if (error_reported_ || body_error_) {
      return;
    }
    body_error_ = true;
    task_runner_->PostTask(
        FROM_HERE,
        WTF::BindOnce(&WasmFetchLoader::ReportError, WrapWeakPersistent(this),
                      static_cast<int>(net::ERR_FAILED)));
  }

  // Tells the client that the request has an error: once, also if a read
  // has given READ_ERROR before.
  void ReportError(int net_error) {
    if (error_reported_) {
      return;
    }
    error_reported_ = true;
    if (client_) {
      client_->OnError(net_error < 0 ? net_error : net::ERR_FAILED);
    }
  }

  // Null once the request is closed.
  raw_ptr<FetchClient> client_;
  const network::mojom::CredentialsMode credentials_mode_;
  Member<ThreadableLoader> loader_;
  // The body of the response. Null until the response has come, and for a
  // response with no body.
  Member<BytesConsumer> consumer_;
  // The headers of the response that the guest can read. Empty until the
  // response has come. Their names and values are views of the text that
  // the two members below keep.
  std::vector<CobaltFetchHeader> response_headers_;
  // The names and the values that are ASCII, as Blink has them: their text
  // is not copied.
  Vector<AtomicString> header_strings_;
  // The names and the values that are not ASCII, in UTF-8. Each is
  // allocated by itself: it stays where it is when another one is added.
  std::vector<std::unique_ptr<std::string>> converted_header_text_;
  // Runs the tasks of the load.
  scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  // Every byte of the body was read, or the response has no body.
  bool ended_ = false;
  // The request has an error, and the client was told, or is closed.
  bool error_reported_ = false;
  // The consumer of the body has an error, and the task that tells the
  // client is posted.
  bool body_error_ = false;
};

// The request that the host code of //cobalt/wasm owns. It keeps the load
// alive, and stops it when it is destroyed.
class WasmFetchRequest final : public cobalt::wasm::FetchBackend::Request {
 public:
  explicit WasmFetchRequest(WasmFetchLoader* loader) : loader_(loader) {}
  ~WasmFetchRequest() override { loader_->Cancel(); }

  int32_t Read(base::span<uint8_t> data) override {
    return loader_->Read(data);
  }

  base::span<const CobaltFetchHeader> GetResponseHeaders() override {
    return loader_->GetResponseHeaders();
  }

 private:
  Persistent<WasmFetchLoader> loader_;
};

}  // namespace

WasmFetchBackend::WasmFetchBackend(ExecutionContext& context)
    : context_(&context) {}

WasmFetchBackend::~WasmFetchBackend() = default;

std::unique_ptr<cobalt::wasm::FetchBackend::Request> WasmFetchBackend::Start(
    const cobalt::wasm::guest::CobaltFetchRequest& request,
    Client* client,
    std::string* error) {
  ExecutionContext* context = context_.Get();
  if (!context || context->IsContextDestroyed()) {
    *error = "Context destroyed";
    return nullptr;
  }
  ResourceRequest resource_request;
  if (!ToResourceRequest(request, *context, &resource_request, error)) {
    return nullptr;
  }
  // What the guest gave is read by now. If a string or an array is not
  // inside the guest's memory, that read has reported a fault: the instance
  // is dead, and no request is made of what was read in part.
  if (!cobalt::wasm::WasmEnv::Current()) {
    *error = "Wasm instance faulted";
    return nullptr;
  }
  auto* loader = MakeGarbageCollected<WasmFetchLoader>(
      client, resource_request.GetCredentialsMode());
  // The request first: it keeps the loader alive, and stops the load if it
  // is destroyed.
  auto result = std::make_unique<WasmFetchRequest>(loader);
  loader->Start(*context, std::move(resource_request));
  return result;
}

}  // namespace blink
