#include "../../src/dxmt/dxmt_deptrack.hpp"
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

struct FakeDiscard {
  FakeView *attachment = nullptr;
  unsigned discard_planes = 0;
  bool full_resource = false;
};

int main() {
  // 1. GenericAccessTracker discard plane bits (forward LoadActionDontCare tracking).
  {
    dxmt::GenericAccessTracker tracker{};
    assert(!tracker.isDiscarded(1));
    assert(!tracker.isDiscarded(2));
    assert(!tracker.isDiscarded(3));

    tracker.markDiscarded(1);
    assert(tracker.isDiscarded(1));
    assert(!tracker.isDiscarded(2));
    assert(!tracker.isDiscarded(3));

    tracker.markDiscarded(2);
    assert(tracker.isDiscarded(1));
    assert(tracker.isDiscarded(2));
    assert(tracker.isDiscarded(3));

    tracker.clearDiscarded();
    assert(!tracker.isDiscarded(1));
    assert(!tracker.isDiscarded(2));
  }

  int alloc_c0 = 0, alloc_d0 = 0, alloc_other = 0;
  FakeView c0_slice0{&alloc_c0, {0, 1, 0, 1}};
  FakeView c0_full{&alloc_c0, {0, 4, 0, 6}};
  FakeView c0_array4{&alloc_c0, {0, 1, 0, 4}};
  FakeView d0{&alloc_d0, {0, 1, 0, 1}};
  FakeView other{&alloc_other, {0, 1, 0, 1}};

  // 2. Render (MSAA resolve) -> DiscardView(color) downgrades StoreAndMultisampleResolve -> MultisampleResolve,
  //    leaving other color targets and depth untouched.
  {
    FakeRender r0{};
    r0.render_target_count = 2;
    r0.colors[0] = {&c0_slice0, WMTLoadActionLoad, WMTStoreActionStoreAndMultisampleResolve};
    r0.colors[1] = {&other, WMTLoadActionLoad, WMTStoreActionStore};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    FakeDiscard d{&c0_slice0, 1, false};
    dxmt::OptimizeRenderToDiscardStoreActions(&r0, &d);
    assert(r0.colors[0].store_action == WMTStoreActionMultisampleResolve);
    assert(r0.colors[1].store_action == WMTStoreActionStore);
    assert(r0.depth.store_action == WMTStoreActionStore);
  }

  // 3. Render -> DiscardView(dsv) downgrades only discarded depth/stencil planes.
  {
    FakeRender r0{};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r0.stencil = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    FakeDiscard d_depth{&d0, 1, false};
    dxmt::OptimizeRenderToDiscardStoreActions(&r0, &d_depth);
    assert(r0.depth.store_action == WMTStoreActionDontCare);
    assert(r0.stencil.store_action == WMTStoreActionStore);

    FakeDiscard d_stencil{&d0, 2, false};
    dxmt::OptimizeRenderToDiscardStoreActions(&r0, &d_stencil);
    assert(r0.stencil.store_action == WMTStoreActionDontCare);
  }

  // 4. DiscardResource (full mip/array view) downgrades narrow subresource attachment.
  {
    FakeRender r0{};
    r0.colors[0] = {&c0_slice0, WMTLoadActionLoad, WMTStoreActionStore};
    FakeDiscard d_full{&c0_full, 3, true};
    dxmt::OptimizeRenderToDiscardStoreActions(&r0, &d_full);
    assert(r0.colors[0].store_action == WMTStoreActionDontCare);
  }

  // 5. Narrow single-slice DiscardView must NOT downgrade a wider multi-slice attachment.
  {
    FakeRender r0{};
    r0.render_target_array_length = 4;
    r0.colors[0] = {&c0_array4, WMTLoadActionLoad, WMTStoreActionStore};
    FakeDiscard d_narrow{&c0_slice0, 1, false};
    dxmt::OptimizeRenderToDiscardStoreActions(&r0, &d_narrow);
    assert(r0.colors[0].store_action == WMTStoreActionStore);
  }

  // 6. Read-only DSV on r0 must NOT be downgraded (concurrent read-only passes do not fence-depend).
  {
    FakeRender r0{};
    r0.depth = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r0.stencil = {&d0, WMTLoadActionLoad, WMTStoreActionStore};
    r0.dsv_readonly_flags = 1; // depth read-only, stencil writable
    FakeDiscard d_both{&d0, 3, false};
    dxmt::OptimizeRenderToDiscardStoreActions(&r0, &d_both);
    assert(r0.depth.store_action == WMTStoreActionStore);
    assert(r0.stencil.store_action == WMTStoreActionDontCare);

    FakeRender r1{};
    r1.depth = {&d0, WMTLoadActionClear, WMTStoreActionStore};
    r0.stencil.store_action = WMTStoreActionStore;
    dxmt::OptimizeRenderToRenderStoreActions(&r0, &r1);
    assert(r0.depth.store_action == WMTStoreActionStore);

    FakeClear c{&d0, 3, 1};
    dxmt::OptimizeRenderToClearStoreActions(&r0, &c);
    assert(r0.depth.store_action == WMTStoreActionStore);
    assert(r0.stencil.store_action == WMTStoreActionDontCare);
  }

  // 7. GenericAccessTracker::discardedPlanes() and OptimizeClearToDiscard.
  {
    dxmt::GenericAccessTracker tracker{};
    tracker.markDiscarded(1);
    assert(tracker.discardedPlanes() == 1);
    tracker.markDiscarded(2);
    assert(tracker.discardedPlanes() == 3);

    FakeClear clr_color{&c0_slice0, 0, 1};
    FakeDiscard d_color{&c0_full, 1, true};
    assert(dxmt::OptimizeClearToDiscard(&clr_color, &d_color));
    assert(clr_color.attachment == nullptr);

    FakeClear clr_ds{&d0, 3, 1};
    FakeDiscard d_depth{&d0, 1, false};
    assert(!dxmt::OptimizeClearToDiscard(&clr_ds, &d_depth));
    assert(clr_ds.clear_dsv == 2 && clr_ds.attachment != nullptr);
    FakeDiscard d_stencil{&d0, 2, false};
    assert(dxmt::OptimizeClearToDiscard(&clr_ds, &d_stencil));
    assert(clr_ds.clear_dsv == 0 && clr_ds.attachment == nullptr);
  }
}
