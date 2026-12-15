#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "sha256.hpp"

#if !__has_include("d3dcommon.h")
using D3D_MIN_PRECISION = int;
#ifndef D3D11_SO_STREAM_COUNT
#define D3D11_SO_STREAM_COUNT 4
#endif
#endif
#include "DXBCUtils.h"

namespace {

std::string
to_hex(const sha256_hash &h) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (uint8_t b : h.hash) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0xf]);
  }
  return out;
}

bool
operator==(const sha256_hash &a, const sha256_hash &b) {
  return std::memcmp(a.hash, b.hash, sizeof(a.hash)) == 0;
}

// Standalone mirror of dxbc_converter.hpp::Signature with construction counter
// to verify zero Signature allocations occur for non-matching parameters.
struct TrackedSignature {
  static inline unsigned constructed_count = 0;

  TrackedSignature(const microsoft::D3D11_SIGNATURE_PARAMETER &p) :
      semantic_name_(p.SemanticName),
      semantic_index_(static_cast<uint8_t>(p.SemanticIndex)),
      stream_(static_cast<uint8_t>(p.Stream)),
      mask_(p.Mask),
      register_(static_cast<uint8_t>(p.Register)),
      system_value_(p.SystemValue),
      component_type_(p.ComponentType) {
    ++constructed_count;
    std::transform(semantic_name_.begin(), semantic_name_.end(), semantic_name_.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
  }

  TrackedSignature() :
      semantic_name_("INVALID"),
      semantic_index_(0),
      stream_(0),
      mask_(0),
      register_(0),
      system_value_(microsoft::D3D10_SB_NAME_UNDEFINED),
      component_type_(microsoft::D3D10_SB_REGISTER_COMPONENT_UNKNOWN) {}

  std::string_view semanticName() const { return semantic_name_; }
  uint32_t semanticIndex() const { return semantic_index_; }
  uint32_t stream() const { return stream_; }
  uint32_t mask() const { return mask_; }
  uint32_t reg() const { return register_; }
  uint32_t componentType() const { return component_type_; }

  std::string consistentAttributeName() const {
    return "reg" + std::to_string(register_) + "_" + std::to_string(std::countr_zero(static_cast<unsigned>(mask_ & 0xFu)));
  }

  std::string semantic_name_;
  uint8_t semantic_index_;
  uint8_t stream_;
  uint8_t mask_;
  uint8_t register_;
  microsoft::D3D10_SB_NAME system_value_;
  uint32_t component_type_;
};

// Mirrors the zero-alloc findSignatureElement logic in dxbc_signature.cpp.
TrackedSignature
find_signature_element_zero_alloc(
    const microsoft::D3D11_SIGNATURE_PARAMETER *params, unsigned count, unsigned reg, uint32_t mask
) {
  for (unsigned i = 0; i < count; i++) {
    if ((params[i].Register == reg) && ((params[i].Mask & mask) != 0)) {
      return TrackedSignature(params[i]);
    }
  }
  return TrackedSignature();
}

// Legacy behavior: constructs TrackedSignature on every visited element.
TrackedSignature
find_signature_element_legacy(
    const microsoft::D3D11_SIGNATURE_PARAMETER *params, unsigned count, unsigned reg, uint32_t mask
) {
  for (unsigned i = 0; i < count; i++) {
    auto sig = TrackedSignature(params[i]);
    if ((sig.reg() == reg) && ((sig.mask() & mask) != 0)) {
      return sig;
    }
  }
  return TrackedSignature();
}

void
test_sha256() {
  static_assert(sizeof(sha256_hash) == 32);

  sha256_hash zero{};
  for (uint8_t b : zero.hash)
    assert(b == 0);

  struct Vector {
    const char *input;
    const char *expected_hex;
  };
  const Vector vectors[] = {
      {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
      {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
      {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
       "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
      {"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
       "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"},
  };

  for (const auto &v : vectors) {
    const auto *bytes = reinterpret_cast<const uint8_t *>(v.input);
    const size_t len = std::strlen(v.input);
    auto h_api = compute_sha256_hash(bytes, len);
    auto h_portable = sha256_detail::compute_sha256_hash_portable(bytes, len);
    assert(to_hex(h_api) == v.expected_hex);
    assert(to_hex(h_portable) == v.expected_hex);
    assert(h_api == h_portable);
  }

  // Null pointer with zero length must match empty string without UB.
  {
    auto h_null = compute_sha256_hash(nullptr, 0);
    auto h_null_portable = sha256_detail::compute_sha256_hash_portable(nullptr, 0);
    assert(to_hex(h_null) == vectors[0].expected_hex);
    assert(h_null == h_null_portable);
  }

  // NIST 1,000,000 * 'a' test vector.
  {
    std::vector<uint8_t> million_a(1000000, uint8_t('a'));
    auto h_api = compute_sha256_hash(million_a.data(), million_a.size());
    auto h_portable = sha256_detail::compute_sha256_hash_portable(million_a.data(), million_a.size());
    static constexpr const char *kExpected =
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0";
    assert(to_hex(h_api) == kExpected);
    assert(to_hex(h_portable) == kExpected);
  }

  // Exhaustive block-boundary (0..260) and unaligned pointer offset (0..7) check.
  std::vector<uint8_t> buf(512);
  for (size_t i = 0; i < buf.size(); ++i)
    buf[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xffu);

  for (size_t offset = 0; offset < 8; ++offset) {
    for (size_t len = 0; len <= 260; ++len) {
      auto h_api = compute_sha256_hash(buf.data() + offset, len);
      auto h_portable = sha256_detail::compute_sha256_hash_portable(buf.data() + offset, len);
      assert(h_api == h_portable);
    }
  }
}

void
test_dxbc_signature_matching() {
  char name_pos[] = "SV_POSITION";
  char name_tex[] = "TEXCOORD";
  char name_col[] = "COLOR";
  char name_clip[] = "SV_ClipDistance";

  std::array<microsoft::D3D11_SIGNATURE_PARAMETER, 6> params{{
      {0, name_pos, 0, microsoft::D3D10_SB_NAME_POSITION, microsoft::D3D10_SB_REGISTER_COMPONENT_FLOAT32, 0, 0b1111, {0}, D3D_MIN_PRECISION{}},
      {0, name_tex, 0, microsoft::D3D10_SB_NAME_UNDEFINED, microsoft::D3D10_SB_REGISTER_COMPONENT_FLOAT32, 1, 0b0011, {0}, D3D_MIN_PRECISION{}},
      {0, name_tex, 1, microsoft::D3D10_SB_NAME_UNDEFINED, microsoft::D3D10_SB_REGISTER_COMPONENT_FLOAT32, 1, 0b1100, {0}, D3D_MIN_PRECISION{}},
      {0, name_col, 0, microsoft::D3D10_SB_NAME_UNDEFINED, microsoft::D3D10_SB_REGISTER_COMPONENT_UINT32, 2, 0b0111, {0}, D3D_MIN_PRECISION{}},
      {0, name_clip, 0, microsoft::D3D10_SB_NAME_CLIP_DISTANCE, microsoft::D3D10_SB_REGISTER_COMPONENT_FLOAT32, 3, 0b0011, {0}, D3D_MIN_PRECISION{}},
      {0, name_clip, 1, microsoft::D3D10_SB_NAME_CLIP_DISTANCE, microsoft::D3D10_SB_REGISTER_COMPONENT_FLOAT32, 3, 0b0100, {0}, D3D_MIN_PRECISION{}},
  }};

  struct Query {
    unsigned reg;
    uint32_t mask;
    uint8_t expected_mask;
    uint32_t expected_index;
    const char *expected_name;
    const char *expected_attr;
  };
  const Query queries[] = {
      {0, 0b1111, 0b1111, 0, "sv_position", "reg0_0"},
      {1, 0b0011, 0b0011, 0, "texcoord", "reg1_0"},
      {1, 0b1100, 0b1100, 1, "texcoord", "reg1_2"},
      {1, 0b1111, 0b0011, 0, "texcoord", "reg1_0"},
      {2, 0b0010, 0b0111, 0, "color", "reg2_0"},
      {3, 0b0100, 0b0100, 1, "sv_clipdistance", "reg3_2"},
      {3, 0b1000, 0, 0, "INVALID", nullptr},
      {9, 0b1111, 0, 0, "INVALID", nullptr},
  };

  for (const auto &q : queries) {
    TrackedSignature::constructed_count = 0;
    auto fast = find_signature_element_zero_alloc(params.data(), static_cast<unsigned>(params.size()), q.reg, q.mask);
    const unsigned fast_constructions = TrackedSignature::constructed_count;

    TrackedSignature::constructed_count = 0;
    auto legacy = find_signature_element_legacy(params.data(), static_cast<unsigned>(params.size()), q.reg, q.mask);

    assert(fast.mask() == legacy.mask());
    assert(fast.reg() == legacy.reg());
    assert(fast.stream() == legacy.stream());
    assert(fast.semanticIndex() == legacy.semanticIndex());
    assert(fast.semanticName() == legacy.semanticName());
    assert(fast.componentType() == legacy.componentType());

    assert(fast.mask() == q.expected_mask);
    assert(fast.semanticIndex() == q.expected_index);
    assert(fast.semanticName() == q.expected_name);
    if (q.expected_attr) {
      assert(fast.consistentAttributeName() == q.expected_attr);
      assert(fast_constructions == 1);
    } else {
      assert(fast_constructions == 0);
    }
  }
}

} // namespace

int
main() {
  test_sha256();
  test_dxbc_signature_matching();
  return 0;
}
