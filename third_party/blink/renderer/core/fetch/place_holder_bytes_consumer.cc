// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/core/fetch/place_holder_bytes_consumer.h"

#include "build/build_config.h"
#include "third_party/blink/renderer/platform/heap/visitor.h"
#include "third_party/blink/renderer/platform/wtf/text/string_builder.h"

#if BUILDFLAG(IS_COBALT)
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "v8/include/v8-isolate.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace blink {

#if BUILDFLAG(IS_COBALT)
namespace {

// Synthetic off-heap FD and pipe-pressure weight (matching the default 32-bit
// 512 KiB Mojo data pipe size) reported to V8 while any attached placeholder
// remains open (including active reads, buffered, and SRI bodies), so
// low-JS-allocation bursts trigger GC well below RLIMIT_NOFILE even when actual
// pipe sizes vary (e.g., 4 KiB content-length-sized pipes or 2 MiB on 64-bit).
constexpr size_t kUnreadResponseExternalMemoryEstimate = 512 * 1024;

}  // namespace

// Bridges state-change notifications from `underlying_` without strongly
// rooting `PlaceHolderBytesConsumer` (and its `Client`, e.g. BodyStreamBuffer)
// from the loader graph. If `PlaceHolderBytesConsumer` is collected while
// `underlying_` is still alive and unread, the weak callback flags
// `cancel_on_owner_dispose_` so `PlaceHolderBytesConsumer::Dispose()` can
// safely cancel the still-live `underlying_` without risking resurrection
// during simultaneous teardown GC.
class PlaceHolderBytesConsumer::WeakClientBridge final
    : public GarbageCollected<WeakClientBridge>,
      public BytesConsumer::Client {
 public:
  WeakClientBridge(PlaceHolderBytesConsumer* owner, BytesConsumer* underlying)
      : owner_(owner), underlying_(underlying) {}

  void OnStateChange() override {
    if (PlaceHolderBytesConsumer* owner = owner_.Get()) {
      owner->OnUnderlyingStateChange();
    }
  }

  String DebugName() const override {
    if (PlaceHolderBytesConsumer* owner = owner_.Get()) {
      return owner->DebugName();
    }
    return "PlaceHolderBytesConsumer::WeakClientBridge";
  }

  void MarkDrained() { drained_ = true; }

  bool IsAttached() const { return owner_.Get() != nullptr && !drained_; }

  void Detach() {
    owner_.Clear();
    cancel_on_owner_dispose_ = false;
  }

  bool ShouldCancelOnDispose() const { return cancel_on_owner_dispose_; }

  // Invoked from PlaceHolderBytesConsumer::Dispose() (an Oilpan pre-finalizer).
  // Callers of PlaceHolderBytesConsumer::Update() must guarantee that
  // `underlying_->Cancel()` performs no Oilpan allocations and runs no JS.
  void CancelUnderlying() {
    cancel_on_owner_dispose_ = false;
    underlying_->Cancel();
  }

  void Trace(Visitor* visitor) const override {
    visitor->Trace(underlying_);
    visitor->RegisterWeakCallbackMethod<WeakClientBridge,
                                        &WeakClientBridge::ClearWeakOwner>(
        this);
    BytesConsumer::Client::Trace(visitor);
  }

 private:
  void ClearWeakOwner(const LivenessBroker& info) {
    if (!owner_ || info.IsHeapObjectAlive(owner_)) {
      return;
    }
    owner_.Clear();
    if (!drained_) {
      cancel_on_owner_dispose_ = true;
    }
  }

  UntracedMember<PlaceHolderBytesConsumer> owner_;
  Member<BytesConsumer> underlying_;
  bool drained_ = false;
  bool cancel_on_owner_dispose_ = false;
};

BytesConsumer::Result PlaceHolderBytesConsumer::BeginRead(
    base::span<const char>& buffer) {
  if (!underlying_) {
    buffer = {};
    return is_cancelled_ ? Result::kDone : Result::kShouldWait;
  }
  Result result = underlying_->BeginRead(buffer);
  if (result == Result::kDone || result == Result::kError) {
    DetachAndClearExternalMemory();
  }
  return result;
}

BytesConsumer::Result PlaceHolderBytesConsumer::EndRead(size_t read_size) {
  DCHECK(underlying_);
  Result result = underlying_->EndRead(read_size);
  if (result == Result::kDone || result == Result::kError) {
    DetachAndClearExternalMemory();
  }
  return result;
}

scoped_refptr<BlobDataHandle> PlaceHolderBytesConsumer::DrainAsBlobDataHandle(
    BlobSizePolicy policy) {
  if (!underlying_) {
    return nullptr;
  }
  auto handle = underlying_->DrainAsBlobDataHandle(policy);
  if (handle) {
    DetachAndClearExternalMemory();
  }
  return handle;
}

scoped_refptr<EncodedFormData> PlaceHolderBytesConsumer::DrainAsFormData() {
  if (!underlying_) {
    return nullptr;
  }
  auto form_data = underlying_->DrainAsFormData();
  if (form_data) {
    DetachAndClearExternalMemory();
  }
  return form_data;
}

mojo::ScopedDataPipeConsumerHandle PlaceHolderBytesConsumer::DrainAsDataPipe() {
  if (!underlying_) {
    return {};
  }
  auto handle = underlying_->DrainAsDataPipe();
  if (handle) {
    if (client_bridge_) {
      client_bridge_->MarkDrained();
    }
    ClearExternalMemory();
    if (underlying_->GetPublicState() != PublicState::kReadableOrWaiting) {
      DetachAndClearExternalMemory();
    }
  }
  return handle;
}

void PlaceHolderBytesConsumer::SetClient(BytesConsumer::Client* client) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!client_);
  DCHECK(client);
  if (is_cancelled_ || GetPublicState() != PublicState::kReadableOrWaiting) {
    return;
  }
  client_ = client;
}

void PlaceHolderBytesConsumer::ClearClient() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  client_ = nullptr;
}

void PlaceHolderBytesConsumer::Cancel() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  is_cancelled_ = true;
  DetachAndClearExternalMemory();
  if (underlying_) {
    underlying_->Cancel();
  }
}
#else
BytesConsumer::Result PlaceHolderBytesConsumer::BeginRead(
    base::span<const char>& buffer) {
  if (!underlying_) {
    buffer = {};
    return is_cancelled_ ? Result::kDone : Result::kShouldWait;
  }
  return underlying_->BeginRead(buffer);
}

BytesConsumer::Result PlaceHolderBytesConsumer::EndRead(size_t read_size) {
  DCHECK(underlying_);
  return underlying_->EndRead(read_size);
}

scoped_refptr<BlobDataHandle> PlaceHolderBytesConsumer::DrainAsBlobDataHandle(
    BlobSizePolicy policy) {
  return underlying_ ? underlying_->DrainAsBlobDataHandle(policy) : nullptr;
}

scoped_refptr<EncodedFormData> PlaceHolderBytesConsumer::DrainAsFormData() {
  return underlying_ ? underlying_->DrainAsFormData() : nullptr;
}

mojo::ScopedDataPipeConsumerHandle PlaceHolderBytesConsumer::DrainAsDataPipe() {
  if (!underlying_) {
    return {};
  }
  return underlying_->DrainAsDataPipe();
}

void PlaceHolderBytesConsumer::SetClient(BytesConsumer::Client* client) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!client_);
  DCHECK(client);
  if (underlying_)
    underlying_->SetClient(client);
  else
    client_ = client;
}

void PlaceHolderBytesConsumer::ClearClient() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (underlying_)
    underlying_->ClearClient();
  else
    client_ = nullptr;
}

void PlaceHolderBytesConsumer::Cancel() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (underlying_) {
    underlying_->Cancel();
  } else {
    is_cancelled_ = true;
    client_ = nullptr;
  }
}
#endif  // BUILDFLAG(IS_COBALT)

BytesConsumer::PublicState PlaceHolderBytesConsumer::GetPublicState() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return underlying_ ? underlying_->GetPublicState()
                     : is_cancelled_ ? PublicState::kClosed
                                     : PublicState::kReadableOrWaiting;
}

BytesConsumer::Error PlaceHolderBytesConsumer::GetError() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(underlying_);
  // We must not be in the errored state until we get updated.
  return underlying_->GetError();
}

String PlaceHolderBytesConsumer::DebugName() const {
  StringBuilder builder;
  builder.Append("PlaceHolderBytesConsumer(");
  builder.Append(underlying_ ? underlying_->DebugName() : "<nullptr>");
  builder.Append(")");
  return builder.ToString();
}

#if BUILDFLAG(IS_COBALT)
// This function can be called at most once.
void PlaceHolderBytesConsumer::Update(BytesConsumer* consumer) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!underlying_);
  DCHECK(consumer);
  if (is_cancelled_) {
    // This consumer has already been closed.
    consumer->Cancel();
    return;
  }

  underlying_ = consumer;
  if (underlying_->GetPublicState() == PublicState::kReadableOrWaiting) {
    client_bridge_ = MakeGarbageCollected<WeakClientBridge>(this, underlying_);
    underlying_->SetClient(client_bridge_);
    if (client_) {
      client_->OnStateChange();
    }
    if (client_bridge_->IsAttached()) {
      if (v8::Isolate* isolate = v8::Isolate::TryGetCurrent()) {
        external_memory_isolate_ = isolate;
        external_memory_accounter_.Increase(
            isolate, kUnreadResponseExternalMemoryEstimate);
      }
    }
  } else if (client_) {
    Client* client = client_;
    client_ = nullptr;
    client->OnStateChange();
  }
}

void PlaceHolderBytesConsumer::OnUnderlyingStateChange() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  Client* client = client_;
  if (underlying_->GetPublicState() != PublicState::kReadableOrWaiting) {
    DetachAndClearExternalMemory();
  }
  if (client) {
    client->OnStateChange();
  }
}

void PlaceHolderBytesConsumer::DetachAndClearExternalMemory() {
  client_ = nullptr;
  if (client_bridge_) {
    client_bridge_->Detach();
  }
  ClearExternalMemory();
}

void PlaceHolderBytesConsumer::Dispose() {
  ClearExternalMemory();
  if (client_bridge_ && client_bridge_->ShouldCancelOnDispose()) {
    client_bridge_->CancelUnderlying();
  }
}

void PlaceHolderBytesConsumer::ClearExternalMemory() {
  if (external_memory_isolate_) {
    v8::Isolate* isolate = external_memory_isolate_;
    external_memory_isolate_ = nullptr;
    external_memory_accounter_.Clear(isolate);
  }
}

void PlaceHolderBytesConsumer::Trace(Visitor* visitor) const {
  visitor->Trace(underlying_);
  visitor->Trace(client_bridge_);
  visitor->Trace(client_);
  BytesConsumer::Trace(visitor);
}
#else
// This function can be called at most once.
void PlaceHolderBytesConsumer::Update(BytesConsumer* consumer) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!underlying_);
  if (is_cancelled_) {
    // This consumer has already been closed.
    return;
  }

  underlying_ = consumer;
  if (client_) {
    Client* client = client_;
    client_ = nullptr;
    underlying_->SetClient(client);
    client->OnStateChange();
  }
}

void PlaceHolderBytesConsumer::Trace(Visitor* visitor) const {
  visitor->Trace(underlying_);
  visitor->Trace(client_);
  BytesConsumer::Trace(visitor);
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace blink
