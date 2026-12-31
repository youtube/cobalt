// Copyright 2016 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>

#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/renderer/platform/heap/collection_support/heap_deque.h"
#include "third_party/blink/renderer/platform/heap/collection_support/heap_hash_map.h"
#include "third_party/blink/renderer/platform/heap/collection_support/heap_hash_set.h"
#include "third_party/blink/renderer/platform/heap/collection_support/heap_linked_hash_set.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/heap/heap_test_utilities.h"
#include "third_party/blink/renderer/platform/heap/persistent.h"
#include "third_party/blink/renderer/platform/wtf/allocator/allocator.h"
#include "third_party/blink/renderer/platform/wtf/deque.h"
#include "third_party/blink/renderer/platform/wtf/hash_map.h"
#include "third_party/blink/renderer/platform/wtf/linked_hash_set.h"
#include "third_party/blink/renderer/platform/wtf/vector.h"

#if BUILDFLAG(IS_COBALT)
#include "base/features.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "gin/public/isolate_holder.h"
#include "gin/public/v8_platform.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/cppgc/custom-space.h"
#include "v8/include/cppgc/garbage-collected.h"
#include "v8/include/cppgc/heap-statistics.h"
#include "v8/include/cppgc/member.h"
#include "v8/include/cppgc/persistent.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-initialization.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace {

class IntWrapper : public blink::GarbageCollected<IntWrapper> {
 public:
  static IntWrapper* Create(int x) {
    return blink::MakeGarbageCollected<IntWrapper>(x);
  }

  virtual ~IntWrapper() = default;

  void Trace(blink::Visitor* visitor) const {
  }

  int Value() const { return x_; }

  bool operator==(const IntWrapper& other) const {
    return other.Value() == Value();
  }

  unsigned GetHash() { return WTF::GetHash(x_); }

  explicit IntWrapper(int x) : x_(x) {}

 private:
  IntWrapper() = delete;

  int x_;
};

static_assert(WTF::IsTraceable<IntWrapper>::value,
              "IsTraceable<> template failed to recognize trace method.");

}  // namespace

using IntVector = blink::GCedHeapVector<blink::Member<IntWrapper>>;
WTF_ALLOW_CLEAR_UNUSED_SLOTS_WITH_MEM_FUNCTIONS(IntVector)
using IntDeque = blink::GCedHeapDeque<blink::Member<IntWrapper>>;
using IntMap = blink::GCedHeapHashMap<blink::Member<IntWrapper>, int>;

namespace blink {

class HeapCompactTest : public TestSupportingGC {
 public:
  void PerformHeapCompaction() {
    CompactionTestDriver(ThreadState::Current()).ForceCompactionForNextGC();
    PreciselyCollectGarbage();
  }
};

TEST_F(HeapCompactTest, CompactVector) {
  ClearOutOldGarbage();

  IntWrapper* val = IntWrapper::Create(1);
  Persistent<IntVector> vector = MakeGarbageCollected<IntVector>(10, val);
  EXPECT_EQ(10u, vector->size());

  for (IntWrapper* item : *vector)
    EXPECT_EQ(val, item);

  PerformHeapCompaction();

  for (IntWrapper* item : *vector)
    EXPECT_EQ(val, item);
}

TEST_F(HeapCompactTest, CompactHashMap) {
  ClearOutOldGarbage();

  Persistent<IntMap> int_map = MakeGarbageCollected<IntMap>();
  for (wtf_size_t i = 0; i < 100; ++i) {
    IntWrapper* val = IntWrapper::Create(i);
    int_map->insert(val, 100 - i);
  }

  EXPECT_EQ(100u, int_map->size());
  for (auto k : *int_map)
    EXPECT_EQ(k.key->Value(), 100 - k.value);

  PerformHeapCompaction();

  for (auto k : *int_map)
    EXPECT_EQ(k.key->Value(), 100 - k.value);
}

TEST_F(HeapCompactTest, CompactVectorOfVector) {
  ClearOutOldGarbage();

  using IntVectorVector = GCedHeapVector<IntVector>;

  Persistent<IntVectorVector> int_vector_vector =
      MakeGarbageCollected<IntVectorVector>();
  for (size_t i = 0; i < 10; ++i) {
    blink::HeapVector<blink::Member<IntWrapper>> vector;
    for (wtf_size_t j = 0; j < 10; ++j) {
      IntWrapper* val = IntWrapper::Create(j);
      vector.push_back(val);
    }
    int_vector_vector->push_back(vector);
  }

  EXPECT_EQ(10u, int_vector_vector->size());
  {
    int i = 0;
    for (auto& vector : *int_vector_vector) {
      EXPECT_EQ(10u, vector.size());
      for (auto item : vector) {
        EXPECT_EQ(item->Value(), i % 10);
        i++;
      }
    }
  }

  PerformHeapCompaction();

  {
    int i = 0;
    EXPECT_EQ(10u, int_vector_vector->size());
    for (auto& vector : *int_vector_vector) {
      EXPECT_EQ(10u, vector.size());
      for (auto item : vector) {
        EXPECT_EQ(item->Value(), i % 10);
        i++;
      }
    }
  }
}

TEST_F(HeapCompactTest, CompactHashPartVector) {
  ClearOutOldGarbage();

  using IntVectorMap = GCedHeapHashMap<int, Member<IntVector>>;

  Persistent<IntVectorMap> int_vector_map =
      MakeGarbageCollected<IntVectorMap>();
  for (wtf_size_t i = 0; i < 10; ++i) {
    IntVector* vector = MakeGarbageCollected<IntVector>();
    for (wtf_size_t j = 0; j < 10; ++j) {
      vector->push_back(IntWrapper::Create(j));
    }
    int_vector_map->insert(1 + i, vector);
  }

  EXPECT_EQ(10u, int_vector_map->size());
  for (const IntVector* int_vector : int_vector_map->Values()) {
    EXPECT_EQ(10u, int_vector->size());
    for (wtf_size_t i = 0; i < int_vector->size(); ++i) {
      EXPECT_EQ(static_cast<int>(i), (*int_vector)[i]->Value());
    }
  }

  PerformHeapCompaction();

  EXPECT_EQ(10u, int_vector_map->size());
  for (const IntVector* int_vector : int_vector_map->Values()) {
    EXPECT_EQ(10u, int_vector->size());
    for (wtf_size_t i = 0; i < int_vector->size(); ++i) {
      EXPECT_EQ(static_cast<int>(i), (*int_vector)[i]->Value());
    }
  }
}

TEST_F(HeapCompactTest, CompactDeques) {
  Persistent<IntDeque> deque = MakeGarbageCollected<IntDeque>();
  for (int i = 0; i < 8; ++i) {
    deque->push_front(IntWrapper::Create(i));
  }
  EXPECT_EQ(8u, deque->size());

  for (wtf_size_t i = 0; i < deque->size(); ++i)
    EXPECT_EQ(static_cast<int>(7 - i), deque->at(i)->Value());

  PerformHeapCompaction();

  for (wtf_size_t i = 0; i < deque->size(); ++i)
    EXPECT_EQ(static_cast<int>(7 - i), deque->at(i)->Value());
}

TEST_F(HeapCompactTest, CompactLinkedHashSet) {
  using OrderedHashSet = GCedHeapLinkedHashSet<Member<IntWrapper>>;
  Persistent<OrderedHashSet> set = MakeGarbageCollected<OrderedHashSet>();
  for (int i = 0; i < 13; ++i) {
    IntWrapper* value = IntWrapper::Create(i);
    set->insert(value);
  }
  EXPECT_EQ(13u, set->size());

  int expected = 0;
  for (IntWrapper* v : *set) {
    EXPECT_EQ(expected, v->Value());
    expected++;
  }

  for (int i = 1; i < 13; i += 2) {
    auto it = set->begin();
    for (int j = 0; j < (i + 1) / 2; ++j) {
      ++it;
    }
    set->erase(it);
  }
  EXPECT_EQ(7u, set->size());

  expected = 0;
  for (IntWrapper* v : *set) {
    EXPECT_EQ(expected, v->Value());
    expected += 2;
  }

  PerformHeapCompaction();

  expected = 0;
  for (IntWrapper* v : *set) {
    EXPECT_EQ(expected, v->Value());
    expected += 2;
  }
  EXPECT_EQ(7u, set->size());
}

TEST_F(HeapCompactTest, CompactLinkedHashSetVector) {
  using OrderedHashSet = GCedHeapLinkedHashSet<Member<IntVector>>;
  Persistent<OrderedHashSet> set = MakeGarbageCollected<OrderedHashSet>();
  for (int i = 0; i < 13; ++i) {
    IntWrapper* value = IntWrapper::Create(i);
    IntVector* vector = MakeGarbageCollected<IntVector>(19, value);
    set->insert(vector);
  }
  EXPECT_EQ(13u, set->size());

  int expected = 0;
  for (IntVector* v : *set) {
    EXPECT_EQ(expected, (*v)[0]->Value());
    expected++;
  }

  PerformHeapCompaction();

  expected = 0;
  for (IntVector* v : *set) {
    EXPECT_EQ(expected, (*v)[0]->Value());
    expected++;
  }
}

TEST_F(HeapCompactTest, CompactLinkedHashSetMap) {
  using Inner = GCedHeapHashSet<Member<IntWrapper>>;
  using OrderedHashSet = GCedHeapLinkedHashSet<Member<Inner>>;

  Persistent<OrderedHashSet> set = MakeGarbageCollected<OrderedHashSet>();
  for (int i = 0; i < 13; ++i) {
    IntWrapper* value = IntWrapper::Create(i);
    Inner* inner = MakeGarbageCollected<Inner>();
    inner->insert(value);
    set->insert(inner);
  }
  EXPECT_EQ(13u, set->size());

  int expected = 0;
  for (const Inner* v : *set) {
    EXPECT_EQ(1u, v->size());
    EXPECT_EQ(expected, (*v->begin())->Value());
    expected++;
  }

  PerformHeapCompaction();

  expected = 0;
  for (const Inner* v : *set) {
    EXPECT_EQ(1u, v->size());
    EXPECT_EQ(expected, (*v->begin())->Value());
    expected++;
  }
}

TEST_F(HeapCompactTest, CompactLinkedHashSetNested) {
  using Inner = GCedHeapLinkedHashSet<Member<IntWrapper>>;
  using OrderedHashSet = GCedHeapLinkedHashSet<Member<Inner>>;

  Persistent<OrderedHashSet> set = MakeGarbageCollected<OrderedHashSet>();
  for (int i = 0; i < 13; ++i) {
    IntWrapper* value = IntWrapper::Create(i);
    Inner* inner = MakeGarbageCollected<Inner>();
    inner->insert(value);
    set->insert(inner);
  }
  EXPECT_EQ(13u, set->size());

  int expected = 0;
  for (const Inner* v : *set) {
    EXPECT_EQ(1u, v->size());
    EXPECT_EQ(expected, (*v->begin())->Value());
    expected++;
  }

  PerformHeapCompaction();

  expected = 0;
  for (const Inner* v : *set) {
    EXPECT_EQ(1u, v->size());
    EXPECT_EQ(expected, (*v->begin())->Value());
    expected++;
  }
}

TEST_F(HeapCompactTest, CompactInlinedBackingStore) {
  // Regression test: https://crbug.com/875044
  //
  // This test checks that compaction properly updates pointers to statically
  // allocated inline backings, see e.g. Vector::inline_buffer_.

  // Use a Key with pre-defined hash traits.
  using Key = Member<IntWrapper>;
  // Value uses a statically allocated inline backing of size 64. As long as no
  // more than elements are added no out-of-line allocation is triggered.
  // The internal forwarding pointer to the inlined storage needs to be handled
  // by compaction.
  using Value = GCedHeapVector<Member<IntWrapper>, 64>;
  using MapWithInlinedBacking = GCedHeapHashMap<Key, Member<Value>>;

  Persistent<MapWithInlinedBacking> map =
      MakeGarbageCollected<MapWithInlinedBacking>();
  {
    // Create a map that is reclaimed during compaction.
    (MakeGarbageCollected<MapWithInlinedBacking>())
        ->insert(IntWrapper::Create(1), MakeGarbageCollected<Value>());

    IntWrapper* wrapper = IntWrapper::Create(1);
    Value* storage = MakeGarbageCollected<Value>();
    storage->push_front(wrapper);
    map->insert(wrapper, std::move(storage));
  }
  PerformHeapCompaction();
  // The first GC should update the pointer accordingly and thus not crash on
  // the second GC.
  PerformHeapCompaction();
}

struct Dummy final {};

struct NestedType final {
  DISALLOW_NEW();

  static size_t num_dtor_checks;

  NestedType() {
    vec.emplace_back();
    CHECK_EQ(vec.size(), 1u);
    CheckValidInlineBuffer();
  }
  ~NestedType() {
    if (vec.size() > 0) {
      num_dtor_checks++;
      CheckValidInlineBuffer();
    }
  }

  void CheckValidInlineBuffer() const {
    if (!Vector<Dummy, 4>::SupportsInlineCapacity()) {
      return;
    }

    const auto front = reinterpret_cast<uintptr_t>(&vec.front());
    // Since the vector has inline capacity, the front must be somewhere within
    // the vector itself.
    CHECK(reinterpret_cast<uintptr_t>(&vec) <= front &&
          front < reinterpret_cast<uintptr_t>(&vec) + sizeof(vec));
  }

  void Trace(Visitor* visitor) const {}

  Vector<Dummy, 4> vec;
};

size_t NestedType::num_dtor_checks = 0;

}  // namespace blink

namespace WTF {
template <>
struct VectorTraits<blink::NestedType> : VectorTraitsBase<blink::NestedType> {
  static constexpr bool kCanClearUnusedSlotsWithMemset = true;
};
}  // namespace WTF

namespace blink {

TEST_F(HeapCompactTest, AvoidCompactionWhenTraitsProhibitMemcpy) {
  // Regression test: https://crbug.com/1478343
  //
  // This test checks that compaction does not happen in cases where
  // `VectorTraits<T>::kCanMoveWithMemcpy` doesn't hold.

  static_assert(WTF::VectorTraits<NestedType>::kCanMoveWithMemcpy == false,
                "should not allow move using memcpy");
  // Create a vector with a backing store that immediately gets reclaimed. The
  // backing store leaves free memory to be reused for compaction.
  MakeGarbageCollected<GCedHeapVector<NestedType>>()->emplace_back();
  // The vector that is actually connected.
  Persistent<GCedHeapVector<NestedType>> vec =
      MakeGarbageCollected<GCedHeapVector<NestedType>>();
  vec->emplace_back();
  PerformHeapCompaction();
  vec = nullptr;
  PreciselyCollectGarbage();
  PreciselyCollectGarbage();
  EXPECT_EQ(NestedType::num_dtor_checks, 2u);
}

#if BUILDFLAG(IS_COBALT)
}  // namespace blink

namespace cppgc {

class CobaltCompactableTestSpace
    : public CustomSpace<CobaltCompactableTestSpace> {
 public:
  static constexpr size_t kSpaceIndex = 0;
  static constexpr bool kSupportsCompaction = true;
};

constexpr size_t CobaltCompactableTestSpace::kSpaceIndex;

}  // namespace cppgc

namespace blink {
namespace {

class CobaltCompactablePayload final
    : public cppgc::GarbageCollected<CobaltCompactablePayload> {
 public:
  static constexpr size_t kPayloadBytes = 16 * 1024;
  void Trace(cppgc::Visitor*) const {}
  uint8_t payload[kPayloadBytes] = {};
};

}  // namespace
}  // namespace blink

namespace cppgc {
template <>
struct SpaceTrait<blink::CobaltCompactablePayload> {
  using Space = CobaltCompactableTestSpace;
};
}  // namespace cppgc

namespace blink {
namespace {

class CobaltCompactableHolder final
    : public cppgc::GarbageCollected<CobaltCompactableHolder> {
 public:
  static constexpr size_t kCount = 64;

  explicit CobaltCompactableHolder(cppgc::AllocationHandle& allocation_handle) {
    for (size_t i = 0; i < kCount; ++i) {
      items[i] = cppgc::MakeGarbageCollected<CobaltCompactablePayload>(
          allocation_handle);
    }
  }

  void Trace(cppgc::Visitor* visitor) const {
    for (size_t i = 0; i < kCount; ++i) {
      visitor->Trace(items[i]);
      visitor->RegisterMovableReference(items[i].GetSlotForTesting());
    }
  }

  cppgc::subtle::UncompressedMember<CobaltCompactablePayload> items[kCount]{};
};

class MemoryReducerCppPayload final
    : public cppgc::GarbageCollected<MemoryReducerCppPayload> {
 public:
  // Exceeds cppgc's 64 KiB large-object threshold so pages are reclaimed via
  // FreeLargePageMemory() during sweeping even in DEBUG/devel builds where
  // NormalPageMemoryPool discarding is disabled by !CanDiscardMemory().
  static constexpr size_t kPayloadBytes = 128 * 1024;
  void Trace(cppgc::Visitor*) const {}
  uint8_t payload[kPayloadBytes] = {};
};

class MemoryReducerSmallCppPayload final
    : public cppgc::GarbageCollected<MemoryReducerSmallCppPayload> {
 public:
  // Fits on 128 KiB Oilpan normal pages (~7 objects per page) so pinning 1 of
  // every 8 objects creates high page-level fragmentation.
  static constexpr size_t kPayloadBytes = 16 * 1024;
  void Trace(cppgc::Visitor*) const {}
  uint8_t payload[kPayloadBytes] = {};
};

struct MemoryReducerGCStats {
  int mark_compact_count = 0;
  int reducer_gc_count = 0;
  int forced_gc_count = 0;
};

void OnMemoryReducerGCEpilogue(v8::Isolate* isolate,
                               v8::GCType type,
                               v8::GCCallbackFlags flags,
                               void* data) {
  auto* stats = static_cast<MemoryReducerGCStats*>(data);
  if (type == v8::kGCTypeMarkSweepCompact) {
    stats->mark_compact_count++;
    if (flags & v8::kGCCallbackFlagCollectAllExternalMemory) {
      stats->reducer_gc_count++;
    }
    if (flags & v8::kGCCallbackFlagForced) {
      stats->forced_gc_count++;
    }
  }
}

class ScopedMemoryReducerV8Flags final {
  STACK_ALLOCATED();

 public:
  explicit ScopedMemoryReducerV8Flags(const char* flags) {
    v8::V8::SetFlagsFromString(flags);
  }
  ~ScopedMemoryReducerV8Flags() {
    v8::V8::SetFlagsFromString(
        "--no-expose-gc --memory-reducer-cpp-heap-delta-mb=0 "
        "--memory-reducer-cpp-heap-fragmentation-slack-mb=6 "
        "--no-memory-reducer-skip-watchdog-on-high-alloc "
        "--no-cppheap-discard-free-memory-on-major-gc "
        "--decommit-pooled-pages --memory-reducer-gc-count=2");
  }
};

std::unique_ptr<gin::IsolateHolder> CreateIsolateWithCppHeap(
    scoped_refptr<base::SingleThreadTaskRunner> task_runner) {
  auto cpp_heap =
      v8::CppHeap::Create(gin::V8Platform::Get(), v8::CppHeapCreateParams({}));
  return std::make_unique<gin::IsolateHolder>(
      task_runner, gin::IsolateHolder::kSingleThread,
      gin::IsolateHolder::kAllowAtomicsWait,
      gin::IsolateHolder::IsolateType::kTest,
      gin::IsolateHolder::IsolateCreationMode::kNormal, nullptr, nullptr,
      task_runner, task_runner, std::move(cpp_heap));
}

void SettleMemoryReducerToDone(base::test::TaskEnvironment& task_environment,
                               v8::Isolate* isolate,
                               MemoryReducerGCStats& stats) {
  isolate->SetPriority(v8::Isolate::Priority::kBestEffort);
  isolate->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection,
      cppgc::EmbedderStackState::kNoHeapPointers);
  // Advance past Chromium's kV8DelayMemoryReducer start delay (30s + slack).
  task_environment.FastForwardBy(base::Seconds(45));
  const int settled_gcs = stats.reducer_gc_count;
  task_environment.FastForwardBy(base::Seconds(45));
  ASSERT_EQ(settled_gcs, stats.reducer_gc_count);
}

struct GrowthRunResult {
  int reducer_gcs = 0;
  size_t resident_after_bytes = 0;
};

GrowthRunResult RunCppHeapGrowthScenario(const char* flags) {
  ScopedMemoryReducerV8Flags scoped_flags(flags);
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  auto holder =
      CreateIsolateWithCppHeap(task_environment.GetMainThreadTaskRunner());
  v8::Isolate* isolate = holder->isolate();
  v8::CppHeap* cpp_heap = isolate->GetCppHeap();

  MemoryReducerGCStats stats;
  isolate->AddGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);

  GrowthRunResult result;
  {
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8::Context::New(isolate);
    v8::Context::Scope context_scope(context);

    SettleMemoryReducerToDone(task_environment, isolate, stats);

    // Allocate ~4.5 MB on Oilpan (36 x 128 KiB, below upstream's 10 MB V8
    // delta, above the custom 2 MB CppHeap delta), run a mutator mark-compact,
    // then release the temporary objects so MemoryReducer can reclaim them.
    std::vector<cppgc::Persistent<MemoryReducerCppPayload>> blocks;
    blocks.reserve(36);
    for (int i = 0; i < 36; ++i) {
      blocks.emplace_back(cppgc::MakeGarbageCollected<MemoryReducerCppPayload>(
          cpp_heap->GetAllocationHandle()));
    }

    const int before_gcs = stats.reducer_gc_count;
    isolate->RequestGarbageCollectionForTesting(
        v8::Isolate::kFullGarbageCollection,
        cppgc::EmbedderStackState::kNoHeapPointers);
    blocks.clear();

    task_environment.FastForwardBy(base::Seconds(30));
    result.reducer_gcs = stats.reducer_gc_count - before_gcs;
    result.resident_after_bytes =
        cpp_heap->CollectStatistics(cppgc::HeapStatistics::kBrief)
            .resident_size_bytes;
  }

  isolate->RemoveGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);
  return result;
}

struct ForegroundScrollResult {
  int gcs_during_scroll = 0;
  int gcs_after_background = 0;
};

ForegroundScrollResult RunForegroundMemorySaverScrollScenario(
    const char* flags) {
  ScopedMemoryReducerV8Flags scoped_flags(flags);
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  auto holder =
      CreateIsolateWithCppHeap(task_environment.GetMainThreadTaskRunner());
  v8::Isolate* isolate = holder->isolate();
  v8::CppHeap* cpp_heap = isolate->GetCppHeap();

  MemoryReducerGCStats stats;
  isolate->AddGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);

  ForegroundScrollResult result;
  {
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8::Context::New(isolate);
    v8::Context::Scope context_scope(context);

    SettleMemoryReducerToDone(task_environment, isolate, stats);

    // Enter active foreground browsing with MemorySaverMode enabled (matches
    // low-RAM TV builds running --optimize-for-size).
    isolate->SetPriority(v8::Isolate::Priority::kUserBlocking);
    isolate->SetMemorySaverMode(true);

    // Grow Oilpan past the 2 MB delta (36 x 128 KiB = ~4.5 MB) and trigger a
    // mutator mark-compact so MemoryReducer enters kWait and schedules its
    // timer task.
    std::vector<cppgc::Persistent<MemoryReducerCppPayload>> blocks;
    blocks.reserve(36);
    for (int i = 0; i < 36; ++i) {
      blocks.emplace_back(cppgc::MakeGarbageCollected<MemoryReducerCppPayload>(
          cpp_heap->GetAllocationHandle()));
    }
    isolate->RequestGarbageCollectionForTesting(
        v8::Isolate::kFullGarbageCollection,
        cppgc::EmbedderStackState::kNoHeapPointers);

    // Simulate continuous active scrolling for 135s of mock time (past both
    // the 8s long delay and the 100s watchdog delay) while allocating short-
    // lived JS arrays in V8 new space on each interval so allocation rate
    // stays firmly high without triggering a major GC.
    const int before_scroll = stats.reducer_gc_count;
    for (int step = 0; step < 15; ++step) {
      {
        v8::HandleScope step_scope(isolate);
        for (int i = 0; i < 512; ++i) {
          v8::Array::New(isolate, 96);
        }
      }
      task_environment.FastForwardBy(base::Seconds(9));
    }
    result.gcs_during_scroll = stats.reducer_gc_count - before_scroll;

    // Backgrounding the app (kBestEffort) must still allow MemoryReducer to
    // collect pending garbage.
    const int before_bg = stats.reducer_gc_count;
    isolate->SetPriority(v8::Isolate::Priority::kBestEffort);
    task_environment.FastForwardBy(base::Seconds(30));
    result.gcs_after_background = stats.reducer_gc_count - before_bg;
  }

  isolate->RemoveGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);
  return result;
}

}  // namespace

// Covers the TV browsing journey where Oilpan (DOM/Blink) memory grows across
// screens while V8 JS old-gen stays small: enabling CppHeap tracking wakes
// MemoryReducer at the custom 2 MB delta and reclaims Oilpan pages, whereas
// keeping the flag disabled (0) leaves MemoryReducer asleep.
TEST(CobaltMemoryReducerCppHeapTest,
     CppHeapGrowthWakesMemoryReducerOnlyWhenEnabled) {
  const GrowthRunResult disabled_result = RunCppHeapGrowthScenario(
      "--expose-gc --memory-reducer --incremental-marking "
      "--memory-reducer-gc-count=2 --memory-reducer-cpp-heap-delta-mb=0 "
      "--memory-reducer-cpp-heap-fragmentation-slack-mb=2");
  EXPECT_EQ(0, disabled_result.reducer_gcs);

  const GrowthRunResult enabled_result = RunCppHeapGrowthScenario(
      "--expose-gc --memory-reducer --incremental-marking "
      "--memory-reducer-gc-count=2 --memory-reducer-cpp-heap-delta-mb=2 "
      "--memory-reducer-cpp-heap-fragmentation-slack-mb=2");
  EXPECT_GE(enabled_result.reducer_gcs, 2);
  EXPECT_LT(enabled_result.resident_after_bytes, 1024u * 1024u);
}

// Covers browsing sessions where sparse DOM survivors pin many mostly-empty
// 128 KiB Oilpan normal pages: Heap::HasHighFragmentation() detects the Oilpan
// waste above the configured fragmentation slack and runs an additional
// MemoryReducer compaction cycle (3rd GC when gc-count=3), while raising the
// slack threshold stops after 2 GCs.
TEST(CobaltMemoryReducerCppHeapTest,
     CppHeapFragmentationExtendsMemoryReducerBeyondSecondGC) {
  auto run_fragmentation = [](const char* flags) {
    ScopedMemoryReducerV8Flags scoped_flags(flags);
    base::test::TaskEnvironment task_environment(
        base::test::TaskEnvironment::TimeSource::MOCK_TIME);
    auto holder =
        CreateIsolateWithCppHeap(task_environment.GetMainThreadTaskRunner());
    v8::Isolate* isolate = holder->isolate();
    v8::CppHeap* cpp_heap = isolate->GetCppHeap();

    MemoryReducerGCStats stats;
    isolate->AddGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);

    int reducer_gcs = 0;
    {
      v8::Isolate::Scope isolate_scope(isolate);
      v8::HandleScope handle_scope(isolate);
      v8::Local<v8::Context> context = v8::Context::New(isolate);
      v8::Context::Scope context_scope(context);

      SettleMemoryReducerToDone(task_environment, isolate, stats);

      // Allocate ~6 MB across 128 KiB Oilpan normal pages, keep 1 of every 8
      // objects pinned so ~0.75 MB stays live across ~6 MB resident (~5.25 MB
      // waste > live + 2 MB slack, < live + 100 MB slack).
      std::vector<cppgc::Persistent<MemoryReducerSmallCppPayload>> blocks;
      blocks.reserve(384);
      for (int i = 0; i < 384; ++i) {
        blocks.emplace_back(
            cppgc::MakeGarbageCollected<MemoryReducerSmallCppPayload>(
                cpp_heap->GetAllocationHandle()));
      }
      for (size_t i = 0; i < blocks.size(); ++i) {
        if (i % 8 != 0) {
          blocks[i].Clear();
        }
      }

      const int before_gcs = stats.reducer_gc_count;
      isolate->RequestGarbageCollectionForTesting(
          v8::Isolate::kFullGarbageCollection,
          cppgc::EmbedderStackState::kNoHeapPointers);
      task_environment.FastForwardBy(base::Seconds(30));
      reducer_gcs = stats.reducer_gc_count - before_gcs;
    }

    isolate->RemoveGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);
    return reducer_gcs;
  };

  EXPECT_EQ(
      2, run_fragmentation(
             "--expose-gc --memory-reducer --incremental-marking "
             "--memory-reducer-gc-count=3 --memory-reducer-cpp-heap-delta-mb=2 "
             "--memory-reducer-cpp-heap-fragmentation-slack-mb=100"));
  EXPECT_EQ(
      3, run_fragmentation(
             "--expose-gc --memory-reducer --incremental-marking "
             "--memory-reducer-gc-count=3 --memory-reducer-cpp-heap-delta-mb=2 "
             "--memory-reducer-cpp-heap-fragmentation-slack-mb=2"));
}

// Covers multi-screen browsing with repeated Oilpan allocation spikes followed
// by a steady-state screen holding pinned Oilpan memory: post-sweep
// OnSweepingCompleted() lowers the kDone floor so a smaller second spike still
// wakes MemoryReducer, while flat pinned pages do not cause GC thrashing.
TEST(CobaltMemoryReducerCppHeapTest,
     PostSweepFloorAllowsSubsequentWakeAndFlatPinnedPagesDoNotThrash) {
  ScopedMemoryReducerV8Flags scoped_flags(
      "--expose-gc --memory-reducer --incremental-marking "
      "--memory-reducer-gc-count=2 --memory-reducer-cpp-heap-delta-mb=2 "
      "--memory-reducer-cpp-heap-fragmentation-slack-mb=2");
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  auto holder =
      CreateIsolateWithCppHeap(task_environment.GetMainThreadTaskRunner());
  v8::Isolate* isolate = holder->isolate();
  v8::CppHeap* cpp_heap = isolate->GetCppHeap();

  MemoryReducerGCStats stats;
  isolate->AddGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);

  {
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8::Context::New(isolate);
    v8::Context::Scope context_scope(context);

    SettleMemoryReducerToDone(task_environment, isolate, stats);

    // Wave 1: 5 MB spike (40 x 128 KiB) -> MemoryReducer reclaims it and async
    // sweeping lowers the kDone floor back near baseline via
    // OnSweepingCompleted().
    {
      std::vector<cppgc::Persistent<MemoryReducerCppPayload>> wave1;
      wave1.reserve(40);
      for (int i = 0; i < 40; ++i) {
        wave1.emplace_back(cppgc::MakeGarbageCollected<MemoryReducerCppPayload>(
            cpp_heap->GetAllocationHandle()));
      }
      const int before_wave1 = stats.reducer_gc_count;
      isolate->RequestGarbageCollectionForTesting(
          v8::Isolate::kFullGarbageCollection,
          cppgc::EmbedderStackState::kNoHeapPointers);
      wave1.clear();
      task_environment.FastForwardBy(base::Seconds(30));
      EXPECT_GE(stats.reducer_gc_count - before_wave1, 2);
      EXPECT_LT(cpp_heap->CollectStatistics(cppgc::HeapStatistics::kBrief)
                    .resident_size_bytes,
                1024u * 1024u);
    }

    // Wave 2: 3.5 MB spike (28 x 128 KiB — below old 5 MB + 2 MB floor, above
    // lowered floor + 2 MB) must wake MemoryReducer again because
    // OnSweepingCompleted() lowered the floor.
    {
      std::vector<cppgc::Persistent<MemoryReducerCppPayload>> wave2;
      wave2.reserve(28);
      for (int i = 0; i < 28; ++i) {
        wave2.emplace_back(cppgc::MakeGarbageCollected<MemoryReducerCppPayload>(
            cpp_heap->GetAllocationHandle()));
      }
      const int before_wave2 = stats.reducer_gc_count;
      isolate->RequestGarbageCollectionForTesting(
          v8::Isolate::kFullGarbageCollection,
          cppgc::EmbedderStackState::kNoHeapPointers);
      wave2.clear();
      task_environment.FastForwardBy(base::Seconds(30));
      EXPECT_GE(stats.reducer_gc_count - before_wave2, 2);
    }

    // Flat un-reclaimable pinned pages (32 x 128 KiB = 4 MB): once
    // MemoryReducer finishes its bounded cycle for the initial growth, repeated
    // idle periods and another flat GC must trigger zero further MemoryReducer
    // GCs (no thrashing).
    std::vector<cppgc::Persistent<MemoryReducerCppPayload>> pinned;
    pinned.reserve(32);
    for (int i = 0; i < 32; ++i) {
      pinned.emplace_back(cppgc::MakeGarbageCollected<MemoryReducerCppPayload>(
          cpp_heap->GetAllocationHandle()));
    }
    isolate->RequestGarbageCollectionForTesting(
        v8::Isolate::kFullGarbageCollection,
        cppgc::EmbedderStackState::kNoHeapPointers);
    task_environment.FastForwardBy(base::Seconds(30));

    const int settled_pinned_gcs = stats.reducer_gc_count;
    isolate->RequestGarbageCollectionForTesting(
        v8::Isolate::kFullGarbageCollection,
        cppgc::EmbedderStackState::kNoHeapPointers);
    task_environment.FastForwardBy(base::Seconds(120));
    EXPECT_EQ(settled_pinned_gcs, stats.reducer_gc_count);
  }

  isolate->RemoveGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);
}

// Covers continuous foreground shelf scrolling on TV devices running
// MemorySaverMode (--optimize-for-size): enabling
// --memory-reducer-skip-watchdog-on-high-alloc prevents foreground
// MemorySaverMode and WatchdogGC from interrupting active allocations, while
// disabling it triggers an immediate interruption and backgrounding still runs
// MemoryReducer normally.
TEST(CobaltMemoryReducerCppHeapTest,
     SkipWatchdogOnHighAllocProtectsForegroundMemorySaverScrolling) {
  const ForegroundScrollResult unguarded =
      RunForegroundMemorySaverScrollScenario(
          "--expose-gc --memory-reducer --incremental-marking "
          "--memory-reducer-gc-count=2 --memory-reducer-cpp-heap-delta-mb=2 "
          "--no-memory-reducer-skip-watchdog-on-high-alloc");
  EXPECT_GE(unguarded.gcs_during_scroll, 1);

  const ForegroundScrollResult guarded = RunForegroundMemorySaverScrollScenario(
      "--expose-gc --memory-reducer --incremental-marking "
      "--memory-reducer-gc-count=2 --memory-reducer-cpp-heap-delta-mb=2 "
      "--memory-reducer-skip-watchdog-on-high-alloc");
  EXPECT_EQ(0, guarded.gcs_during_scroll);
  EXPECT_GE(guarded.gcs_after_background, 2);
}

// Covers sustained foreground browsing with --no-decommit-pooled-pages where
// MemoryReducer stays deferred and allocation-triggered normal major GCs run
// instead: verifies the CobaltV8MemoryReducerTrackCppHeap_discard_cpp_heap_on_major_gc
// feature parameter defaults to true, that normal non-forced major GCs complete cleanly with
// --cppheap-discard-free-memory-on-major-gc enabled and disabled without
// compacting a fragmented compactable space (> 512 KiB free list), and that a
// subsequent memory-reducing GC does compact the same space.
TEST(CobaltMemoryReducerCppHeapTest,
     DiscardCppHeapOnMajorGcParamAndNormalMajorGcLifecycle) {
  EXPECT_TRUE(
      base::features::kCobaltV8MemoryReducerDiscardCppHeapOnMajorGc.Get());
  EXPECT_STREQ(
      "CobaltV8MemoryReducerTrackCppHeap_discard_cpp_heap_on_major_gc",
      base::features::kCobaltV8MemoryReducerDiscardCppHeapOnMajorGc.name);

  auto run_normal_major_gc_scenario = [](const char* flags) {
    ScopedMemoryReducerV8Flags scoped_flags(flags);
    base::test::TaskEnvironment task_environment(
        base::test::TaskEnvironment::TimeSource::MOCK_TIME);
    std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> custom_spaces;
    custom_spaces.emplace_back(
        std::make_unique<cppgc::CobaltCompactableTestSpace>());
    auto cpp_heap_owned =
        v8::CppHeap::Create(gin::V8Platform::Get(),
                            v8::CppHeapCreateParams(std::move(custom_spaces)));
    auto holder = std::make_unique<gin::IsolateHolder>(
        task_environment.GetMainThreadTaskRunner(),
        gin::IsolateHolder::kSingleThread,
        gin::IsolateHolder::kAllowAtomicsWait,
        gin::IsolateHolder::IsolateType::kTest,
        gin::IsolateHolder::IsolateCreationMode::kNormal, nullptr, nullptr,
        task_environment.GetMainThreadTaskRunner(),
        task_environment.GetMainThreadTaskRunner(), std::move(cpp_heap_owned));
    v8::Isolate* isolate = holder->isolate();
    v8::CppHeap* cpp_heap = isolate->GetCppHeap();

    MemoryReducerGCStats stats;
    isolate->AddGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);

    int normal_major_gcs = 0;
    {
      v8::Isolate::Scope isolate_scope(isolate);
      v8::HandleScope handle_scope(isolate);
      v8::Local<v8::Context> context = v8::Context::New(isolate);
      v8::Context::Scope context_scope(context);

      isolate->SetPriority(v8::Isolate::Priority::kUserBlocking);
      isolate->SetMemorySaverMode(true);

      // Allocate ~1 MiB in a compactable custom space and retain 1 of every 8
      // objects (~896 KiB dead > 512 KiB compaction threshold).
      cppgc::Persistent<CobaltCompactableHolder> compactable_holder =
          cppgc::MakeGarbageCollected<CobaltCompactableHolder>(
              cpp_heap->GetAllocationHandle(), cpp_heap->GetAllocationHandle());
      for (size_t i = 0; i < CobaltCompactableHolder::kCount; ++i) {
        if (i % 8 != 0) {
          compactable_holder->items[i] = nullptr;
        } else {
          compactable_holder->items[i]->payload[0] =
              static_cast<uint8_t>((i / 8) + 1);
        }
      }

      auto trigger_normal_major_gc = [&]() {
        const int before_mc = stats.mark_compact_count;
        const int before_forced = stats.forced_gc_count;
        const int before_reducer = stats.reducer_gc_count;
        for (int round = 0;
             round < 200 && stats.mark_compact_count == before_mc; ++round) {
          for (int i = 0; i < 64; ++i) {
            cppgc::MakeGarbageCollected<MemoryReducerSmallCppPayload>(
                cpp_heap->GetAllocationHandle());
          }
          v8::HandleScope step_scope(isolate);
          for (int i = 0; i < 32; ++i) {
            v8::Array::New(isolate, 256);
          }
        }
        // CollectStatistics(kDetailed) completes any in-flight incremental or
        // concurrent Oilpan sweep so free lists and pooled pages reflect the
        // finished GC.
        (void)cpp_heap->CollectStatistics(cppgc::HeapStatistics::kDetailed);
        EXPECT_EQ(before_forced, stats.forced_gc_count);
        EXPECT_EQ(before_reducer, stats.reducer_gc_count);
        return stats.mark_compact_count - before_mc;
      };

      // First normal major GC sweeps the dead compactable objects onto the
      // compactable space's free list (> 512 KiB).
      ASSERT_GE(trigger_normal_major_gc(), 1);

      std::vector<const void*> ptrs_before;
      for (size_t i = 0; i < CobaltCompactableHolder::kCount; i += 8) {
        ptrs_before.push_back(compactable_holder->items[i].Get());
      }

      // Second normal major GC sees > 512 KiB on the compactable free list and
      // must NOT compact (pointers stay unchanged).
      normal_major_gcs = trigger_normal_major_gc();
      ASSERT_GE(normal_major_gcs, 1);
      for (size_t k = 0; k < ptrs_before.size(); ++k) {
        const auto* item = compactable_holder->items[k * 8].Get();
        EXPECT_EQ(ptrs_before[k], item);
        EXPECT_EQ(static_cast<uint8_t>(k + 1), item->payload[0]);
      }

      // Positive control: a forced/memory-reducing GC on the same fragmented
      // compactable space must relocate at least one surviving object, proving
      // the zero-compaction assertion above is falsifiable.
      isolate->RequestGarbageCollectionForTesting(
          v8::Isolate::kFullGarbageCollection,
          cppgc::EmbedderStackState::kNoHeapPointers);
      size_t moved_count = 0;
      for (size_t k = 0; k < ptrs_before.size(); ++k) {
        const auto* item = compactable_holder->items[k * 8].Get();
        if (item != ptrs_before[k]) {
          ++moved_count;
        }
        EXPECT_EQ(static_cast<uint8_t>(k + 1), item->payload[0]);
      }
      EXPECT_GT(moved_count, 0u);
    }

    isolate->RemoveGCEpilogueCallback(&OnMemoryReducerGCEpilogue, &stats);
    EXPECT_GE(normal_major_gcs, 1);
  };

  run_normal_major_gc_scenario(
      "--expose-gc --memory-reducer --incremental-marking "
      "--no-decommit-pooled-pages --memory-reducer-cpp-heap-delta-mb=2 "
      "--memory-reducer-skip-watchdog-on-high-alloc "
      "--no-cppheap-discard-free-memory-on-major-gc");
  run_normal_major_gc_scenario(
      "--expose-gc --memory-reducer --incremental-marking "
      "--no-decommit-pooled-pages --memory-reducer-cpp-heap-delta-mb=2 "
      "--memory-reducer-skip-watchdog-on-high-alloc "
      "--cppheap-discard-free-memory-on-major-gc");
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace blink
