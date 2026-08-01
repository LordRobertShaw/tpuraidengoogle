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

#ifndef THIRD_PARTY_TPU_RAIDEN_TRANSPORT_LIB_CHUNK_SERIALIZER_H_
#define THIRD_PARTY_TPU_RAIDEN_TRANSPORT_LIB_CHUNK_SERIALIZER_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "tpu_raiden/transport/lib/chunk.fbs.h"
#include "tpu_raiden/transport/lib/chunk.h"

namespace tpu_raiden::transport::lib {

// This utility class implements serialization/deserialization of ChunkHeader
// and ChunkMetadata.
// This class is thread safe since it has no mutable data members.
class ChunkSerializer final {
 public:
  static constexpr size_t kHeaderSize = 64;
  static constexpr size_t kMetadataSize = 32;

  static_assert(sizeof(flatbuf::ChunkHeader) == kHeaderSize);
  static_assert(sizeof(flatbuf::ChunkMetadata) == kMetadataSize);

  // Serializes the chunk header to a binary string.
  static std::string SerializeHeader(const ChunkHeader& header);

  // Parses the chunk header from its serialized binary string.
  static absl::StatusOr<ChunkHeader> DeserializeHeader(absl::string_view s);

  // Serializes the chunk metadata to a binary string.
  static std::string SerializeMetadata(const ChunkMetadata& meta);

  // Parses the chunk metadata from its serialized binary string.
  static absl::StatusOr<ChunkMetadata> DeserializeMetadata(absl::string_view s,
                                                           uint16_t ver);

 private:
  static std::string serializeHeaderV1(const ChunkHeader& header);
  static void deserializeHeaderV1(const flatbuf::ChunkHeader& h,
                                  ChunkHeader& header);

  static std::string serializeMetadataV1(const ChunkMetadata& meta);
  static void deserializeMetadataV1(const flatbuf::ChunkMetadata& m,
                                    ChunkMetadata& meta);

 private:
  static constexpr uint16_t kMagicRaiden =
      static_cast<uint16_t>(flatbuf::Constant::MAGIC);
  static_assert(kMagicRaiden == 0x7264);
};

}  // namespace tpu_raiden::transport::lib

#endif  // THIRD_PARTY_TPU_RAIDEN_TRANSPORT_LIB_CHUNK_SERIALIZER_H_
