// Copyright 2014 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/core/fetch/body_stream_buffer.h"

#include <memory>

#include "build/build_config.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/renderer/bindings/core/v8/to_v8_traits.h"
#include "third_party/blink/renderer/bindings/core/v8/v8_binding_for_testing.h"
#include "third_party/blink/renderer/bindings/core/v8/v8_readable_stream.h"
#include "third_party/blink/renderer/core/dom/abort_controller.h"
#include "third_party/blink/renderer/core/dom/document.h"
#include "third_party/blink/renderer/core/fetch/blob_bytes_consumer.h"
#include "third_party/blink/renderer/core/fetch/bytes_consumer_test_util.h"
#include "third_party/blink/renderer/core/fetch/form_data_bytes_consumer.h"
#include "third_party/blink/renderer/core/html/forms/form_data.h"
#include "third_party/blink/renderer/core/streams/readable_stream.h"
#include "third_party/blink/renderer/core/streams/readable_stream_default_controller_with_script_scope.h"
#include "third_party/blink/renderer/core/streams/test_underlying_source.h"
#include "third_party/blink/renderer/core/typed_arrays/dom_typed_array.h"
#include "third_party/blink/renderer/platform/bindings/exception_state.h"
#include "third_party/blink/renderer/platform/blob/blob_data.h"
#include "third_party/blink/renderer/platform/blob/blob_url.h"
#include "third_party/blink/renderer/platform/blob/testing/fake_blob.h"
#include "third_party/blink/renderer/platform/blob/testing/fake_blob_registry.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/loader/fetch/bytes_consumer.h"
#include "third_party/blink/renderer/platform/loader/fetch/cached_metadata.h"
#include "third_party/blink/renderer/platform/loader/fetch/script_cached_metadata_handler.h"
#include "third_party/blink/renderer/platform/loader/fetch/text_resource_decoder_options.h"
#include "third_party/blink/renderer/platform/loader/testing/replaying_bytes_consumer.h"
#include "third_party/blink/renderer/platform/network/encoded_form_data.h"
#include "third_party/blink/renderer/platform/scheduler/test/fake_task_runner.h"
#include "third_party/blink/renderer/platform/testing/task_environment.h"
#include "third_party/blink/renderer/platform/testing/unit_test_helpers.h"

#if BUILDFLAG(IS_COBALT)
#include "third_party/blink/renderer/bindings/core/v8/v8_response.h"
#include "third_party/blink/renderer/core/fetch/fetch_response_data.h"
#include "third_party/blink/renderer/core/fetch/place_holder_bytes_consumer.h"
#include "third_party/blink/renderer/core/fetch/response.h"
#include "third_party/blink/renderer/platform/bindings/v8_external_memory_accounter.h"
#include "third_party/blink/renderer/platform/heap/collection_support/heap_vector.h"
#include "third_party/blink/renderer/platform/loader/fetch/data_pipe_bytes_consumer.h"
#include "third_party/blink/renderer/platform/loader/fetch/response_body_loader.h"
#include "third_party/blink/renderer/platform/loader/fetch/response_body_loader_client.h"
#include "v8/include/v8-isolate.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace blink {

namespace {

using testing::InSequence;
using testing::Return;
using testing::_;
using testing::SaveArg;
using Checkpoint = testing::StrictMock<testing::MockFunction<void(int)>>;
using MockFetchDataLoaderClient =
    BytesConsumerTestUtil::MockFetchDataLoaderClient;

class BodyStreamBufferTest : public testing::Test {
 protected:
  using Command = ReplayingBytesConsumer::Command;
  ScriptValue Eval(ScriptState* script_state, const char* s) {
    v8::Local<v8::String> source;
    v8::Local<v8::Script> script;
    v8::MicrotasksScope microtasks(script_state->GetIsolate(),
                                   ToMicrotaskQueue(script_state),
                                   v8::MicrotasksScope::kDoNotRunMicrotasks);
    if (!v8::String::NewFromUtf8(script_state->GetIsolate(), s,
                                 v8::NewStringType::kNormal)
             .ToLocal(&source)) {
      ADD_FAILURE();
      return ScriptValue();
    }
    if (!v8::Script::Compile(script_state->GetContext(), source)
             .ToLocal(&script)) {
      ADD_FAILURE() << "Compilation fails";
      return ScriptValue();
    }
    return ScriptValue(
        script_state->GetIsolate(),
        script->Run(script_state->GetContext()).ToLocalChecked());
  }
  ScriptValue EvalWithPrintingError(ScriptState* script_state, const char* s) {
    v8::TryCatch block(script_state->GetIsolate());
    ScriptValue r = Eval(script_state, s);
    if (block.HasCaught()) {
      ADD_FAILURE() << ToCoreString(script_state->GetIsolate(),
                                    block.Exception()
                                        ->ToString(script_state->GetContext())
                                        .ToLocalChecked())
                           .Utf8();
      block.ReThrow();
    }
    return r;
  }
  scoped_refptr<BlobDataHandle> CreateBlob(const String& body) {
    auto data = std::make_unique<BlobData>();
    data->AppendText(body, false);
    uint64_t length = data->length();
    return BlobDataHandle::Create(std::move(data), length);
  }

 private:
  test::TaskEnvironment task_environment;
};

class MockFetchDataLoader : public FetchDataLoader {
 public:
  // Cancel() gets called during garbage collection after the test is
  // finished. Since most tests don't care about this, use NiceMock so that the
  // calls to Cancel() are ignored.
  static testing::NiceMock<MockFetchDataLoader>* Create() {
    return MakeGarbageCollected<testing::NiceMock<MockFetchDataLoader>>();
  }

  MOCK_METHOD2(Start, void(BytesConsumer*, FetchDataLoader::Client*));
  MOCK_METHOD0(Cancel, void());

 protected:
  MockFetchDataLoader() = default;
};

TEST_F(BodyStreamBufferTest, Tee) {
  V8TestingScope scope;
  NonThrowableExceptionState exception_state;
  Checkpoint checkpoint;
  auto* client1 = MakeGarbageCollected<MockFetchDataLoaderClient>();
  auto* client2 = MakeGarbageCollected<MockFetchDataLoaderClient>();

  InSequence s;
  EXPECT_CALL(checkpoint, Call(0));
  EXPECT_CALL(*client1, DidFetchDataLoadedString(String("hello, world")));
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(checkpoint, Call(2));
  EXPECT_CALL(*client2, DidFetchDataLoadedString(String("hello, world")));
  EXPECT_CALL(checkpoint, Call(3));
  EXPECT_CALL(checkpoint, Call(4));

  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");

  ReplayingBytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  src->Add(Command(Command::kData, "hello, "));
  src->Add(Command(Command::kData, "world"));
  src->Add(Command(Command::kDone));
  BodyStreamBuffer* buffer =
      BodyStreamBuffer::Create(scope.GetScriptState(), src,
                               /*abort_signal=*/nullptr,
                               /*cached_metadata=*/nullptr, side_data_blob);
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());

  BodyStreamBuffer* new1;
  BodyStreamBuffer* new2;
  buffer->Tee(&new1, &new2, exception_state);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());

  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_EQ(side_data_blob, new1->GetSideDataBlobForTest());
  EXPECT_EQ(side_data_blob, new2->GetSideDataBlobForTest());

  checkpoint.Call(0);
  new1->StartLoading(FetchDataLoader::CreateLoaderAsString(
                         TextResourceDecoderOptions::CreateUTF8Decode()),
                     client1, exception_state);
  checkpoint.Call(1);
  test::RunPendingTasks();
  checkpoint.Call(2);

  new2->StartLoading(FetchDataLoader::CreateLoaderAsString(
                         TextResourceDecoderOptions::CreateUTF8Decode()),
                     client2, exception_state);
  checkpoint.Call(3);
  test::RunPendingTasks();
  checkpoint.Call(4);
}

TEST_F(BodyStreamBufferTest, TeeFromHandleMadeFromStream) {
  V8TestingScope scope;
  NonThrowableExceptionState exception_state;

  auto* underlying_source =
      MakeGarbageCollected<TestUnderlyingSource>(scope.GetScriptState());
  auto* chunk1 = DOMUint8Array::Create(std::array<uint8_t, 2>{0x41, 0x42});
  auto* chunk2 = DOMUint8Array::Create(std::array<uint8_t, 2>{0x55, 0x58});

  auto* stream = ReadableStream::CreateWithCountQueueingStrategy(
      scope.GetScriptState(), underlying_source, 0);
  ASSERT_TRUE(stream);

  underlying_source->Enqueue(ScriptValue(
      scope.GetIsolate(),
      ToV8Traits<DOMUint8Array>::ToV8(scope.GetScriptState(), chunk1)));
  underlying_source->Enqueue(ScriptValue(
      scope.GetIsolate(),
      ToV8Traits<DOMUint8Array>::ToV8(scope.GetScriptState(), chunk2)));
  underlying_source->Close();

  Checkpoint checkpoint;
  auto* client1 = MakeGarbageCollected<MockFetchDataLoaderClient>();
  auto* client2 = MakeGarbageCollected<MockFetchDataLoaderClient>();

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client1, DidFetchDataLoadedString(String("ABUX")));
  EXPECT_CALL(checkpoint, Call(2));
  EXPECT_CALL(checkpoint, Call(3));
  EXPECT_CALL(*client2, DidFetchDataLoadedString(String("ABUX")));
  EXPECT_CALL(checkpoint, Call(4));

  BodyStreamBuffer* buffer = MakeGarbageCollected<BodyStreamBuffer>(
      scope.GetScriptState(), stream, /*cached_metadta_handler=*/nullptr);

  BodyStreamBuffer* new1;
  BodyStreamBuffer* new2;
  buffer->Tee(&new1, &new2, exception_state);

  EXPECT_TRUE(buffer->IsStreamLocked());
  // Note that this behavior is slightly different from for the behavior of
  // a BodyStreamBuffer made from a BytesConsumer. See the above test. In this
  // test, the stream will get disturbed when the microtask is performed.
  // TODO(yhirano): A uniformed behavior is preferred.
  EXPECT_FALSE(buffer->IsStreamDisturbed());

  scope.PerformMicrotaskCheckpoint();

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());

  new1->StartLoading(FetchDataLoader::CreateLoaderAsString(
                         TextResourceDecoderOptions::CreateUTF8Decode()),
                     client1, exception_state);
  checkpoint.Call(1);
  test::RunPendingTasks();
  checkpoint.Call(2);

  new2->StartLoading(FetchDataLoader::CreateLoaderAsString(
                         TextResourceDecoderOptions::CreateUTF8Decode()),
                     client2, exception_state);
  checkpoint.Call(3);
  test::RunPendingTasks();
  checkpoint.Call(4);
}

TEST_F(BodyStreamBufferTest, DrainAsBlobDataHandle) {
  V8TestingScope scope;
  scoped_refptr<BlobDataHandle> blob_data_handle = CreateBlob("hello");
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(),
      MakeGarbageCollected<BlobBytesConsumer>(scope.GetExecutionContext(),
                                              blob_data_handle),
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
  scoped_refptr<BlobDataHandle> output_blob_data_handle =
      buffer->DrainAsBlobDataHandle(
          BytesConsumer::BlobSizePolicy::kAllowBlobWithInvalidSize,
          ASSERT_NO_EXCEPTION);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_EQ(blob_data_handle, output_blob_data_handle);
}

TEST_F(BodyStreamBufferTest, DrainAsBlobDataHandleReturnsNull) {
  V8TestingScope scope;
  // This BytesConsumer is not drainable.
  BytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src,
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());

  EXPECT_FALSE(buffer->DrainAsBlobDataHandle(
      BytesConsumer::BlobSizePolicy::kAllowBlobWithInvalidSize,
      ASSERT_NO_EXCEPTION));

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
}

TEST_F(BodyStreamBufferTest,
       DrainAsBlobFromBufferMadeFromBufferMadeFromStream) {
  V8TestingScope scope;
  NonThrowableExceptionState exception_state;
  auto* stream =
      ReadableStream::Create(scope.GetScriptState(), exception_state);
  ASSERT_TRUE(stream);
  BodyStreamBuffer* buffer = MakeGarbageCollected<BodyStreamBuffer>(
      scope.GetScriptState(), stream, /*cached_metadata_handler=*/nullptr);

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_TRUE(buffer->IsStreamReadable());

  EXPECT_FALSE(buffer->DrainAsBlobDataHandle(
      BytesConsumer::BlobSizePolicy::kAllowBlobWithInvalidSize,
      ASSERT_NO_EXCEPTION));

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_TRUE(buffer->IsStreamReadable());
}

TEST_F(BodyStreamBufferTest, DrainAsFormData) {
  V8TestingScope scope;
  auto* data = MakeGarbageCollected<FormData>(UTF8Encoding());
  data->append("name1", "value1");
  data->append("name2", "value2");
  scoped_refptr<EncodedFormData> input_form_data =
      data->EncodeMultiPartFormData();
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");

  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(),
      MakeGarbageCollected<FormDataBytesConsumer>(scope.GetExecutionContext(),
                                                  input_form_data),
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
  scoped_refptr<EncodedFormData> output_form_data =
      buffer->DrainAsFormData(ASSERT_NO_EXCEPTION);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_EQ(output_form_data->FlattenToString(),
            input_form_data->FlattenToString());
}

TEST_F(BodyStreamBufferTest, DrainAsFormDataReturnsNull) {
  V8TestingScope scope;
  // This BytesConsumer is not drainable.
  BytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src,
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());

  EXPECT_FALSE(buffer->DrainAsFormData(ASSERT_NO_EXCEPTION));

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
}

TEST_F(BodyStreamBufferTest,
       DrainAsFormDataFromBufferMadeFromBufferMadeFromStream) {
  V8TestingScope scope;
  NonThrowableExceptionState exception_state;
  auto* stream =
      ReadableStream::Create(scope.GetScriptState(), exception_state);
  BodyStreamBuffer* buffer = MakeGarbageCollected<BodyStreamBuffer>(
      scope.GetScriptState(), stream, /*cached_metadata_handler=*/nullptr);

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_TRUE(buffer->IsStreamReadable());

  EXPECT_FALSE(buffer->DrainAsFormData(ASSERT_NO_EXCEPTION));

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_TRUE(buffer->IsStreamReadable());
}

TEST_F(BodyStreamBufferTest, LoadBodyStreamBufferAsArrayBuffer) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();
  DOMArrayBuffer* array_buffer = nullptr;

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client, DidFetchDataLoadedArrayBufferMock(_))
      .WillOnce(SaveArg<0>(&array_buffer));
  EXPECT_CALL(checkpoint, Call(2));

  ReplayingBytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  src->Add(Command(Command::kWait));
  src->Add(Command(Command::kData, "hello"));
  src->Add(Command(Command::kDone));
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src,
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
  buffer->StartLoading(FetchDataLoader::CreateLoaderAsArrayBuffer(), client,
                       ASSERT_NO_EXCEPTION);

  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());

  checkpoint.Call(1);
  test::RunPendingTasks();
  checkpoint.Call(2);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
  ASSERT_TRUE(array_buffer);
  EXPECT_EQ("hello", String(array_buffer->ByteSpan()));
}

class BodyStreamBufferBlobTest : public BodyStreamBufferTest {
 public:
  BodyStreamBufferBlobTest()
      : fake_task_runner_(base::MakeRefCounted<scheduler::FakeTaskRunner>()),
        blob_registry_receiver_(
            &fake_blob_registry_,
            blob_registry_remote_.BindNewPipeAndPassReceiver()) {
    BlobDataHandle::SetBlobRegistryForTesting(blob_registry_remote_.get());
  }

  ~BodyStreamBufferBlobTest() override {
    BlobDataHandle::SetBlobRegistryForTesting(nullptr);
  }

 protected:
  scoped_refptr<scheduler::FakeTaskRunner> fake_task_runner_;

 private:
  FakeBlobRegistry fake_blob_registry_;
  mojo::Remote<mojom::blink::BlobRegistry> blob_registry_remote_;
  mojo::Receiver<mojom::blink::BlobRegistry> blob_registry_receiver_;
};

TEST_F(BodyStreamBufferBlobTest, LoadBodyStreamBufferAsBlob) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();
  scoped_refptr<BlobDataHandle> blob_data_handle;

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client, DidFetchDataLoadedBlobHandleMock(_))
      .WillOnce(SaveArg<0>(&blob_data_handle));
  EXPECT_CALL(checkpoint, Call(2));

  ReplayingBytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  src->Add(Command(Command::kWait));
  src->Add(Command(Command::kData, "hello"));
  src->Add(Command(Command::kDone));
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src,
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
  buffer->StartLoading(FetchDataLoader::CreateLoaderAsBlobHandle(
                           "text/plain", fake_task_runner_),
                       client, ASSERT_NO_EXCEPTION);

  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());

  checkpoint.Call(1);
  fake_task_runner_->RunUntilIdle();
  test::RunPendingTasks();
  checkpoint.Call(2);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
  EXPECT_EQ(5u, blob_data_handle->size());
}

TEST_F(BodyStreamBufferTest, LoadBodyStreamBufferAsString) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client, DidFetchDataLoadedString(String("hello")));
  EXPECT_CALL(checkpoint, Call(2));

  ReplayingBytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  src->Add(Command(Command::kWait));
  src->Add(Command(Command::kData, "hello"));
  src->Add(Command(Command::kDone));
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src,
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);
  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
  buffer->StartLoading(FetchDataLoader::CreateLoaderAsString(
                           TextResourceDecoderOptions::CreateUTF8Decode()),
                       client, ASSERT_NO_EXCEPTION);

  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());

  checkpoint.Call(1);
  test::RunPendingTasks();
  checkpoint.Call(2);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
}

TEST_F(BodyStreamBufferTest, LoadClosedHandle) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client, DidFetchDataLoadedString(String("")));
  EXPECT_CALL(checkpoint, Call(2));

  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), BytesConsumer::CreateClosed(),
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_TRUE(buffer->IsStreamClosed());

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());

  checkpoint.Call(1);
  buffer->StartLoading(FetchDataLoader::CreateLoaderAsString(
                           TextResourceDecoderOptions::CreateUTF8Decode()),
                       client, ASSERT_NO_EXCEPTION);
  checkpoint.Call(2);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
}

TEST_F(BodyStreamBufferTest, LoadErroredHandle) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client, DidFetchDataLoadFailed());
  EXPECT_CALL(checkpoint, Call(2));

  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(),
      BytesConsumer::CreateErrored(BytesConsumer::Error()),
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_TRUE(buffer->IsStreamErrored());

  EXPECT_FALSE(buffer->IsStreamLocked());
  EXPECT_FALSE(buffer->IsStreamDisturbed());
  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());

  checkpoint.Call(1);
  buffer->StartLoading(FetchDataLoader::CreateLoaderAsString(
                           TextResourceDecoderOptions::CreateUTF8Decode()),
                       client, ASSERT_NO_EXCEPTION);
  checkpoint.Call(2);

  EXPECT_TRUE(buffer->IsStreamLocked());
  EXPECT_TRUE(buffer->IsStreamDisturbed());
}

TEST_F(BodyStreamBufferTest, LoaderShouldBeKeptAliveByBodyStreamBuffer) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();

  InSequence s;
  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*client, DidFetchDataLoadedString(String("hello")));
  EXPECT_CALL(checkpoint, Call(2));

  ReplayingBytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  src->Add(Command(Command::kWait));
  src->Add(Command(Command::kData, "hello"));
  src->Add(Command(Command::kDone));
  Persistent<BodyStreamBuffer> buffer =
      BodyStreamBuffer::Create(scope.GetScriptState(), src, nullptr,
                               /*cached_metadata_handler=*/nullptr);
  buffer->StartLoading(FetchDataLoader::CreateLoaderAsString(
                           TextResourceDecoderOptions::CreateUTF8Decode()),
                       client, ASSERT_NO_EXCEPTION);

  ThreadState::Current()->CollectAllGarbageForTesting();
  checkpoint.Call(1);
  test::RunPendingTasks();
  checkpoint.Call(2);
}

TEST_F(BodyStreamBufferTest, SourceShouldBeCanceledWhenCanceled) {
  V8TestingScope scope;
  ReplayingBytesConsumer* consumer =
      MakeGarbageCollected<ReplayingBytesConsumer>(
          scope.GetDocument().GetTaskRunner(TaskType::kNetworking));

  BodyStreamBuffer* buffer =
      BodyStreamBuffer::Create(scope.GetScriptState(), consumer, nullptr,
                               /*cached_metadata_handler=*/nullptr);
  ScriptValue reason(scope.GetIsolate(),
                     V8String(scope.GetIsolate(), "reason"));
  EXPECT_FALSE(consumer->IsCancelled());
  buffer->Cancel(reason.V8Value());
  EXPECT_TRUE(consumer->IsCancelled());
}

TEST_F(BodyStreamBufferTest, NestedPull) {
  V8TestingScope scope;
  ReplayingBytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  src->Add(Command(Command::kWait));
  src->Add(Command(Command::kData, "hello"));
  src->Add(Command(Command::kError));
  Persistent<BodyStreamBuffer> buffer =
      BodyStreamBuffer::Create(scope.GetScriptState(), src, nullptr,
                               /*cached_metadata_handler=*/nullptr);

  auto result =
      scope.GetScriptState()->GetContext()->Global()->CreateDataProperty(
          scope.GetScriptState()->GetContext(),
          V8String(scope.GetIsolate(), "stream"),
          ToV8Traits<ReadableStream>::ToV8(scope.GetScriptState(),
                                           buffer->Stream()));

  ASSERT_TRUE(result.IsJust());
  ASSERT_TRUE(result.FromJust());

  ScriptValue stream = EvalWithPrintingError(scope.GetScriptState(),
                                             "reader = stream.getReader();");
  ASSERT_FALSE(stream.IsEmpty());

  EvalWithPrintingError(scope.GetScriptState(), "reader.read();");
  EvalWithPrintingError(scope.GetScriptState(), "reader.read();");

  test::RunPendingTasks();
  scope.PerformMicrotaskCheckpoint();
}

TEST_F(BodyStreamBufferTest, NullAbortSignalIsNotAborted) {
  V8TestingScope scope;
  // This BytesConsumer is not drainable.
  BytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  BodyStreamBuffer* buffer =
      BodyStreamBuffer::Create(scope.GetScriptState(), src, nullptr,
                               /*cached_metadata_handler=*/nullptr);

  EXPECT_FALSE(buffer->IsAborted());
}

TEST_F(BodyStreamBufferTest, AbortSignalMakesAborted) {
  V8TestingScope scope;
  // This BytesConsumer is not drainable.
  BytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  auto* controller = AbortController::Create(scope.GetScriptState());
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src, controller->signal(),
      /*cached_metadata_handler=*/nullptr);

  EXPECT_FALSE(buffer->IsAborted());
  controller->abort(scope.GetScriptState());
  EXPECT_TRUE(buffer->IsAborted());
}

TEST_F(BodyStreamBufferTest,
       AbortBeforeStartLoadingCallsDataLoaderClientAbort) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  MockFetchDataLoader* loader = MockFetchDataLoader::Create();
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();
  auto* src = MakeGarbageCollected<BytesConsumerTestUtil::MockBytesConsumer>();

  EXPECT_CALL(*loader, Start(_, _)).Times(0);

  InSequence s;
  EXPECT_CALL(*src, SetClient(_));
  EXPECT_CALL(*src, GetPublicState())
      .WillOnce(Return(BytesConsumer::PublicState::kReadableOrWaiting));

  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*src, Cancel());

  EXPECT_CALL(checkpoint, Call(2));
  EXPECT_CALL(*client, Abort());

  EXPECT_CALL(checkpoint, Call(3));

  auto* controller = AbortController::Create(scope.GetScriptState());
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src, controller->signal(),
      /*cached_metadata_handler=*/nullptr);

  checkpoint.Call(1);
  controller->abort(scope.GetScriptState());

  checkpoint.Call(2);
  buffer->StartLoading(loader, client, ASSERT_NO_EXCEPTION);

  checkpoint.Call(3);
}

TEST_F(BodyStreamBufferTest, AbortAfterStartLoadingCallsDataLoaderClientAbort) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  MockFetchDataLoader* loader = MockFetchDataLoader::Create();
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();
  auto* src = MakeGarbageCollected<BytesConsumerTestUtil::MockBytesConsumer>();

  InSequence s;
  EXPECT_CALL(*src, SetClient(_));
  EXPECT_CALL(*src, GetPublicState())
      .WillOnce(Return(BytesConsumer::PublicState::kReadableOrWaiting));

  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*src, ClearClient());
  EXPECT_CALL(*loader, Start(_, _));

  EXPECT_CALL(checkpoint, Call(2));
  EXPECT_CALL(*client, Abort());

  EXPECT_CALL(checkpoint, Call(3));

  auto* controller = AbortController::Create(scope.GetScriptState());
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src, controller->signal(),
      /*cached_metadata_handler=*/nullptr);

  checkpoint.Call(1);
  buffer->StartLoading(loader, client, ASSERT_NO_EXCEPTION);

  checkpoint.Call(2);
  controller->abort(scope.GetScriptState());

  checkpoint.Call(3);
}

TEST_F(BodyStreamBufferTest,
       AsyncAbortAfterStartLoadingCallsDataLoaderClientAbort) {
  V8TestingScope scope;
  Checkpoint checkpoint;
  MockFetchDataLoader* loader = MockFetchDataLoader::Create();
  auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();
  auto* src = MakeGarbageCollected<BytesConsumerTestUtil::MockBytesConsumer>();

  InSequence s;
  EXPECT_CALL(*src, SetClient(_));
  EXPECT_CALL(*src, GetPublicState())
      .WillOnce(Return(BytesConsumer::PublicState::kReadableOrWaiting));

  EXPECT_CALL(checkpoint, Call(1));
  EXPECT_CALL(*src, ClearClient());
  EXPECT_CALL(*loader, Start(_, _));

  EXPECT_CALL(checkpoint, Call(2));
  EXPECT_CALL(*client, Abort());

  EXPECT_CALL(checkpoint, Call(3));

  auto* controller = AbortController::Create(scope.GetScriptState());
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(), src, controller->signal(),
      /*cached_metadata_handler=*/nullptr);

  checkpoint.Call(1);
  buffer->StartLoading(loader, client, ASSERT_NO_EXCEPTION);
  test::RunPendingTasks();

  checkpoint.Call(2);
  controller->abort(scope.GetScriptState());

  checkpoint.Call(3);
}

TEST_F(BodyStreamBufferTest, CachedMetadataHandler) {
  V8TestingScope scope;
  Persistent<BodyStreamBuffer> buffer;
  WeakPersistent<CachedMetadataHandler> weak_handler;
  {
    BytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
        scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
    auto* handler = MakeGarbageCollected<ScriptCachedMetadataHandler>(
        WTF::TextEncoding(), nullptr);
    weak_handler = handler;
    buffer = BodyStreamBuffer::Create(scope.GetScriptState(), src,
                                      /*abort_signal=*/nullptr, handler);

    EXPECT_EQ(handler, buffer->GetCachedMetadataHandler());
    EXPECT_NE(weak_handler.Get(), nullptr);

    buffer->CloseAndLockAndDisturb(ASSERT_NO_EXCEPTION);
  }

  ThreadState::Current()->CollectAllGarbageForTesting();

  EXPECT_EQ(weak_handler.Get(), nullptr);
}

TEST_F(BodyStreamBufferTest, CachedMetadataHandlerAndTee) {
  V8TestingScope scope;
  BytesConsumer* src = MakeGarbageCollected<ReplayingBytesConsumer>(
      scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
  auto* handler = MakeGarbageCollected<ScriptCachedMetadataHandler>(
      WTF::TextEncoding(), nullptr);
  auto* buffer = BodyStreamBuffer::Create(scope.GetScriptState(), src,
                                          /*abort_signal=*/nullptr, handler);

  EXPECT_EQ(handler, buffer->GetCachedMetadataHandler());

  BodyStreamBuffer* dest1 = nullptr;
  BodyStreamBuffer* dest2 = nullptr;
  buffer->Tee(&dest1, &dest2, ASSERT_NO_EXCEPTION);

  EXPECT_EQ(dest1->GetCachedMetadataHandler(), handler);
  EXPECT_EQ(dest2->GetCachedMetadataHandler(), handler);
}

TEST_F(BodyStreamBufferTest,
       CachedMetadataHandlerAndTeeForBufferMadeFromStream) {
  V8TestingScope scope;
  auto* handler = MakeGarbageCollected<ScriptCachedMetadataHandler>(
      WTF::TextEncoding(), nullptr);
  auto* stream =
      ReadableStream::Create(scope.GetScriptState(), ASSERT_NO_EXCEPTION);
  auto* buffer = MakeGarbageCollected<BodyStreamBuffer>(scope.GetScriptState(),
                                                        stream, handler);

  EXPECT_EQ(handler, buffer->GetCachedMetadataHandler());

  BodyStreamBuffer* dest1 = nullptr;
  BodyStreamBuffer* dest2 = nullptr;
  buffer->Tee(&dest1, &dest2, ASSERT_NO_EXCEPTION);

  EXPECT_EQ(dest1->GetCachedMetadataHandler(), handler);
  EXPECT_EQ(dest2->GetCachedMetadataHandler(), handler);
}

TEST_F(BodyStreamBufferTest, TakeSideDataBlob) {
  V8TestingScope scope;
  scoped_refptr<BlobDataHandle> blob_data_handle = CreateBlob("hello");
  scoped_refptr<BlobDataHandle> side_data_blob = CreateBlob("side data");
  BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
      scope.GetScriptState(),
      MakeGarbageCollected<BlobBytesConsumer>(scope.GetExecutionContext(),
                                              blob_data_handle),
      /*abort_signal=*/nullptr, /*cached_metadata_handler=*/nullptr,
      side_data_blob);

  EXPECT_EQ(side_data_blob, buffer->GetSideDataBlobForTest());
  EXPECT_EQ(side_data_blob, buffer->TakeSideDataBlob());
  EXPECT_EQ(nullptr, buffer->GetSideDataBlobForTest());
  EXPECT_EQ(nullptr, buffer->TakeSideDataBlob());
}

TEST_F(BodyStreamBufferTest, KeptAliveWhileLoading) {
  V8TestingScope scope;
  auto* isolate = scope.GetIsolate();

  WeakPersistent<BodyStreamBuffer> buffer;
  WeakPersistent<ReplayingBytesConsumer> src;
  {
    v8::HandleScope handle_scope(isolate);
    auto* client = MakeGarbageCollected<MockFetchDataLoaderClient>();

    src = MakeGarbageCollected<ReplayingBytesConsumer>(
        scope.GetDocument().GetTaskRunner(TaskType::kNetworking));
    src->Add(Command(Command::kWait));
    src->Add(Command(Command::kData, "hello"));

    buffer = BodyStreamBuffer::Create(scope.GetScriptState(), src,
                                      /*signal=*/nullptr,
                                      /*cached_metadata_handler=*/nullptr);
    buffer->StartLoading(FetchDataLoader::CreateLoaderAsArrayBuffer(), client,
                         ASSERT_NO_EXCEPTION);
  }
  test::RunPendingTasks();

  // The BodyStreamBuffer is kept alive while loading due to a SelfKeepAlive.
  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_NE(nullptr, buffer);

  // Allow it to finish which clears the SelfKeepAlive and makes it collectable.
  src->Add(Command(Command::kDone));
  src->TriggerOnStateChange();
  test::RunPendingTasks();

  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_EQ(nullptr, buffer);
}

#if BUILDFLAG(IS_COBALT)
// Counts BytesConsumer::Client state-change notifications for unit tests.
class CountingBytesConsumerClient final
    : public GarbageCollected<CountingBytesConsumerClient>,
      public BytesConsumer::Client {
 public:
  void OnStateChange() override { ++num_calls_; }
  String DebugName() const override { return "CountingBytesConsumerClient"; }
  int num_calls() const { return num_calls_; }

 private:
  int num_calls_ = 0;
};

// Minimal ResponseBodyLoaderClient stub that records loader cancellation.
class TestResponseBodyLoaderClient final
    : public GarbageCollected<TestResponseBodyLoaderClient>,
      public ResponseBodyLoaderClient {
 public:
  void DidReceiveData(base::span<const char> data) override {}
  void DidReceiveDecodedData(
      const String& data,
      std::unique_ptr<ParkableStringImpl::SecureDigest> digest) override {}
  void DidFinishLoadingBody() override {}
  void DidFailLoadingBody() override {}
  void DidCancelLoadingBody() override { cancelled_ = true; }

  bool cancelled() const { return cancelled_; }

 private:
  bool cancelled_ = false;
};

// Covers the end-to-end user journey where a web app calls fetch() without
// reading or cancelling the Response body while BufferingBytesConsumer is
// bypassed (BodyStreamBuffer -> PlaceHolderBytesConsumer -> ResponseBodyLoader
// -> DataPipeBytesConsumer). Dropping the BodyStreamBuffer must allow GC to
// reclaim it, close the Mojo data pipe, and cancel the ResponseBodyLoader.
TEST_F(BodyStreamBufferTest,
       UnreadFetchBodyGarbageCollectionCancelsResponseBodyLoader) {
  V8TestingScope scope;
  auto task_runner = scope.GetDocument().GetTaskRunner(TaskType::kNetworking);

  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
            MOJO_RESULT_OK);

  size_t written = 0;
  ASSERT_EQ(producer_end->WriteData(base::byte_span_from_cstring("pixel"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_OK);
  ASSERT_EQ(written, 5u);

  DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
  auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
      task_runner, std::move(consumer_end), &completion_notifier);
  Persistent<TestResponseBodyLoaderClient> loader_client =
      MakeGarbageCollected<TestResponseBodyLoaderClient>();
  Persistent<ResponseBodyLoader> body_loader =
      MakeGarbageCollected<ResponseBodyLoader>(
          *data_pipe_consumer, *loader_client, task_runner,
          /*back_forward_cache_loader_helper=*/nullptr);

  WeakPersistent<BodyStreamBuffer> weak_buffer;
  WeakPersistent<PlaceHolderBytesConsumer> weak_placeholder;
  {
    v8::HandleScope handle_scope(scope.GetIsolate());
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
        scope.GetScriptState(), placeholder, /*abort_signal=*/nullptr,
        /*cached_metadata_handler=*/nullptr);
    weak_placeholder = placeholder;
    weak_buffer = buffer;
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
  }

  test::RunPendingTasks();
  EXPECT_FALSE(loader_client->cancelled());

  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_EQ(weak_buffer.Get(), nullptr);
  EXPECT_EQ(weak_placeholder.Get(), nullptr);

  test::RunPendingTasks();
  EXPECT_TRUE(loader_client->cancelled());

  written = 0;
  EXPECT_EQ(producer_end->WriteData(base::byte_span_from_cstring("!"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_FAILED_PRECONDITION);
}

// Covers the user journey where a web app clones a fetch() Response via Tee():
// discarding one clone while keeping the other must preserve the underlying
// response stream for reading, while discarding both unread clones must cancel
// the ResponseBodyLoader and close the Mojo data pipe.
TEST_F(BodyStreamBufferTest,
       TeeUnreadBranchesGarbageCollectionCancelsOnlyWhenBothDropped) {
  V8TestingScope scope;
  auto task_runner = scope.GetDocument().GetTaskRunner(TaskType::kNetworking);

  // Part 1: Keep one branch alive across GC and verify it still reads data.
  {
    mojo::ScopedDataPipeConsumerHandle consumer_end;
    mojo::ScopedDataPipeProducerHandle producer_end;
    ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
              MOJO_RESULT_OK);

    DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
    auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
        task_runner, std::move(consumer_end), &completion_notifier);
    Persistent<DataPipeBytesConsumer::CompletionNotifier> notifier =
        completion_notifier;
    Persistent<TestResponseBodyLoaderClient> loader_client =
        MakeGarbageCollected<TestResponseBodyLoaderClient>();
    Persistent<ResponseBodyLoader> body_loader =
        MakeGarbageCollected<ResponseBodyLoader>(
            *data_pipe_consumer, *loader_client, task_runner,
            /*back_forward_cache_loader_helper=*/nullptr);

    Persistent<BodyStreamBuffer> kept_branch;
    {
      v8::HandleScope handle_scope(scope.GetIsolate());
      auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
      BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
          scope.GetScriptState(), placeholder, /*abort_signal=*/nullptr,
          /*cached_metadata_handler=*/nullptr);
      placeholder->Update(&body_loader->DrainAsBytesConsumer());

      BodyStreamBuffer* branch1 = nullptr;
      BodyStreamBuffer* branch2 = nullptr;
      buffer->Tee(&branch1, &branch2, ASSERT_NO_EXCEPTION);
      kept_branch = branch2;
    }

    scope.PerformMicrotaskCheckpoint();
    test::RunPendingTasks();
    ThreadState::Current()->CollectAllGarbageForTesting();
    test::RunPendingTasks();
    EXPECT_FALSE(loader_client->cancelled());

    size_t written = 0;
    ASSERT_EQ(producer_end->WriteData(base::byte_span_from_cstring("cloned"),
                                      MOJO_WRITE_DATA_FLAG_NONE, written),
              MOJO_RESULT_OK);
    ASSERT_EQ(written, 6u);
    producer_end.reset();
    notifier->SignalComplete();

    auto* loader_result_client =
        MakeGarbageCollected<MockFetchDataLoaderClient>();
    EXPECT_CALL(*loader_result_client,
                DidFetchDataLoadedString(String("cloned")));
    kept_branch->StartLoading(
        FetchDataLoader::CreateLoaderAsString(
            TextResourceDecoderOptions::CreateUTF8Decode()),
        loader_result_client, ASSERT_NO_EXCEPTION);
    test::RunPendingTasks();
    EXPECT_FALSE(loader_client->cancelled());
  }

  // Part 2: Drop both unread branches and verify GC cancels the loader.
  {
    mojo::ScopedDataPipeConsumerHandle consumer_end;
    mojo::ScopedDataPipeProducerHandle producer_end;
    ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
              MOJO_RESULT_OK);

    DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
    auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
        task_runner, std::move(consumer_end), &completion_notifier);
    Persistent<TestResponseBodyLoaderClient> loader_client =
        MakeGarbageCollected<TestResponseBodyLoaderClient>();
    Persistent<ResponseBodyLoader> body_loader =
        MakeGarbageCollected<ResponseBodyLoader>(
            *data_pipe_consumer, *loader_client, task_runner,
            /*back_forward_cache_loader_helper=*/nullptr);

    WeakPersistent<BodyStreamBuffer> weak_branch1;
    WeakPersistent<BodyStreamBuffer> weak_branch2;
    WeakPersistent<PlaceHolderBytesConsumer> weak_placeholder;
    {
      v8::HandleScope handle_scope(scope.GetIsolate());
      auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
      BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
          scope.GetScriptState(), placeholder, /*abort_signal=*/nullptr,
          /*cached_metadata_handler=*/nullptr);
      placeholder->Update(&body_loader->DrainAsBytesConsumer());

      BodyStreamBuffer* branch1 = nullptr;
      BodyStreamBuffer* branch2 = nullptr;
      buffer->Tee(&branch1, &branch2, ASSERT_NO_EXCEPTION);
      weak_placeholder = placeholder;
      weak_branch1 = branch1;
      weak_branch2 = branch2;
    }

    scope.PerformMicrotaskCheckpoint();
    test::RunPendingTasks();
    ThreadState::Current()->CollectAllGarbageForTesting();
    EXPECT_EQ(weak_branch1.Get(), nullptr);
    EXPECT_EQ(weak_branch2.Get(), nullptr);
    EXPECT_EQ(weak_placeholder.Get(), nullptr);

    test::RunPendingTasks();
    EXPECT_TRUE(loader_client->cancelled());

    size_t written = 0;
    EXPECT_EQ(producer_end->WriteData(base::byte_span_from_cstring("!"),
                                      MOJO_WRITE_DATA_FLAG_NONE, written),
              MOJO_RESULT_FAILED_PRECONDITION);
  }
}

// Covers the user journey where a web app issues fetch() calls whose responses
// remain unread: V8 external memory accounting must increase when the unread
// body attaches and return to baseline when the body is read to EOF, cancelled,
// drained as a data pipe, or garbage collected.
TEST_F(BodyStreamBufferTest, UnreadFetchBodyAccountsExternalMemory) {
  V8TestingScope scope;
  auto* isolate = scope.GetIsolate();
  auto task_runner = scope.GetDocument().GetTaskRunner(TaskType::kNetworking);
  constexpr int64_t kExpectedCharge = 512 * 1024;

  auto get_external_memory = [&]() {
    return V8ExternalMemoryAccounterBase::
        GetTotalAmountOfExternalAllocatedMemoryForTesting(isolate);
  };

  auto create_loader =
      [&](mojo::ScopedDataPipeProducerHandle* producer_out,
          DataPipeBytesConsumer::CompletionNotifier** notifier_out) {
        mojo::ScopedDataPipeConsumerHandle consumer_end;
        EXPECT_EQ(mojo::CreateDataPipe(nullptr, *producer_out, consumer_end),
                  MOJO_RESULT_OK);
        auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
            task_runner, std::move(consumer_end), notifier_out);
        auto* loader_client =
            MakeGarbageCollected<TestResponseBodyLoaderClient>();
        return MakeGarbageCollected<ResponseBodyLoader>(
            *data_pipe_consumer, *loader_client, task_runner,
            /*back_forward_cache_loader_helper=*/nullptr);
      };

  // Path 1: Explicit Cancel() releases the external memory charge.
  {
    const int64_t baseline = get_external_memory();
    mojo::ScopedDataPipeProducerHandle producer_end;
    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    Persistent<ResponseBodyLoader> body_loader =
        create_loader(&producer_end, &notifier);

    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
    EXPECT_GE(get_external_memory(), baseline + kExpectedCharge);

    placeholder->Cancel();
    EXPECT_LE(get_external_memory(), baseline);
    test::RunPendingTasks();
  }

  // Path 2: DrainAsDataPipe() releases the external memory charge.
  {
    const int64_t baseline = get_external_memory();
    mojo::ScopedDataPipeProducerHandle producer_end;
    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    Persistent<ResponseBodyLoader> body_loader =
        create_loader(&producer_end, &notifier);

    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
    EXPECT_GE(get_external_memory(), baseline + kExpectedCharge);

    auto drained = placeholder->DrainAsDataPipe();
    EXPECT_TRUE(drained.is_valid());
    EXPECT_LE(get_external_memory(), baseline);
    test::RunPendingTasks();
  }

  // Path 3: Reading to EOF releases the external memory charge.
  {
    const int64_t baseline = get_external_memory();
    mojo::ScopedDataPipeProducerHandle producer_end;
    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    Persistent<ResponseBodyLoader> body_loader =
        create_loader(&producer_end, &notifier);
    Persistent<DataPipeBytesConsumer::CompletionNotifier> keep_notifier =
        notifier;

    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
    EXPECT_GE(get_external_memory(), baseline + kExpectedCharge);

    size_t written = 0;
    ASSERT_EQ(producer_end->WriteData(base::byte_span_from_cstring("ok"),
                                      MOJO_WRITE_DATA_FLAG_NONE, written),
              MOJO_RESULT_OK);
    producer_end.reset();
    keep_notifier->SignalComplete();
    test::RunPendingTasks();

    base::span<const char> buf;
    ASSERT_EQ(placeholder->BeginRead(buf), BytesConsumer::Result::kOk);
    EXPECT_EQ(placeholder->EndRead(buf.size()), BytesConsumer::Result::kOk);
    EXPECT_EQ(placeholder->BeginRead(buf), BytesConsumer::Result::kDone);
    EXPECT_LE(get_external_memory(), baseline);
    test::RunPendingTasks();
  }

  // Path 4: Dropping unread + GC releases the external memory charge.
  {
    const int64_t baseline = get_external_memory();
    mojo::ScopedDataPipeProducerHandle producer_end;
    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    Persistent<ResponseBodyLoader> body_loader =
        create_loader(&producer_end, &notifier);
    {
      v8::HandleScope handle_scope(isolate);
      auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
      BodyStreamBuffer::Create(scope.GetScriptState(), placeholder,
                               /*abort_signal=*/nullptr,
                               /*cached_metadata_handler=*/nullptr);
      placeholder->Update(&body_loader->DrainAsBytesConsumer());
      EXPECT_GE(get_external_memory(), baseline + kExpectedCharge);
    }

    scope.PerformMicrotaskCheckpoint();
    test::RunPendingTasks();
    ThreadState::Current()->CollectAllGarbageForTesting();
    EXPECT_LE(get_external_memory(), baseline);
    test::RunPendingTasks();
  }

  // Path 5: Underlying stream error releases the external memory charge.
  {
    const int64_t baseline = get_external_memory();
    mojo::ScopedDataPipeProducerHandle producer_end;
    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    Persistent<ResponseBodyLoader> body_loader =
        create_loader(&producer_end, &notifier);
    Persistent<DataPipeBytesConsumer::CompletionNotifier> keep_notifier =
        notifier;

    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
    EXPECT_GE(get_external_memory(), baseline + kExpectedCharge);

    keep_notifier->SignalError(BytesConsumer::Error("network error"));
    test::RunPendingTasks();
    EXPECT_EQ(placeholder->GetPublicState(),
              BytesConsumer::PublicState::kErrored);
    EXPECT_LE(get_external_memory(), baseline);
  }

  // Path 6: Clearing after the charged isolate is no longer current still
  // releases external memory against the stored isolate.
  {
    const int64_t baseline = get_external_memory();
    mojo::ScopedDataPipeProducerHandle producer_end;
    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    Persistent<ResponseBodyLoader> body_loader =
        create_loader(&producer_end, &notifier);

    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
    EXPECT_GE(get_external_memory(), baseline + kExpectedCharge);

    int exit_depth = 0;
    while (v8::Isolate::TryGetCurrent() == isolate) {
      isolate->Exit();
      ++exit_depth;
    }
    const bool cleared_without_current_isolate =
        (v8::Isolate::TryGetCurrent() == nullptr);
    placeholder->Cancel();
    while (exit_depth-- > 0) {
      isolate->Enter();
    }

    EXPECT_TRUE(cleared_without_current_isolate);
    EXPECT_LE(get_external_memory(), baseline);
    test::RunPendingTasks();
  }
}

// Covers the user journey where a web app fires a tight burst of unread
// fetch() calls without significant JS heap allocations and without manual GC.
// V8 external memory accounting must trigger GC automatically so dropped
// ResponseBodyLoaders are cancelled and Mojo pipes do not accumulate unbounded.
TEST_F(BodyStreamBufferTest,
       UnreadFetchBurstTriggersGarbageCollectionWithoutManualGC) {
  V8TestingScope scope;
  auto* isolate = scope.GetIsolate();
  auto task_runner = scope.GetDocument().GetTaskRunner(TaskType::kNetworking);

  constexpr int kBurstCount = 256;
  HeapVector<Member<ResponseBodyLoader>> loaders;
  HeapVector<Member<TestResponseBodyLoaderClient>> clients;
  Vector<mojo::ScopedDataPipeProducerHandle> producers;
  loaders.ReserveInitialCapacity(kBurstCount);
  clients.ReserveInitialCapacity(kBurstCount);
  producers.ReserveInitialCapacity(kBurstCount);

  for (int i = 0; i < kBurstCount; ++i) {
    mojo::ScopedDataPipeConsumerHandle consumer_end;
    mojo::ScopedDataPipeProducerHandle producer_end;
    ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
              MOJO_RESULT_OK);

    DataPipeBytesConsumer::CompletionNotifier* notifier = nullptr;
    auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
        task_runner, std::move(consumer_end), &notifier);
    auto* loader_client = MakeGarbageCollected<TestResponseBodyLoaderClient>();
    auto* body_loader = MakeGarbageCollected<ResponseBodyLoader>(
        *data_pipe_consumer, *loader_client, task_runner,
        /*back_forward_cache_loader_helper=*/nullptr);

    {
      v8::HandleScope handle_scope(isolate);
      auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
      BodyStreamBuffer::Create(scope.GetScriptState(), placeholder,
                               /*abort_signal=*/nullptr,
                               /*cached_metadata_handler=*/nullptr);
      placeholder->Update(&body_loader->DrainAsBytesConsumer());
    }

    loaders.push_back(body_loader);
    clients.push_back(loader_client);
    producers.push_back(std::move(producer_end));

    // Flush microtasks/tasks periodically so ReadableStream start reactions
    // finish and V8 incremental marking / CancelSync tasks can run naturally.
    if ((i + 1) % 16 == 0) {
      scope.PerformMicrotaskCheckpoint();
      test::RunPendingTasks();
    }
  }

  scope.PerformMicrotaskCheckpoint();
  test::RunPendingTasks();

  int cancelled_count = 0;
  for (const auto& client : clients) {
    if (client->cancelled()) {
      ++cancelled_count;
    }
  }
  EXPECT_GT(cancelled_count, 0);
}

// Covers the user journey where a fetch() response arrives already closed or
// errored before any reader pulls bytes: attaching it to a
// PlaceHolderBytesConsumer must notify the client once without reporting any
// V8 external memory charge.
TEST_F(BodyStreamBufferTest,
       UpdateWithClosedOrErroredConsumerNotifiesWithoutExternalMemory) {
  V8TestingScope scope;
  auto* isolate = scope.GetIsolate();
  auto get_external_memory = [&]() {
    return V8ExternalMemoryAccounterBase::
        GetTotalAmountOfExternalAllocatedMemoryForTesting(isolate);
  };

  {
    const int64_t baseline = get_external_memory();
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    auto* client = MakeGarbageCollected<CountingBytesConsumerClient>();
    placeholder->SetClient(client);
    placeholder->Update(BytesConsumer::CreateClosed());
    EXPECT_EQ(client->num_calls(), 1);
    EXPECT_EQ(placeholder->GetPublicState(),
              BytesConsumer::PublicState::kClosed);
    EXPECT_LE(get_external_memory(), baseline);
  }

  {
    const int64_t baseline = get_external_memory();
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    auto* client = MakeGarbageCollected<CountingBytesConsumerClient>();
    placeholder->SetClient(client);
    placeholder->Update(
        BytesConsumer::CreateErrored(BytesConsumer::Error("network error")));
    EXPECT_EQ(client->num_calls(), 1);
    EXPECT_EQ(placeholder->GetPublicState(),
              BytesConsumer::PublicState::kErrored);
    EXPECT_LE(get_external_memory(), baseline);
  }
}

// Covers the end-to-end user journey where JavaScript receives a full Response
// wrapper (Response -> FetchResponseData -> BodyStreamBuffer ->
// PlaceHolderBytesConsumer -> ResponseBodyLoader -> DataPipeBytesConsumer) and
// discards it without reading or cancelling its body. Garbage collection must
// reclaim the Response and cancel the underlying loader.
TEST_F(BodyStreamBufferTest,
       UnreadResponseGarbageCollectionCancelsResponseBodyLoader) {
  V8TestingScope scope;
  auto task_runner = scope.GetDocument().GetTaskRunner(TaskType::kNetworking);

  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
            MOJO_RESULT_OK);

  DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
  auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
      task_runner, std::move(consumer_end), &completion_notifier);
  Persistent<TestResponseBodyLoaderClient> loader_client =
      MakeGarbageCollected<TestResponseBodyLoaderClient>();
  Persistent<ResponseBodyLoader> body_loader =
      MakeGarbageCollected<ResponseBodyLoader>(
          *data_pipe_consumer, *loader_client, task_runner,
          /*back_forward_cache_loader_helper=*/nullptr);

  WeakPersistent<Response> weak_response;
  WeakPersistent<BodyStreamBuffer> weak_buffer;
  WeakPersistent<PlaceHolderBytesConsumer> weak_placeholder;
  {
    v8::HandleScope handle_scope(scope.GetIsolate());
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    BodyStreamBuffer* buffer = BodyStreamBuffer::Create(
        scope.GetScriptState(), placeholder, /*abort_signal=*/nullptr,
        /*cached_metadata_handler=*/nullptr);
    FetchResponseData* response_data =
        FetchResponseData::CreateWithBuffer(buffer);
    Response* response =
        Response::Create(scope.GetExecutionContext(), response_data);
    v8::Local<v8::Value> v8_response =
        ToV8Traits<Response>::ToV8(scope.GetScriptState(), response);
    ASSERT_FALSE(v8_response.IsEmpty());

    weak_response = response;
    weak_buffer = buffer;
    weak_placeholder = placeholder;
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
  }

  scope.PerformMicrotaskCheckpoint();
  test::RunPendingTasks();
  EXPECT_FALSE(loader_client->cancelled());

  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_EQ(weak_response.Get(), nullptr);
  EXPECT_EQ(weak_buffer.Get(), nullptr);
  EXPECT_EQ(weak_placeholder.Get(), nullptr);

  test::RunPendingTasks();
  EXPECT_TRUE(loader_client->cancelled());

  size_t written = 0;
  EXPECT_EQ(producer_end->WriteData(base::byte_span_from_cstring("!"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_FAILED_PRECONDITION);
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace

}  // namespace blink
