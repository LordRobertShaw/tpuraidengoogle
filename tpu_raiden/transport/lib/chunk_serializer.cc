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

#include "tpu_raiden/transport/lib/chunk_serializer.h"

#include <cstdint>
#include <cstring>
#include <string>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "tpu_raiden/transport/lib/chunk.fbs.h"
#include "tpu_raiden/transport/lib/chunk.h"

namespace tpu_raiden::transport::lib {

std::string ChunkSerializer::SerializeHeader(const ChunkHeader& header) {
  const std::string s = serializeHeaderV1(header);
  DCHECK_EQ(s.size(), kHeaderSize);
  return s;
}

absl::StatusOr<ChunkHeader> ChunkSerializer::DeserializeHeader(
    absl::string_view s) {
  flatbuf::ChunkHeader h;
  DCHECK_EQ(sizeof(h), kHeaderSize);
  if (s.size() != kHeaderSize) {
    return absl::InvalidArgumentError("Invalid chunk header size");
  }

  std::memcpy(&h, s.data(), sizeof(h));

  if (h.magic() != kMagicRaiden) {
    return absl::InvalidArgumentError(
        absl::StrCat("Chunk header magic mismatch: expected ", kMagicRaiden,
                     ", got ", h.magic()));
  }

  const uint16_t ver = h.ver();
  switch (ver) {
    case 1: {
      ChunkHeader header = {};
      deserializeHeaderV1(h, header);
      return header;
    }
    default:
      return absl::FailedPreconditionError(
          absl::StrCat("Unsupported chunk header flatbuf version: ", ver));
  }
}

std::string ChunkSerializer::SerializeMetadata(const ChunkMetadata& meta) {
  const std::string s = serializeMetadataV1(meta);
  DCHECK_EQ(s.size(), kMetadataSize);
  return s;
}

absl::StatusOr<ChunkMetadata> ChunkSerializer::DeserializeMetadata(
    absl::string_view s, uint16_t ver) {
  flatbuf::ChunkMetadata m;
  DCHECK_EQ(sizeof(m), kMetadataSize);
  if (s.size() != kMetadataSize) {
    return absl::InvalidArgumentError("Invalid chunk metadata size");
  }

  std::memcpy(&m, s.data(), sizeof(m));
  ChunkMetadata metadata = {};
  switch (ver) {
    case 1:
      deserializeMetadataV1(m, metadata);
      break;
    default:
      return absl::FailedPreconditionError(
          absl::StrCat("Unsupported chunk metadata flatbuf version: ", ver));
  }
  return metadata;
}

std::string ChunkSerializer::serializeHeaderV1(const ChunkHeader& header) {
  constexpr uint16_t kVer = 1;
  const flatbuf::ChunkHeader h(
      kMagicRaiden, kVer, header.op, header.flags, header.buffer_id,
      header.reserved, /*padding=*/0, header.remote_id, header.local_id,
      header.count_or_size, header.uuid, /*padding0=*/0, /*padding1=*/0,
      /*padding2=*/0, /*padding3=*/0);
  return std::string(reinterpret_cast<const char*>(&h), sizeof(h));
}

void ChunkSerializer::deserializeHeaderV1(const flatbuf::ChunkHeader& h,
                                          ChunkHeader& header) {
  DCHECK_EQ(h.ver(), 1);
  header.op = h.op();
  header.flags = h.flags();
  header.buffer_id = h.buffer_id();
  header.reserved = h.reserved();
  header.remote_id = h.remote_id();
  header.local_id = h.local_id();
  header.count_or_size = h.count_or_size();
  header.uuid = h.uuid();
}

std::string ChunkSerializer::serializeMetadataV1(const ChunkMetadata& meta) {
  const flatbuf::ChunkMetadata m(meta.layer_idx, meta.dst_shard_idx,
                                 meta.dst_offset_bytes, meta.size_bytes,
                                 /*padding0=*/0, /*padding1=*/0);
  return std::string(reinterpret_cast<const char*>(&m), sizeof(m));
}

void ChunkSerializer::deserializeMetadataV1(const flatbuf::ChunkMetadata& m,
                                            ChunkMetadata& meta) {
  meta.layer_idx = m.layer_idx();
  meta.dst_shard_idx = m.dst_shard_idx();
  meta.dst_offset_bytes = m.dst_offset_bytes();
  meta.size_bytes = m.size_bytes();
}

}  // namespace tpu_raiden::transport::lib
