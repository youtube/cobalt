// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/core/fetch/place_holder_bytes_consumer.h"

#include <utility>

#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/renderer/platform/loader/fetch/data_pipe_bytes_consumer.h"
#include "third_party/blink/renderer/platform/loader/testing/replaying_bytes_consumer.h"
#include "third_party/blink/renderer/platform/scheduler/test/fake_task_runner.h"

#if BUILDFLAG(IS_COBALT)
#include <string>

#include "base/containers/span.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/heap/persistent.h"
#include "third_party/blink/renderer/platform/heap/thread_state.h"
#include "third_party/blink/renderer/platform/loader/fetch/response_body_loader.h"
#include "third_party/blink/renderer/platform/loader/fetch/response_body_loader_client.h"
#include "third_party/blink/renderer/platform/testing/task_environment.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace blink {
namespace {

#if BUILDFLAG(IS_COBALT)
// Counts BytesConsumer::Client state-change notifications for unit tests.
class CountingClient final : public GarbageCollected<CountingClient>,
                             public BytesConsumer::Client {
 public:
  void OnStateChange() override { ++num_calls_; }
  String DebugName() const override { return "CountingClient"; }
  int num_calls() const { return num_calls_; }

 private:
  int num_calls_ = 0;
};

// Minimal ResponseBodyLoaderClient stub that records terminal loader callbacks.
class TestResponseBodyLoaderClient final
    : public GarbageCollected<TestResponseBodyLoaderClient>,
      public ResponseBodyLoaderClient {
 public:
  void DidReceiveData(base::span<const char> data) override {}
  void DidReceiveDecodedData(
      const String& data,
      std::unique_ptr<ParkableStringImpl::SecureDigest> digest) override {}
  void DidFinishLoadingBody() override { finished_ = true; }
  void DidFailLoadingBody() override { failed_ = true; }
  void DidCancelLoadingBody() override { cancelled_ = true; }

  bool finished() const { return finished_; }
  bool failed() const { return failed_; }
  bool cancelled() const { return cancelled_; }

 private:
  bool finished_ = false;
  bool failed_ = false;
  bool cancelled_ = false;
};
#endif  // BUILDFLAG(IS_COBALT)

class PlaceHolderBytesConsumerTest : public testing::Test {
 public:
  using Command = ReplayingBytesConsumer::Command;
  using PublicState = BytesConsumer::PublicState;
  using Result = BytesConsumer::Result;
  using BlobSizePolicy = BytesConsumer::BlobSizePolicy;
#if BUILDFLAG(IS_COBALT)

 private:
  test::TaskEnvironment task_environment_;
#endif  // BUILDFLAG(IS_COBALT)
};

TEST_F(PlaceHolderBytesConsumerTest, Construct) {
  auto* consumer = MakeGarbageCollected<PlaceHolderBytesConsumer>();

  base::span<const char> buffer;

  EXPECT_EQ(consumer->GetPublicState(), PublicState::kReadableOrWaiting);
  EXPECT_FALSE(consumer->DrainAsBlobDataHandle(
      BlobSizePolicy::kAllowBlobWithInvalidSize));
  EXPECT_FALSE(consumer->DrainAsFormData());
  EXPECT_FALSE(consumer->DrainAsDataPipe());

  Result result = consumer->BeginRead(buffer);
  EXPECT_EQ(result, Result::kShouldWait);
  EXPECT_TRUE(buffer.empty());
}

TEST_F(PlaceHolderBytesConsumerTest, Update) {
  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  auto* consumer = MakeGarbageCollected<PlaceHolderBytesConsumer>();

  auto* actual_bytes_consumer =
      MakeGarbageCollected<ReplayingBytesConsumer>(task_runner);
  actual_bytes_consumer->Add(Command(Command::kDataAndDone, "hello"));

  base::span<const char> buffer;

  EXPECT_EQ(PublicState::kReadableOrWaiting, consumer->GetPublicState());
  ASSERT_EQ(Result::kShouldWait, consumer->BeginRead(buffer));
  consumer->Update(actual_bytes_consumer);

  EXPECT_EQ(consumer->GetPublicState(), PublicState::kReadableOrWaiting);

  Result result = consumer->BeginRead(buffer);
  EXPECT_EQ(result, Result::kOk);
  ASSERT_EQ(buffer.size(), 5u);
  EXPECT_EQ(String(base::as_bytes(buffer)), "hello");

  result = consumer->EndRead(buffer.size());
  EXPECT_EQ(result, Result::kDone);

  EXPECT_EQ(consumer->GetPublicState(), PublicState::kClosed);
}

TEST_F(PlaceHolderBytesConsumerTest, DrainAsDataPipe) {
  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  auto result = mojo::CreateDataPipe(nullptr, producer_end, consumer_end);

  ASSERT_EQ(result, MOJO_RESULT_OK);

  DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;

  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  auto* consumer = MakeGarbageCollected<PlaceHolderBytesConsumer>();
  auto* actual_bytes_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
      task_runner, std::move(consumer_end), &completion_notifier);

  EXPECT_EQ(consumer->GetPublicState(), PublicState::kReadableOrWaiting);
  EXPECT_FALSE(consumer->DrainAsBlobDataHandle(
      BlobSizePolicy::kAllowBlobWithInvalidSize));
  EXPECT_FALSE(consumer->DrainAsFormData());
  EXPECT_FALSE(consumer->DrainAsDataPipe());

  consumer->Update(actual_bytes_consumer);

  EXPECT_TRUE(consumer->DrainAsDataPipe());
}

TEST_F(PlaceHolderBytesConsumerTest, Cancel) {
  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  auto* actual_bytes_consumer =
      MakeGarbageCollected<ReplayingBytesConsumer>(task_runner);
  actual_bytes_consumer->Add(Command(Command::kData, "hello"));
  auto* consumer = MakeGarbageCollected<PlaceHolderBytesConsumer>();

  base::span<const char> buffer;

  EXPECT_EQ(consumer->GetPublicState(), PublicState::kReadableOrWaiting);

  consumer->Cancel();

  EXPECT_EQ(consumer->GetPublicState(), PublicState::kClosed);
  Result result = consumer->BeginRead(buffer);
  EXPECT_EQ(result, Result::kDone);
  EXPECT_TRUE(buffer.empty());

  consumer->Update(actual_bytes_consumer);

#if BUILDFLAG(IS_COBALT)
  EXPECT_TRUE(actual_bytes_consumer->IsCancelled());
#endif  // BUILDFLAG(IS_COBALT)
  EXPECT_EQ(consumer->GetPublicState(), PublicState::kClosed);
  result = consumer->BeginRead(buffer);
  EXPECT_EQ(result, Result::kDone);
  EXPECT_TRUE(buffer.empty());
}

#if BUILDFLAG(IS_COBALT)
// Covers the user journey where a web app calls fetch() and discards the
// Response without reading or cancelling its body while the network loader is
// still rooted. Garbage collection must collect the placeholder and its client,
// cancel the underlying ResponseBodyLoader, and close the Mojo data pipe.
TEST_F(PlaceHolderBytesConsumerTest,
       GarbageCollectionCancelsRootedUnderlyingResponseBodyLoader) {
  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
            MOJO_RESULT_OK);

  size_t written = 0;
  ASSERT_EQ(producer_end->WriteData(base::byte_span_from_cstring("hello"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_OK);
  ASSERT_EQ(written, 5u);

  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
  auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
      task_runner, std::move(consumer_end), &completion_notifier);
  Persistent<TestResponseBodyLoaderClient> loader_client =
      MakeGarbageCollected<TestResponseBodyLoaderClient>();
  Persistent<ResponseBodyLoader> body_loader =
      MakeGarbageCollected<ResponseBodyLoader>(
          *data_pipe_consumer, *loader_client, task_runner,
          /*back_forward_cache_loader_helper=*/nullptr);

  WeakPersistent<PlaceHolderBytesConsumer> weak_placeholder;
  WeakPersistent<CountingClient> weak_client;
  {
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    auto* client = MakeGarbageCollected<CountingClient>();
    weak_placeholder = placeholder;
    weak_client = client;
    placeholder->SetClient(client);
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
  }

  task_runner->RunUntilIdle();
  EXPECT_FALSE(loader_client->cancelled());

  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_EQ(weak_placeholder.Get(), nullptr);
  EXPECT_EQ(weak_client.Get(), nullptr);

  task_runner->RunUntilIdle();
  EXPECT_TRUE(loader_client->cancelled());

  written = 0;
  EXPECT_EQ(producer_end->WriteData(base::byte_span_from_cstring("!"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_FAILED_PRECONDITION);
}

// Covers the user journey where a web app retains a fetch() Response across
// garbage collection cycles before reading its body. The underlying loader must
// stay open, forward state-change notifications, and deliver all response
// bytes.
TEST_F(PlaceHolderBytesConsumerTest,
       KeptAliveAcrossGarbageCollectionStillReceivesData) {
  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
            MOJO_RESULT_OK);

  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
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
  Persistent<PlaceHolderBytesConsumer> placeholder =
      MakeGarbageCollected<PlaceHolderBytesConsumer>();
  Persistent<CountingClient> client = MakeGarbageCollected<CountingClient>();

  placeholder->SetClient(client);
  placeholder->Update(&body_loader->DrainAsBytesConsumer());
  const int calls_after_update = client->num_calls();

  ThreadState::Current()->CollectAllGarbageForTesting();
  task_runner->RunUntilIdle();
  EXPECT_FALSE(loader_client->cancelled());

  size_t written = 0;
  ASSERT_EQ(producer_end->WriteData(base::byte_span_from_cstring("hello"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_OK);
  ASSERT_EQ(written, 5u);
  producer_end.reset();
  notifier->SignalComplete();
  task_runner->RunUntilIdle();

  EXPECT_GT(client->num_calls(), calls_after_update);

  base::span<const char> buffer;
  ASSERT_EQ(placeholder->BeginRead(buffer), Result::kOk);
  ASSERT_EQ(buffer.size(), 5u);
  EXPECT_EQ(String(base::as_bytes(buffer)), "hello");
  EXPECT_EQ(placeholder->EndRead(buffer.size()), Result::kOk);
  EXPECT_EQ(placeholder->BeginRead(buffer), Result::kDone);
  task_runner->RunUntilIdle();

  EXPECT_FALSE(loader_client->cancelled());
  EXPECT_TRUE(loader_client->finished());
}

// Covers document or execution-context teardown where both the fetch() Response
// wrapper and the underlying ResponseBodyLoader become unreachable in the same
// GC cycle. Pre-finalization must not resurrect the dying loader.
TEST_F(
    PlaceHolderBytesConsumerTest,
    SimultaneousGarbageCollectionWithUnrootedResponseBodyLoaderDoesNotCrash) {
  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  WeakPersistent<ResponseBodyLoader> weak_loader;
  WeakPersistent<PlaceHolderBytesConsumer> weak_placeholder;
  {
    auto* underlying_consumer =
        MakeGarbageCollected<ReplayingBytesConsumer>(task_runner);
    underlying_consumer->Add(Command(Command::kWait));
    auto* loader_client = MakeGarbageCollected<TestResponseBodyLoaderClient>();
    auto* body_loader = MakeGarbageCollected<ResponseBodyLoader>(
        *underlying_consumer, *loader_client, task_runner,
        /*back_forward_cache_loader_helper=*/nullptr);
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    auto* client = MakeGarbageCollected<CountingClient>();
    weak_loader = body_loader;
    weak_placeholder = placeholder;
    placeholder->SetClient(client);
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
  }

  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_EQ(weak_loader.Get(), nullptr);
  EXPECT_EQ(weak_placeholder.Get(), nullptr);
  task_runner->RunUntilIdle();
}

// Covers transferring a response body from BodyStreamBuffer to a consumer such
// as FetchDataLoader (response.text()) or Tee (response.clone()), which calls
// ClearClient() followed by SetClient() with the new client.
TEST_F(PlaceHolderBytesConsumerTest, ClearClientThenSetClientForwardsSignals) {
  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  auto* replaying = MakeGarbageCollected<ReplayingBytesConsumer>(task_runner);
  replaying->Add(Command(Command::kWait));
  replaying->Add(Command(Command::kDataAndDone, "hello"));

  auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
  auto* client1 = MakeGarbageCollected<CountingClient>();
  auto* client2 = MakeGarbageCollected<CountingClient>();

  placeholder->SetClient(client1);
  placeholder->Update(replaying);
  const int client1_calls = client1->num_calls();

  placeholder->ClearClient();
  placeholder->SetClient(client2);

  replaying->TriggerOnStateChange();
  EXPECT_EQ(client1->num_calls(), client1_calls);
  EXPECT_EQ(client2->num_calls(), 1);
}

// Covers draining a fetch() response body as a Mojo data pipe (for example,
// passing a Response to FetchEvent.respondWith() or Cache Storage) and then
// letting the PlaceHolderBytesConsumer be collected while the drained pipe is
// still being read.
TEST_F(PlaceHolderBytesConsumerTest,
       DrainAsDataPipeThenGarbageCollectionDoesNotCancelUnderlying) {
  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
            MOJO_RESULT_OK);

  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
  auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
      task_runner, std::move(consumer_end), &completion_notifier);
  Persistent<TestResponseBodyLoaderClient> loader_client =
      MakeGarbageCollected<TestResponseBodyLoaderClient>();
  Persistent<ResponseBodyLoader> body_loader =
      MakeGarbageCollected<ResponseBodyLoader>(
          *data_pipe_consumer, *loader_client, task_runner,
          /*back_forward_cache_loader_helper=*/nullptr);

  WeakPersistent<PlaceHolderBytesConsumer> weak_placeholder;
  mojo::ScopedDataPipeConsumerHandle drained_pipe;
  {
    auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
    weak_placeholder = placeholder;
    placeholder->Update(&body_loader->DrainAsBytesConsumer());
    drained_pipe = placeholder->DrainAsDataPipe();
    ASSERT_TRUE(drained_pipe.is_valid());
  }

  ThreadState::Current()->CollectAllGarbageForTesting();
  EXPECT_EQ(weak_placeholder.Get(), nullptr);
  task_runner->RunUntilIdle();
  EXPECT_FALSE(loader_client->cancelled());

  size_t written = 0;
  ASSERT_EQ(producer_end->WriteData(base::byte_span_from_cstring("pipe"),
                                    MOJO_WRITE_DATA_FLAG_NONE, written),
            MOJO_RESULT_OK);
  ASSERT_EQ(written, 4u);

  std::string read_buffer(4, '\0');
  size_t read_bytes = 0;
  ASSERT_EQ(drained_pipe->ReadData(MOJO_READ_DATA_FLAG_NONE,
                                   base::as_writable_byte_span(read_buffer),
                                   read_bytes),
            MOJO_RESULT_OK);
  EXPECT_EQ(read_bytes, 4u);
  EXPECT_EQ(read_buffer, "pipe");
}

// Covers draining a fetch() response body as a Mojo data pipe while the
// consumer remains retained (for example, FetchDataLoaderAsDataPipe or
// response.blob()), then receiving a deferred completion signal from the
// network loader: the retained client must still receive OnStateChange().
TEST_F(PlaceHolderBytesConsumerTest,
       DrainAsDataPipeThenDeferredSignalCompleteNotifiesRetainedClient) {
  mojo::ScopedDataPipeConsumerHandle consumer_end;
  mojo::ScopedDataPipeProducerHandle producer_end;
  ASSERT_EQ(mojo::CreateDataPipe(nullptr, producer_end, consumer_end),
            MOJO_RESULT_OK);

  auto task_runner = base::MakeRefCounted<scheduler::FakeTaskRunner>();
  DataPipeBytesConsumer::CompletionNotifier* completion_notifier = nullptr;
  auto* data_pipe_consumer = MakeGarbageCollected<DataPipeBytesConsumer>(
      task_runner, std::move(consumer_end), &completion_notifier);
  Persistent<DataPipeBytesConsumer::CompletionNotifier> keep_notifier =
      completion_notifier;
  Persistent<TestResponseBodyLoaderClient> loader_client =
      MakeGarbageCollected<TestResponseBodyLoaderClient>();
  Persistent<ResponseBodyLoader> body_loader =
      MakeGarbageCollected<ResponseBodyLoader>(
          *data_pipe_consumer, *loader_client, task_runner,
          /*back_forward_cache_loader_helper=*/nullptr);

  auto* placeholder = MakeGarbageCollected<PlaceHolderBytesConsumer>();
  auto* client = MakeGarbageCollected<CountingClient>();
  placeholder->SetClient(client);
  placeholder->Update(&body_loader->DrainAsBytesConsumer());

  mojo::ScopedDataPipeConsumerHandle drained_pipe =
      placeholder->DrainAsDataPipe();
  ASSERT_TRUE(drained_pipe.is_valid());
  ASSERT_EQ(placeholder->GetPublicState(),
            BytesConsumer::PublicState::kReadableOrWaiting);

  const int calls_before_complete = client->num_calls();
  producer_end.reset();
  keep_notifier->SignalComplete();
  task_runner->RunUntilIdle();

  EXPECT_EQ(placeholder->GetPublicState(), BytesConsumer::PublicState::kClosed);
  EXPECT_GT(client->num_calls(), calls_before_complete);
  EXPECT_FALSE(loader_client->cancelled());
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace
}  // namespace blink
