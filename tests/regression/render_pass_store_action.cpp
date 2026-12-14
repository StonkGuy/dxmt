#include "../../src/dxmt/dxmt_render_pass_opt.hpp"
#include <array>
#include <cassert>
#include <cstdint>

struct FakeKey {
  uint32_t mip_start = 0, mip_end = 1, array_start = 0, array_end = 1;
};

struct FakeView {
  void *allocation = nullptr;
  FakeKey key{};
};

struct FakeAttachment {
  FakeView *attachment = nullptr;
  WMTLoadAction load_action = WMTLoadActionLoad;
  WMTStoreAction store_action = WMTStoreActionStore;
  uint16_t level = 0;
  uint16_t slice = 0;
  uint32_t depth_plane = 0;
};

struct FakeRender {
  std::array<FakeAttachment, 8> colors{};
  FakeAttachment depth{};
  FakeAttachment stencil{};
  uint16_t render_target_array_length = 1;
  uint32_t render_target_width = 1024;
  uint32_t render_target_height = 768;
  uint8_t dsv_readonly_flags = 0;
  uint8_t render_target_count = 1;
};

struct FakeClear {
  FakeView *attachment = nullptr;
  unsigned clear_dsv = 0;
  unsigned array_length = 1;
};

int main() {
  int alloc_c0 = 0, alloc_d0 = 0, alloc_other = 0;
  FakeView c0_unorm{&alloc_c0, {0, 1, 0, 1}};
  FakeView c0_srgb{&alloc_c0, {0, 1, 0, 1}};
  FakeView c0_mip1{&alloc_c0, {1, 2, 0, 1}};
  FakeView d0{&alloc_d0, {0, 1, 0, 1}};
  FakeView other{&alloc_other, {0, 1, 0, 1}};

  // 1. Render -> Render where r1 absorbed a depth clear (VRChat R41 -> R17, R11 -> R25):
  //    r0's depth store becomes DontCare; color (loaded by r1) stays Store.
  {
    FakeRender r0{}, r1{};
    r0.colors[0] = {&c0_unorm, WMTLoadActionLoad, WMTStoreActionStore};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r1.colors[0] = {&c0_unorm, WMTLoadActionLoad, WMTStoreActionStore};
    r1.depth = {&d0, WMTLoadActionClear, WMTStoreActionStore};
    dxmt::OptimizeRenderToRenderStoreActions(&r0, &r1);
    assert(r0.depth.store_action == WMTStoreActionDontCare);
    assert(r0.colors[0].store_action == WMTStoreActionStore);
  }

  // 2. MSAA color StoreAndMultisampleResolve downgraded to MultisampleResolve when r1 clears color
  //    (even via a format-reinterpreted sRGB view of the same subresource).
  {
    FakeRender r0{}, r1{};
    r0.colors[0] = {&c0_unorm, WMTLoadActionLoad, WMTStoreActionStoreAndMultisampleResolve};
    r1.colors[0] = {&c0_srgb, WMTLoadActionClear, WMTStoreActionStore};
    dxmt::OptimizeRenderToRenderStoreActions(&r0, &r1);
    assert(r0.colors[0].store_action == WMTStoreActionMultisampleResolve);
  }

  // 3. Different mip level must NOT downgrade store action.
  {
    FakeRender r0{}, r1{};
    r0.colors[0] = {&c0_unorm, WMTLoadActionLoad, WMTStoreActionStore};
    r1.colors[0] = {&c0_mip1, WMTLoadActionClear, WMTStoreActionStore};
    dxmt::OptimizeRenderToRenderStoreActions(&r0, &r1);
    assert(r0.colors[0].store_action == WMTStoreActionStore);
  }

  // 4. Smaller render area on r1 must NOT downgrade r0's store action.
  {
    FakeRender r0{}, r1{};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r1.depth = {&d0, WMTLoadActionClear, WMTStoreActionStore};
    r1.render_target_width = 512;
    dxmt::OptimizeRenderToRenderStoreActions(&r0, &r1);
    assert(r0.depth.store_action == WMTStoreActionStore);
  }

  // 5. Read-only DSV on r1 must NOT downgrade r0's depth store.
  {
    FakeRender r0{}, r1{};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r1.depth = {&d0, WMTLoadActionClear, WMTStoreActionStore};
    r1.dsv_readonly_flags = 1;
    dxmt::OptimizeRenderToRenderStoreActions(&r0, &r1);
    assert(r0.depth.store_action == WMTStoreActionStore);
  }

  // 6. Render -> Clear downgrades color StoreAndMultisampleResolve -> MultisampleResolve,
  //    and leaves non-matching attachments untouched.
  {
    FakeRender r0{};
    r0.render_target_count = 2;
    r0.colors[0] = {&c0_unorm, WMTLoadActionLoad, WMTStoreActionStoreAndMultisampleResolve};
    r0.colors[1] = {&other, WMTLoadActionLoad, WMTStoreActionStore};
    FakeClear clear{&c0_unorm, 0, 1};
    dxmt::OptimizeRenderToClearStoreActions(&r0, &clear);
    assert(r0.colors[0].store_action == WMTStoreActionMultisampleResolve);
    assert(r0.colors[1].store_action == WMTStoreActionStore);
  }

  // 7. Render -> Clear for depth/stencil downgrades only the cleared plane.
  {
    FakeRender r0{};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r0.stencil = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    FakeClear clear{&d0, 1, 1};
    dxmt::OptimizeRenderToClearStoreActions(&r0, &clear);
    assert(r0.depth.store_action == WMTStoreActionDontCare);
    assert(r0.stencil.store_action == WMTStoreActionStore);
  }
}
