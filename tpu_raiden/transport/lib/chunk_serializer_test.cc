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
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/string_view.h"
#include "tpu_raiden/transport/lib/chunk.h"

namespace tpu_raiden::transport::lib {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

ChunkHeader MakeSampleHeader() {
  return ChunkHeader{
      .op = 0xAB,
      .flags = 0xCD,
      .buffer_id = 0x1234,
      .reserved = 0x5678,
      .remote_id = 0x12345678,
      .local_id = 0x9ABCDEF0,
      .count_or_size = 0x11223344,
      .uuid = 0x0123456789ABCDEFULL,
  };
}

ChunkMetadata MakeSampleMetadata() {
  return ChunkMetadata{
      .layer_idx = 0x12345678,
      .dst_shard_idx = 0x9ABCDEF0,
      .dst_offset_bytes = 0x11223344,
      .size_bytes = 0x55667788,
  };
}

TEST(ChunkHeaderSerializerTest, SerializeAndDeserialize) {
  const ChunkHeader original = MakeSampleHeader();
  const std::string bytes = ChunkSerializer::SerializeHeader(original);

  EXPECT_THAT(ChunkSerializer::DeserializeHeader(bytes),
              IsOkAndHolds(original));
}

TEST(ChunkHeaderSerializerTest, SerializeToLittleEndian) {
  const std::string wire = ChunkSerializer::SerializeHeader(MakeSampleHeader());
  ASSERT_EQ(wire.size(), ChunkSerializer::kHeaderSize);

  alignas(8) const uint8_t expected_wire[64] = {
      0x64, 0x72, 0x01, 0x00, 0xAB, 0xCD, 0x34, 0x12, 0x78, 0x56, 0x00,
      0x00, 0x78, 0x56, 0x34, 0x12, 0xF0, 0xDE, 0xBC, 0x9A, 0x44, 0x33,
      0x22, 0x11, 0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01,
  };

  EXPECT_EQ(wire,
            absl::string_view(reinterpret_cast<const char*>(expected_wire),
                              sizeof(expected_wire)));
}

TEST(ChunkHeaderSerializerTest, DeserializeLittleEndian) {
  alignas(8) const uint8_t raw_wire[64] = {
      0x64, 0x72, 0x01, 0x00, 0xAB, 0xCD, 0x34, 0x12, 0x78, 0x56, 0x00,
      0x00, 0x78, 0x56, 0x34, 0x12, 0xF0, 0xDE, 0xBC, 0x9A, 0x44, 0x33,
      0x22, 0x11, 0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01,
  };

  const std::string wire(reinterpret_cast<const char*>(raw_wire),
                         sizeof(raw_wire));

  EXPECT_THAT(ChunkSerializer::DeserializeHeader(wire),
              IsOkAndHolds(MakeSampleHeader()));
}

TEST(ChunkHeaderSerializerTest, DeserializeRejectsInvalidMagic) {
  std::string bytes = ChunkSerializer::SerializeHeader(MakeSampleHeader());
  bytes[0] ^= 0xFF;  // Corrupt the magic field.

  EXPECT_THAT(ChunkSerializer::DeserializeHeader(bytes),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ChunkHeaderSerializerTest, DeserializeRejectsInvalidVersion) {
  std::string bytes = ChunkSerializer::SerializeHeader(MakeSampleHeader());
  // The `ver` field is a little-endian uint16.
  bytes[2] = 0x02;
  bytes[3] = 0x00;

  EXPECT_THAT(ChunkSerializer::DeserializeHeader(bytes),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(ChunkMetadataSerializerTest, SerializeAndDeserialize) {
  const ChunkMetadata original = MakeSampleMetadata();
  const std::string bytes = ChunkSerializer::SerializeMetadata(original);

  EXPECT_THAT(ChunkSerializer::DeserializeMetadata(bytes, /*ver=*/1),
              IsOkAndHolds(original));
}

TEST(ChunkMetadataSerializerTest, SerializeToLittleEndian) {
  const std::string wire =
      ChunkSerializer::SerializeMetadata(MakeSampleMetadata());
  ASSERT_EQ(wire.size(), ChunkSerializer::kMetadataSize);

  alignas(8) const uint8_t expected_wire[32] = {
      0x78, 0x56, 0x34, 0x12, 0xF0, 0xDE, 0xBC, 0x9A,
      0x44, 0x33, 0x22, 0x11, 0x88, 0x77, 0x66, 0x55,
  };

  EXPECT_EQ(wire,
            absl::string_view(reinterpret_cast<const char*>(expected_wire),
                              sizeof(expected_wire)));
}

TEST(ChunkMetadataSerializerTest, DeserializeLittleEndian) {
  alignas(8) const uint8_t raw_wire[32] = {
      0x78, 0x56, 0x34, 0x12, 0xF0, 0xDE, 0xBC, 0x9A,
      0x44, 0x33, 0x22, 0x11, 0x88, 0x77, 0x66, 0x55,
  };

  const std::string wire(reinterpret_cast<const char*>(raw_wire),
                         sizeof(raw_wire));

  EXPECT_THAT(ChunkSerializer::DeserializeMetadata(wire, /*ver=*/1),
              IsOkAndHolds(MakeSampleMetadata()));
}

}  // namespace
}  // namespace tpu_raiden::transport::lib
