// AES-256-GCM payload codec for configurations B and D (spec D7, D8; ADR-12).
// Fresh random 96-bit nonce per payload, 128-bit tag, enc = 1. Associated data =
// token (16) || record_id (8, big-endian) || version_id (8, big-endian), the same bytes
// as the versions key, so a ciphertext moved to another key fails to open.
// A modified ciphertext, tag, nonce or associated data fails with ERROR "payload
// authentication failed"; a missing key with NOT_FOUND "no key for subject".
#pragma once

#include "engine/key_manager.h"
#include "engine/payload_codec.h"

namespace forgetlsm {

class AesGcmCodec final : public PayloadCodec {
 public:
  explicit AesGcmCodec(KeyManager& keys) : keys_(keys) {}
  Result<SealedPayload> Seal(const keys::Token& token, std::uint64_t record_id, std::uint64_t version_id,
                             std::string_view plaintext) override;
  Result<std::string> Open(const keys::Token& token, std::uint64_t record_id, std::uint64_t version_id,
                           const SealedPayload& sealed) override;

 private:
  KeyManager& keys_;
};

}  // namespace forgetlsm
