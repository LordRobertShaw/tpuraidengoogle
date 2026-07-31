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

#include "tpu_raiden/telemetry/prometheus_exporter.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "prometheus/counter.h"
#include "prometheus/family.h"
#include "prometheus/gauge.h"
#include "prometheus/histogram.h"
#include "prometheus/registry.h"
#include "prometheus/text_serializer.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "tpu_raiden/telemetry/metrics_api.h"

namespace tpu_raiden::telemetry {

namespace {

std::map<std::string, std::string> ConvertLabels(LabelSpan labels) {
  if (labels.empty()) {
    return {};
  }
  std::map<std::string, std::string> result;
  for (const auto& [key, value] : labels) {
    result.emplace(key, value);
  }
  return result;
}

}  // namespace

PrometheusMetricInfo GetPrometheusMetricInfo(absl::string_view name) {
  static const absl::NoDestructor<
      absl::flat_hash_map<absl::string_view, PrometheusMetricInfo>>
      kMetricMap({
          {metric_names::kSentBytesTotal,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_sent_bytes_total",
               .help_text =
                   "Total count of bytes sent over TPU Raiden interfaces."}},
          {metric_names::kReceivedBytesTotal,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_received_bytes_total",
               .help_text = "Total count of bytes received over TPU Raiden "
                            "interfaces."}},
          {metric_names::kTransferDurationSeconds,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_transfer_duration_seconds",
               .help_text =
                   "Histogram of TPU Raiden transfer durations in seconds."}},
          {metric_names::kStageLatencySeconds,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_stage_latency_seconds",
               .help_text = "Histogram of TPU Raiden pipeline stage latencies "
                            "in seconds."}},
          {metric_names::kActiveTransfers,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_active_transfers",
               .help_text =
                   "Number of currently active TPU Raiden data transfers."}},
          {metric_names::kBufferOccupancyBytes,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_buffer_occupancy_bytes",
               .help_text = "Gauge of TPU Raiden buffer occupancy in bytes."}},
          {metric_names::kTransferFailuresTotal,
           PrometheusMetricInfo{
               .prometheus_name = "tpu_raiden_transfer_failures_total",
               .help_text =
                   "Total count of failed TPU Raiden data transfers."}},
      });

  auto it = kMetricMap->find(name);
  if (it != kMetricMap->end()) {
    return it->second;
  }
  return PrometheusMetricInfo{.prometheus_name = name, .help_text = name};
}

PrometheusExporter::PrometheusExporter(
    prometheus::Histogram::BucketBoundaries custom_buckets)
    : registry_(std::make_shared<prometheus::Registry>()),
      default_buckets_(std::move(custom_buckets)) {}

void PrometheusExporter::IncrementCounter(absl::string_view name, uint64_t val,
                                          LabelSpan labels) const {
  PrometheusMetricInfo info = GetPrometheusMetricInfo(name);
  prometheus::Family<prometheus::Counter>* family = nullptr;
  {
    absl::ReaderMutexLock lock(mutex_);
    auto it = counter_families_.find(info.prometheus_name);
    if (it != counter_families_.end()) {
      family = it->second;
    }
  }
  if (family == nullptr) {
    absl::MutexLock lock(mutex_);
    auto it = counter_families_.find(info.prometheus_name);
    if (it != counter_families_.end()) {
      family = it->second;
    } else {
      family = &prometheus::BuildCounter()
                    .Name(std::string(info.prometheus_name))
                    .Help(std::string(info.help_text))
                    .Register(*registry_);
      counter_families_.emplace(std::string(info.prometheus_name), family);
    }
  }
  prometheus::Counter& counter = family->Add(ConvertLabels(labels));
  counter.Increment(static_cast<double>(val));
}

void PrometheusExporter::SetGauge(absl::string_view name, int64_t val,
                                  LabelSpan labels) const {
  PrometheusMetricInfo info = GetPrometheusMetricInfo(name);
  prometheus::Family<prometheus::Gauge>* family = nullptr;
  {
    absl::ReaderMutexLock lock(mutex_);
    auto it = gauge_families_.find(info.prometheus_name);
    if (it != gauge_families_.end()) {
      family = it->second;
    }
  }
  if (family == nullptr) {
    absl::MutexLock lock(mutex_);
    auto it = gauge_families_.find(info.prometheus_name);
    if (it != gauge_families_.end()) {
      family = it->second;
    } else {
      family = &prometheus::BuildGauge()
                    .Name(std::string(info.prometheus_name))
                    .Help(std::string(info.help_text))
                    .Register(*registry_);
      gauge_families_.emplace(std::string(info.prometheus_name), family);
    }
  }
  prometheus::Gauge& gauge = family->Add(ConvertLabels(labels));
  gauge.Set(static_cast<double>(val));
}

void PrometheusExporter::ObserveHistogram(absl::string_view name, double val,
                                          LabelSpan labels) const {
  PrometheusMetricInfo info = GetPrometheusMetricInfo(name);
  prometheus::Family<prometheus::Histogram>* family = nullptr;
  {
    absl::ReaderMutexLock lock(mutex_);
    auto it = histogram_families_.find(info.prometheus_name);
    if (it != histogram_families_.end()) {
      family = it->second;
    }
  }
  if (family == nullptr) {
    absl::MutexLock lock(mutex_);
    auto it = histogram_families_.find(info.prometheus_name);
    if (it != histogram_families_.end()) {
      family = it->second;
    } else {
      family = &prometheus::BuildHistogram()
                    .Name(std::string(info.prometheus_name))
                    .Help(std::string(info.help_text))
                    .Register(*registry_);
      histogram_families_.emplace(std::string(info.prometheus_name), family);
    }
  }
  prometheus::Histogram& histogram =
      family->Add(ConvertLabels(labels), default_buckets_);
  histogram.Observe(val);
}

void PrometheusExporter::Reset() {
  absl::MutexLock lock(mutex_);
  registry_ = std::make_shared<prometheus::Registry>();
  counter_families_.clear();
  gauge_families_.clear();
  histogram_families_.clear();
}

std::string PrometheusExporter::GetTextSnapshot() const {
  std::shared_ptr<prometheus::Registry> reg;
  {
    absl::ReaderMutexLock lock(mutex_);
    reg = registry_;
  }
  prometheus::TextSerializer serializer;
  return serializer.Serialize(reg->Collect());
}

PrometheusExporter& GetGlobalPrometheusExporter() {
  static absl::NoDestructor<PrometheusExporter> global_exporter;
  return *global_exporter;
}

}  // namespace tpu_raiden::telemetry
