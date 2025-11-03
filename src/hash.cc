#include "breakwater/hash.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace breakwater {
namespace {

constexpr std::array<std::uint32_t, 64> round_constants{
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U,
    0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U,
    0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU,
    0x5b9cca4fU, 0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

[[nodiscard]] constexpr std::uint32_t rotate_right(
    const std::uint32_t value, const unsigned count) noexcept {
  return (value >> count) | (value << (32U - count));
}

[[nodiscard]] constexpr std::uint32_t choose(
    const std::uint32_t x, const std::uint32_t y, const std::uint32_t z) noexcept {
  return (x & y) ^ (~x & z);
}

[[nodiscard]] constexpr std::uint32_t majority(
    const std::uint32_t x, const std::uint32_t y, const std::uint32_t z) noexcept {
  return (x & y) ^ (x & z) ^ (y & z);
}

[[nodiscard]] constexpr std::uint32_t upper_sigma_zero(const std::uint32_t value) noexcept {
  return rotate_right(value, 2U) ^ rotate_right(value, 13U) ^ rotate_right(value, 22U);
}

[[nodiscard]] constexpr std::uint32_t upper_sigma_one(const std::uint32_t value) noexcept {
  return rotate_right(value, 6U) ^ rotate_right(value, 11U) ^ rotate_right(value, 25U);
}

[[nodiscard]] constexpr std::uint32_t lower_sigma_zero(const std::uint32_t value) noexcept {
  return rotate_right(value, 7U) ^ rotate_right(value, 18U) ^ (value >> 3U);
}

[[nodiscard]] constexpr std::uint32_t lower_sigma_one(const std::uint32_t value) noexcept {
  return rotate_right(value, 17U) ^ rotate_right(value, 19U) ^ (value >> 10U);
}

}  // namespace

Sha256::Sha256()
    : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
             0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U} {}

void Sha256::transform(const std::uint8_t* block) {
  std::array<std::uint32_t, 64> words{};
  for (std::size_t index = 0; index < 16; ++index) {
    const std::size_t offset = index * 4;
    words[index] = static_cast<std::uint32_t>(block[offset]) << 24U |
                   static_cast<std::uint32_t>(block[offset + 1]) << 16U |
                   static_cast<std::uint32_t>(block[offset + 2]) << 8U |
                   static_cast<std::uint32_t>(block[offset + 3]);
  }
  for (std::size_t index = 16; index < words.size(); ++index) {
    words[index] = lower_sigma_one(words[index - 2]) + words[index - 7] +
                   lower_sigma_zero(words[index - 15]) + words[index - 16];
  }

  std::uint32_t a = state_[0];
  std::uint32_t b = state_[1];
  std::uint32_t c = state_[2];
  std::uint32_t d = state_[3];
  std::uint32_t e = state_[4];
  std::uint32_t f = state_[5];
  std::uint32_t g = state_[6];
  std::uint32_t h = state_[7];
  for (std::size_t index = 0; index < words.size(); ++index) {
    const std::uint32_t temporary_one =
        h + upper_sigma_one(e) + choose(e, f, g) + round_constants[index] + words[index];
    const std::uint32_t temporary_two = upper_sigma_zero(a) + majority(a, b, c);
    h = g;
    g = f;
    f = e;
    e = d + temporary_one;
    d = c;
    c = b;
    b = a;
    a = temporary_one + temporary_two;
  }
  state_[0] += a;
  state_[1] += b;
  state_[2] += c;
  state_[3] += d;
  state_[4] += e;
  state_[5] += f;
  state_[6] += g;
  state_[7] += h;
}

void Sha256::update(const std::span<const std::uint8_t> bytes) {
  if (finished_) throw std::logic_error("cannot update a finalized SHA-256 context");
  if (bytes.size() > std::numeric_limits<std::uint64_t>::max() - total_bytes_) {
    throw std::length_error("SHA-256 input length overflow");
  }
  total_bytes_ += static_cast<std::uint64_t>(bytes.size());
  std::size_t position = 0;
  if (buffered_ != 0) {
    const std::size_t copied = std::min(buffer_.size() - buffered_, bytes.size());
    std::copy_n(bytes.data(), copied, buffer_.data() + buffered_);
    buffered_ += copied;
    position += copied;
    if (buffered_ == buffer_.size()) {
      transform(buffer_.data());
      buffered_ = 0;
    }
  }
  while (bytes.size() - position >= buffer_.size()) {
    transform(bytes.data() + position);
    position += buffer_.size();
  }
  if (position < bytes.size()) {
    buffered_ = bytes.size() - position;
    std::copy_n(bytes.data() + position, buffered_, buffer_.data());
  }
}

void Sha256::update(const std::string_view text) {
  update(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

Sha256Digest Sha256::finish() {
  if (finished_) throw std::logic_error("SHA-256 context was already finalized");
  const std::uint64_t total_bits = total_bytes_ * 8U;
  buffer_[buffered_++] = 0x80U;
  if (buffered_ > 56) {
    std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(buffered_), buffer_.end(), 0U);
    transform(buffer_.data());
    buffered_ = 0;
  }
  std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(buffered_), buffer_.begin() + 56, 0U);
  for (unsigned index = 0; index < 9U; ++index) {
    const unsigned shift = index < 8U ? (7U - index) * 8U : 0U;
    buffer_[56U + index] = static_cast<std::uint8_t>((total_bits >> shift) & 0xffU);
  }
  transform(buffer_.data());
  Sha256Digest digest{};
  for (std::size_t index = 0; index < state_.size(); ++index) {
    digest[index * 4] = static_cast<std::uint8_t>((state_[index] >> 24U) & 0xffU);
    digest[index * 4 + 1] = static_cast<std::uint8_t>((state_[index] >> 16U) & 0xffU);
    digest[index * 4 + 2] = static_cast<std::uint8_t>((state_[index] >> 8U) & 0xffU);
    digest[index * 4 + 3] = static_cast<std::uint8_t>(state_[index] & 0xffU);
  }
  finished_ = true;
  return digest;
}

Sha256Digest sha256(const std::span<const std::uint8_t> bytes) {
  Sha256 context;
  context.update(bytes);
  return context.finish();
}

Sha256Digest sha256(const std::string_view text) {
  Sha256 context;
  context.update(text);
  return context.finish();
}

std::string hex_digest(const Sha256Digest& digest) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string result;
  result.reserve(digest.size() * 2);
  for (const std::uint8_t byte : digest) {
    result.push_back(digits[byte >> 4U]);
    result.push_back(digits[byte & 0x0fU]);
  }
  return result;
}

}  // namespace breakwater
