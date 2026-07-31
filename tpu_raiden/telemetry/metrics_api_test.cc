// Copyright 2026 Google LLC.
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

// Copyright 2026 Google LLC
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

#include "tpu_raiden/telemetry/metrics_api.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>  // NOLINT(build/c++11)
#include <type_traits>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include "absl/strings/string_view.h"

namespace tpu_raiden::telemetry {
namespace {

static_assert(!std::is_copy_constructible_v<MetricsBackend>,
              "MetricsBackend must not be copy constructible");
static_assert(!std::is_copy_assignable_v<MetricsBackend>,
              "MetricsBackend must not be copy assignable");
static_assert(!std::is_move_constructible_v<MetricsBackend>,
              "MetricsBackend must not be move constructible");
static_assert(!std::is_move_assignable_v<MetricsBackend>,
              "MetricsBackend must not be move assignable");

using testing::_;
using testing::Eq;
using testing::Return;

class MockMetricsBackend : public MetricsBackend {
 public:
  MOCK_METHOD(void, IncrementCounter,
              (absl::string_view name, uint64_t val, LabelSpan labels),
              (override, const));
  MOCK_METHOD(void, SetGauge,
              (absl::string_view name, int64_t val, LabelSpan labels),
              (override, const));
  MOCK_METHOD(void, ObserveHistogram,
              (absl::string_view name, double val, LabelSpan labels),
              (override, const));
  MOCK_METHOD(std::string, GetTextSnapshot, (), (override, const));
};

class MetricsApiTest : public testing::Test {
 protected:
  RaidenMetricStore store_;
};

TEST_F(MetricsApiTest, GlobalMetricStoreSingleton) {
  RaidenMetricStore& global1 = RaidenMetricStore::GetGlobalMetricStore();
  RaidenMetricStore& global2 = RaidenMetricStore::GetGlobalMetricStore();
  EXPECT_EQ(&global1, &global2);
}

TEST_F(MetricsApiTest, FastPathExitWhenNoBackends) {
  EXPECT_FALSE(store_.HasBackends());

  store_.IncrementCounter(metric_names::kSentBytesTotal, 1024);
  store_.SetGauge(metric_names::kActiveTransfers, 5);
  store_.ObserveHistogram(metric_names::kTransferDurationSeconds, 0.0125);
  store_.ObserveHistogram(metric_names::kStageLatencySeconds, 0.025);
  store_.SetGauge(metric_names::kBufferOccupancyBytes, 4096);
  store_.IncrementCounter(metric_names::kTransferFailuresTotal, 1);
}

TEST_F(MetricsApiTest, DispatchesToRegisteredBackend) {
  auto mock_backend = std::make_unique<MockMetricsBackend>();
  MockMetricsBackend* raw_mock = mock_backend.get();

  EXPECT_CALL(*raw_mock,
              IncrementCounter(Eq(metric_names::kSentBytesTotal), 2048, _))
      .Times(1);
  EXPECT_CALL(*raw_mock,
              SetGauge(Eq(metric_names::kActiveTransfers), 3, _))
      .Times(1);
  EXPECT_CALL(*raw_mock,
              ObserveHistogram(
                  Eq(metric_names::kTransferDurationSeconds), 0.005, _))
      .Times(1);
  EXPECT_CALL(*raw_mock,
              ObserveHistogram(
                  Eq(metric_names::kStageLatencySeconds), 0.015, _))
      .Times(1);
  EXPECT_CALL(*raw_mock,
              SetGauge(Eq(metric_names::kBufferOccupancyBytes), 8192, _))
      .Times(1);
  EXPECT_CALL(*raw_mock,
              IncrementCounter(
                  Eq(metric_names::kTransferFailuresTotal), 2, _))
      .Times(1);
  EXPECT_CALL(*raw_mock, GetTextSnapshot()).WillOnce(Return("# HELP mock\n"));

  store_.AddBackend(std::move(mock_backend));
  EXPECT_TRUE(store_.HasBackends());

  store_.IncrementCounter(metric_names::kSentBytesTotal, 2048);
  store_.SetGauge(metric_names::kActiveTransfers, 3);
  store_.ObserveHistogram(metric_names::kTransferDurationSeconds, 0.005);
  store_.ObserveHistogram(metric_names::kStageLatencySeconds, 0.015);
  store_.SetGauge(metric_names::kBufferOccupancyBytes, 8192);
  store_.IncrementCounter(metric_names::kTransferFailuresTotal, 2);
  EXPECT_EQ(store_.GetTextSnapshot(), "# HELP mock\n");
}

TEST_F(MetricsApiTest, ClearBackendsResetsFastPath) {
  auto mock_backend = std::make_unique<MockMetricsBackend>();
  MockMetricsBackend* raw_mock = mock_backend.get();

  EXPECT_CALL(*raw_mock, IncrementCounter(_, _, _)).Times(0);

  store_.AddBackend(std::move(mock_backend));
  EXPECT_TRUE(store_.HasBackends());

  store_.ClearBackends();
  EXPECT_FALSE(store_.HasBackends());

  store_.IncrementCounter(metric_names::kReceivedBytesTotal, 1);
}

class ThreadSafeTestBackend : public MetricsBackend {
 public:
  void IncrementCounter(absl::string_view name, uint64_t val,
                        LabelSpan labels) const override {
    counter_calls.fetch_add(1, std::memory_order_relaxed);
  }
  void SetGauge(absl::string_view name, int64_t val,
                LabelSpan labels) const override {
    gauge_calls.fetch_add(1, std::memory_order_relaxed);
  }
  void ObserveHistogram(absl::string_view name, double val,
                        LabelSpan labels) const override {
    histogram_calls.fetch_add(1, std::memory_order_relaxed);
  }
  std::string GetTextSnapshot() const override {
    snapshot_calls.fetch_add(1, std::memory_order_relaxed);
    return "snapshot\n";
  }

  mutable std::atomic<int> counter_calls{0};
  mutable std::atomic<int> gauge_calls{0};
  mutable std::atomic<int> histogram_calls{0};
  mutable std::atomic<int> snapshot_calls{0};
};

TEST_F(MetricsApiTest, ConcurrentTelemetryEmissions) {
  auto backend = std::make_unique<ThreadSafeTestBackend>();
  ThreadSafeTestBackend* raw_backend = backend.get();
  store_.AddBackend(std::move(backend));

  constexpr int kNumThreads = 8;
  constexpr int kIterations = 100;
  std::vector<std::thread> threads;
  threads.reserve(kNumThreads);

  for (int i = 0; i < kNumThreads; ++i) {
    threads.emplace_back([this] {
      for (int j = 0; j < kIterations; ++j) {
        store_.IncrementCounter("counter", 1);
        store_.SetGauge("gauge", 42);
        store_.ObserveHistogram("histogram", 3.14);
        (void)store_.GetTextSnapshot();
      }
    });
  }

  for (auto& t : threads) {
    t.join();
  }

  EXPECT_EQ(raw_backend->counter_calls.load(), kNumThreads * kIterations);
  EXPECT_EQ(raw_backend->gauge_calls.load(), kNumThreads * kIterations);
  EXPECT_EQ(raw_backend->histogram_calls.load(), kNumThreads * kIterations);
  EXPECT_EQ(raw_backend->snapshot_calls.load(), kNumThreads * kIterations);
}

TEST_F(MetricsApiTest, ConstMetricsBackendReference) {
  ThreadSafeTestBackend backend;
  const MetricsBackend& const_ref = backend;

  const_ref.IncrementCounter("counter", 5, {});
  const_ref.SetGauge("gauge", 10, {});
  const_ref.ObserveHistogram("histogram", 1.23, {});
  EXPECT_EQ(const_ref.GetTextSnapshot(), "snapshot\n");

  EXPECT_EQ(backend.counter_calls.load(), 1);
  EXPECT_EQ(backend.gauge_calls.load(), 1);
  EXPECT_EQ(backend.histogram_calls.load(), 1);
  EXPECT_EQ(backend.snapshot_calls.load(), 1);
}

}  // namespace
}  // namespace tpu_raiden::telemetry
