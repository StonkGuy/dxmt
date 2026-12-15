#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include "../../src/util/util_bit.hpp"
#include "../../src/dxmt/dxmt_binding_set.hpp"
#include "../../src/d3d11/d3d11_context_dirty.hpp"

namespace {

struct FakeResource {
  int id = 0;
};

struct FakeSRV {
  FakeResource *res = nullptr;
  FakeResource *
  resourcePtr() const {
    return res;
  }
};

template <typename T> struct FakePtr {
  T *p = nullptr;
  FakePtr() = default;
  FakePtr(T *ptr) : p(ptr) {}
  T *
  ptr() const {
    return p;
  }
  T *
  operator->() const {
    return p;
  }
  explicit operator bool() const { return p != nullptr; }
};

struct FakeVB {
  FakeResource *RawPointer = nullptr;
  FakePtr<FakeResource> Buffer{};
  uint32_t Stride = 0;
  uint32_t Offset = 0;
};

struct FakeCB {
  FakeResource *RawPointer = nullptr;
  FakePtr<FakeResource> Buffer{};
};

struct FakeSRVBinding {
  FakeSRV *RawPointer = nullptr;
  FakePtr<FakeSRV> SRV{};
};

struct FakeUAVBinding {
  FakeResource *RawPointer = nullptr;
};

struct FakeStageState {
  dxmt::BindingSet<FakeSRVBinding, 128> SRVs;
  dxmt::BindingSet<FakeCB, 14> ConstantBuffers;
};

struct FakeContextState {
  std::array<FakeStageState, 6> ShaderStages{};
  struct {
    dxmt::BindingSet<FakeVB, 32> VertexBuffers;
  } InputAssembler{};
};

} // namespace

namespace dxmt {

template <> struct redundant_binding_trait<FakeVB> {
  static bool
  is_redundant(const FakeVB &left, const FakeVB &right) {
    return left.RawPointer == right.RawPointer;
  }
};

template <> struct redundant_binding_trait<FakeCB> {
  static bool
  is_redundant(const FakeCB &left, const FakeCB &right) {
    return left.RawPointer == right.RawPointer;
  }
};

template <> struct redundant_binding_trait<FakeSRVBinding> {
  static bool
  is_redundant(const FakeSRVBinding &left, const FakeSRVBinding &right) {
    return left.RawPointer == right.RawPointer;
  }
};

template <> struct redundant_binding_trait<FakeUAVBinding> {
  static bool
  is_redundant(const FakeUAVBinding &left, const FakeUAVBinding &right) {
    return left.RawPointer == right.RawPointer;
  }
};

} // namespace dxmt

int
main() {
  // 1. bitset::clearMask(hi, lo) and BindingSet::clear_dirty_mask(hi, lo)
  {
    dxmt::bit::bitset<64> bs64;
    bs64.setAll();
    bs64.clearMask(0x1234ull, 0x0full);
    assert(bs64.qword(0) == ~0x0full);

    dxmt::BindingSet<FakeSRVBinding, 128> srvs;
    FakeResource r0{1};
    FakeSRV srv{&r0};
    for (size_t slot : {size_t(0), size_t(5), size_t(63), size_t(64), size_t(95), size_t(127)}) {
      bool replaced = false;
      auto &e = srvs.bind(slot, {&srv, {&srv}}, replaced);
      assert(replaced);
      (void)e;
    }
    srvs.clear_dirty_mask((1ull << 0) | (1ull << (127 - 64)), (1ull << 0) | (1ull << 63));
    assert(!srvs.test_dirty(0));
    assert(srvs.test_dirty(5));
    assert(!srvs.test_dirty(63));
    assert(!srvs.test_dirty(64));
    assert(srvs.test_dirty(95));
    assert(!srvs.test_dirty(127));

    dxmt::BindingSet<FakeCB, 14> cbs;
    FakeResource cb_res{2};
    for (size_t slot : {size_t(0), size_t(2), size_t(13)}) {
      bool replaced = false;
      cbs.bind(slot, {&cb_res, {&cb_res}}, replaced);
    }
    cbs.clear_dirty_mask(uint16_t((1u << 0) | (1u << 13)));
    assert(!cbs.test_dirty(0));
    assert(cbs.test_dirty(2));
    assert(!cbs.test_dirty(13));
  }

  // 2. MarkResourceDirtyOnDiscard: slot-targeted vs fallback
  {
    FakeResource bufA{1}, bufB{2}, texX{3}, texY{4}, unbound{5};
    FakeSRV srvX{&texX}, srvY{&texY}, srvBufA{&bufA};
    FakeContextState state;

    auto bind_vb = [&](size_t slot, FakeResource *r, uint32_t stride, uint32_t offset) {
      bool rep = false;
      auto &e = state.InputAssembler.VertexBuffers.bind(slot, {r, {r}, stride, offset}, rep);
      e.Buffer = {r};
      e.Stride = stride;
      e.Offset = offset;
    };
    auto bind_cb = [&](size_t stage, size_t slot, FakeResource *r) {
      bool rep = false;
      auto &e = state.ShaderStages[stage].ConstantBuffers.bind(slot, {r, {r}}, rep);
      e.Buffer = {r};
    };
    auto bind_srv = [&](size_t stage, size_t slot, FakeSRV *s) {
      bool rep = false;
      auto &e = state.ShaderStages[stage].SRVs.bind(slot, {s, {s}}, rep);
      e.SRV = {s};
    };

    bind_vb(1, &bufA, 16, 0);
    bind_vb(2, &bufB, 32, 4);
    bind_vb(4, &bufA, 16, 64);
    bind_cb(0, 0, &bufA);
    bind_cb(0, 3, &bufB);
    bind_cb(1, 2, &bufB);
    bind_srv(0, 2, &srvX);
    bind_srv(0, 70, &srvY);
    bind_srv(1, 1, &srvX);
    bind_srv(1, 65, &srvBufA);
    bind_srv(5, 0, nullptr);

    auto clear_all_dirty = [&]() {
      state.InputAssembler.VertexBuffers.clear_dirty();
      for (auto &stage : state.ShaderStages) {
        stage.ConstantBuffers.clear_dirty();
        stage.SRVs.clear_dirty();
      }
    };

    // Discard bufA bound to VB(1,4), VS CB(0), PS SRV(65)
    clear_all_dirty();
    dxmt::MarkResourceDirtyOnDiscard(state, &bufA, true, true, true, true);
    assert(state.InputAssembler.VertexBuffers.test_dirty(1));
    assert(!state.InputAssembler.VertexBuffers.test_dirty(2));
    assert(state.InputAssembler.VertexBuffers.test_dirty(4));
    assert(state.ShaderStages[0].ConstantBuffers.test_dirty(0));
    assert(!state.ShaderStages[0].ConstantBuffers.test_dirty(3));
    assert(!state.ShaderStages[1].ConstantBuffers.test_dirty(2));
    assert(!state.ShaderStages[0].SRVs.test_dirty(2));
    assert(!state.ShaderStages[0].SRVs.test_dirty(70));
    assert(!state.ShaderStages[1].SRVs.test_dirty(1));
    assert(state.ShaderStages[1].SRVs.test_dirty(65));
    assert(!state.ShaderStages[5].SRVs.test_dirty(0));

    // Discard texX bound to VS SRV(2) and PS SRV(1)
    clear_all_dirty();
    dxmt::MarkResourceDirtyOnDiscard(state, &texX, false, false, true, true);
    assert(!state.InputAssembler.VertexBuffers.any_dirty());
    for (auto &stage : state.ShaderStages)
      assert(!stage.ConstantBuffers.any_dirty());
    assert(state.ShaderStages[0].SRVs.test_dirty(2));
    assert(!state.ShaderStages[0].SRVs.test_dirty(70));
    assert(state.ShaderStages[1].SRVs.test_dirty(1));
    assert(!state.ShaderStages[1].SRVs.test_dirty(65));

    // Discard unbound resource marks nothing dirty
    clear_all_dirty();
    dxmt::MarkResourceDirtyOnDiscard(state, &unbound, true, true, true, true);
    assert(!state.InputAssembler.VertexBuffers.any_dirty());
    for (auto &stage : state.ShaderStages) {
      assert(!stage.ConstantBuffers.any_dirty());
      assert(!stage.SRVs.any_dirty());
    }

    // Fallback when optimize == false marks all slots dirty for enabled types
    clear_all_dirty();
    dxmt::MarkResourceDirtyOnDiscard(state, &unbound, true, false, false, false);
    assert(state.InputAssembler.VertexBuffers.test_dirty(0));
    assert(state.InputAssembler.VertexBuffers.test_dirty(31));
    for (auto &stage : state.ShaderStages) {
      assert(!stage.ConstantBuffers.any_dirty());
      assert(!stage.SRVs.any_dirty());
    }

    clear_all_dirty();
    dxmt::MarkResourceDirtyOnDiscard(state, &unbound, false, true, true, false);
    assert(!state.InputAssembler.VertexBuffers.any_dirty());
    for (auto &stage : state.ShaderStages) {
      assert(stage.ConstantBuffers.test_dirty(0) && stage.ConstantBuffers.test_dirty(13));
      assert(stage.SRVs.test_dirty(0) && stage.SRVs.test_dirty(127));
    }
  }

  // 3. IA/OM dedupe helpers
  {
    int il1 = 0, il2 = 0;
    assert(dxmt::ShouldSkipInputLayoutUpdate(&il1, &il1, true));
    assert(dxmt::ShouldSkipInputLayoutUpdate<int>(nullptr, nullptr, true));
    assert(!dxmt::ShouldSkipInputLayoutUpdate(&il1, &il2, true));
    assert(!dxmt::ShouldSkipInputLayoutUpdate(&il1, &il1, false));

    int ib1 = 0, ib2 = 0;
    assert(!dxmt::ShouldEmitIndexBufferUpdate(&ib1, &ib1, true));
    assert(!dxmt::ShouldEmitIndexBufferUpdate<int>(nullptr, nullptr, true));
    assert(dxmt::ShouldEmitIndexBufferUpdate(&ib1, &ib2, true));
    assert(dxmt::ShouldEmitIndexBufferUpdate<int>(&ib1, nullptr, true));
    assert(dxmt::ShouldEmitIndexBufferUpdate(&ib1, &ib1, false));

    dxmt::BindingSet<FakeVB, 32> vbs;
    FakeResource vb_res{10};
    bool rep = false;
    auto &entry = vbs.bind(0, {&vb_res, {&vb_res}, 16, 32}, rep);
    entry.Stride = 16;
    entry.Offset = 32;
    vbs.clear_dirty();

    uint32_t same_stride = 16, same_offset = 32;
    assert(!dxmt::UpdateVertexBufferBindingOffset(vbs, 0, entry, &same_stride, &same_offset, true));
    assert(!vbs.test_dirty(0));
    const uint32_t *null_u32 = nullptr;
    assert(!dxmt::UpdateVertexBufferBindingOffset(vbs, 0, entry, null_u32, null_u32, true));
    assert(!vbs.test_dirty(0));
    assert(dxmt::UpdateVertexBufferBindingOffset(vbs, 0, entry, &same_stride, &same_offset, false));
    assert(!vbs.test_dirty(0));

    uint32_t new_stride = 24;
    assert(dxmt::UpdateVertexBufferBindingOffset(vbs, 0, entry, &new_stride, &same_offset, true));
    assert(entry.Stride == 24 && entry.Offset == 32);
    assert(vbs.test_dirty(0));
    vbs.clear_dirty();

    uint32_t new_offset = 64;
    assert(dxmt::UpdateVertexBufferBindingOffset(vbs, 0, entry, &new_stride, &new_offset, true));
    assert(entry.Stride == 24 && entry.Offset == 64);
    assert(vbs.test_dirty(0));

    float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    assert(dxmt::UpdateBlendFactor(blend_factor, nullptr, true));
    assert(blend_factor[0] == 1.0f && blend_factor[3] == 1.0f);
    assert(!dxmt::UpdateBlendFactor(blend_factor, nullptr, true));
    assert(dxmt::UpdateBlendFactor(blend_factor, nullptr, false));

    float f1[4] = {0.0f, 0.25f, 0.5f, 1.0f};
    assert(dxmt::UpdateBlendFactor(blend_factor, f1, true));
    assert(!dxmt::UpdateBlendFactor(blend_factor, f1, true));
    // Bit-exact comparison detects -0.0f vs +0.0f
    float f_neg0[4] = {-0.0f, 0.25f, 0.5f, 1.0f};
    assert(dxmt::UpdateBlendFactor(blend_factor, f_neg0, true));

    int dss1 = 0, dss2 = 0;
    int *cur_dss = &dss1;
    uint32_t cur_ref = 7;
    assert(dxmt::UpdateDepthStencilState(cur_dss, cur_ref, &dss1, 7u, true) == dxmt::DepthStencilDirtyAction::None);
    assert(dxmt::UpdateDepthStencilState(cur_dss, cur_ref, &dss1, 9u, true) == dxmt::DepthStencilDirtyAction::StencilRefOnly);
    assert(cur_dss == &dss1 && cur_ref == 9u);
    assert(dxmt::UpdateDepthStencilState(cur_dss, cur_ref, &dss2, 9u, true) == dxmt::DepthStencilDirtyAction::DepthStencilState);
    assert(cur_dss == &dss2 && cur_ref == 9u);
    assert(dxmt::UpdateDepthStencilState(cur_dss, cur_ref, &dss2, 9u, false) == dxmt::DepthStencilDirtyAction::DepthStencilState);
  }

  return 0;
}
