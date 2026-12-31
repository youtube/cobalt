// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef THIRD_PARTY_BLINK_RENDERER_CORE_FETCH_PLACE_HOLDER_BYTES_CONSUMER_H_
#define THIRD_PARTY_BLINK_RENDERER_CORE_FETCH_PLACE_HOLDER_BYTES_CONSUMER_H_

#include "build/build_config.h"
#include "third_party/blink/renderer/core/core_export.h"
#include "third_party/blink/renderer/platform/heap/member.h"
#include "third_party/blink/renderer/platform/loader/fetch/bytes_consumer.h"

#if BUILDFLAG(IS_COBALT)
#include "third_party/blink/renderer/platform/bindings/v8_external_memory_accounter.h"
#include "third_party/blink/renderer/platform/heap/prefinalizer.h"
#include "v8/include/v8-forward.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace blink {

// A BytesConsumer implementation that acts as a place holder. The actual
// BytesConsumer can be provided later by calling "Update()".
class CORE_EXPORT PlaceHolderBytesConsumer final : public BytesConsumer {
#if BUILDFLAG(IS_COBALT)
  USING_PRE_FINALIZER(PlaceHolderBytesConsumer, Dispose);
#endif  // BUILDFLAG(IS_COBALT)

 public:
  // BytesConsumer implementation
  Result BeginRead(base::span<const char>& buffer) override;
  Result EndRead(size_t read_size) override;
  scoped_refptr<BlobDataHandle> DrainAsBlobDataHandle(
      BlobSizePolicy policy) override;
  scoped_refptr<EncodedFormData> DrainAsFormData() override;
  mojo::ScopedDataPipeConsumerHandle DrainAsDataPipe() override;
  void SetClient(BytesConsumer::Client* client) override;
  void ClearClient() override;
  void Cancel() override;
  PublicState GetPublicState() const override;
  Error GetError() const override;
  String DebugName() const override;

  // This function can be called at most once.
#if BUILDFLAG(IS_COBALT)
  // `consumer` must be non-null and its Cancel() implementation must be safe to
  // invoke from an Oilpan pre-finalizer (no Oilpan heap allocations and no
  // JavaScript execution).
#endif  // BUILDFLAG(IS_COBALT)
  void Update(BytesConsumer* consumer);

  void Trace(Visitor* visitor) const override;

 private:
#if BUILDFLAG(IS_COBALT)
  class WeakClientBridge;

  void OnUnderlyingStateChange();
  void DetachAndClearExternalMemory();
  void Dispose();
  void ClearExternalMemory();
#endif  // BUILDFLAG(IS_COBALT)

  Member<BytesConsumer> underlying_;
#if BUILDFLAG(IS_COBALT)
  Member<WeakClientBridge> client_bridge_;
  V8ExternalMemoryAccounter external_memory_accounter_;
  v8::Isolate* external_memory_isolate_ = nullptr;
#endif  // BUILDFLAG(IS_COBALT)
  Member<Client> client_;
  bool is_cancelled_ = false;
  SEQUENCE_CHECKER(sequence_checker_);
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_CORE_FETCH_PLACE_HOLDER_BYTES_CONSUMER_H_
