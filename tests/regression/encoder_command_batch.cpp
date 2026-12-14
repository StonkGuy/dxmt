#include "../../src/dxmt/dxmt_command_batch.hpp"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

struct BumpArena {
  alignas(16) uint8_t buf[4096]{};
  size_t off = 0;

  void *
  operator()(size_t sz, size_t align) {
    off = (off + align - 1) & ~(align - 1);
    assert(off + sz <= sizeof(buf));
    void *p = buf + off;
    off += sz;
    return p;
  }
};

static std::vector<uint16_t>
collect_types(const wmtcmd_base *head) {
  std::vector<uint16_t> out;
  for (auto *c = head; c; c = static_cast<const wmtcmd_base *>(c->next.ptr))
    out.push_back(c->type);
  return out;
}

int main() {
  BumpArena arena;

  // Empty body spliced between prologue and epilogue.
  {
    wmtcmd_render_nop body{};
    body.type = WMTRenderCommandNop;
    body.next.set(nullptr);
    wmtcmd_base *body_tail = reinterpret_cast<wmtcmd_base *>(&body);

    dxmt::CommandListBatch<wmtcmd_render_nop, BumpArena> batch(arena);
    assert(batch.empty());
    auto &wf = batch.append<wmtcmd_render_fence_op>();
    wf.type = WMTRenderCommandWaitForFence;
    wf.fence = 10;
    wf.stages = WMTRenderStagePreRaster;
    auto &sb = batch.append<wmtcmd_render_setbuffer>();
    sb.type = WMTRenderCommandSetVertexBuffer;
    sb.buffer = 20;
    batch.splice(body, body_tail);
    auto &uf = batch.append<wmtcmd_render_fence_op>();
    uf.type = WMTRenderCommandUpdateFence;
    uf.fence = 30;
    uf.stages = WMTRenderStageFragment;

    auto types = collect_types(reinterpret_cast<const wmtcmd_base *>(batch.head()));
    assert((types == std::vector<uint16_t>{
                WMTRenderCommandNop, WMTRenderCommandWaitForFence, WMTRenderCommandSetVertexBuffer,
                WMTRenderCommandUpdateFence}));
  }

  // Merging a non-empty former pass into an empty latter pass preserves latter's tail
  // so epilogue commands appended afterwards follow former's draws instead of dropping them.
  {
    wmtcmd_render_nop r0_head{};
    r0_head.type = WMTRenderCommandNop;
    wmtcmd_render_draw d0{};
    d0.type = WMTRenderCommandDraw;
    d0.next.set(nullptr);
    r0_head.next.set(&d0);
    wmtcmd_base *r0_tail = reinterpret_cast<wmtcmd_base *>(&d0);

    wmtcmd_render_nop r1_head{};
    r1_head.type = WMTRenderCommandNop;
    r1_head.next.set(nullptr);
    wmtcmd_base *r1_tail = reinterpret_cast<wmtcmd_base *>(&r1_head);

    dxmt::PrependCommandList(r0_head, r0_tail, r1_head, r1_tail);
    assert(r0_head.next.get() == nullptr);
    assert(reinterpret_cast<void *>(r0_tail) == &r0_head);
    assert(reinterpret_cast<void *>(r1_tail) == &d0);

    dxmt::CommandListBatch<wmtcmd_render_nop, BumpArena> batch(arena);
    auto &sb = batch.append<wmtcmd_render_setbuffer>();
    sb.type = WMTRenderCommandSetFragmentBuffer;
    batch.splice(r1_head, r1_tail);
    auto &uf = batch.append<wmtcmd_render_fence_op>();
    uf.type = WMTRenderCommandUpdateFence;

    auto types = collect_types(reinterpret_cast<const wmtcmd_base *>(batch.head()));
    assert((types == std::vector<uint16_t>{
                WMTRenderCommandNop, WMTRenderCommandSetFragmentBuffer, WMTRenderCommandDraw,
                WMTRenderCommandUpdateFence}));
  }

  // Merging non-empty former into non-empty latter preserves former-then-latter order and latter's tail.
  {
    wmtcmd_render_nop r0_head{};
    wmtcmd_render_draw d0{};
    d0.type = WMTRenderCommandDraw;
    d0.next.set(nullptr);
    r0_head.next.set(&d0);
    wmtcmd_base *r0_tail = reinterpret_cast<wmtcmd_base *>(&d0);

    wmtcmd_render_nop r1_head{};
    wmtcmd_render_draw_indexed d1{};
    d1.type = WMTRenderCommandDrawIndexed;
    d1.next.set(nullptr);
    r1_head.next.set(&d1);
    wmtcmd_base *r1_tail = reinterpret_cast<wmtcmd_base *>(&d1);

    dxmt::PrependCommandList(r0_head, r0_tail, r1_head, r1_tail);
    assert(reinterpret_cast<void *>(r1_tail) == &d1);

    dxmt::CommandListBatch<wmtcmd_render_nop, BumpArena> batch(arena);
    batch.splice(r1_head, r1_tail);
    auto &uf = batch.append<wmtcmd_render_fence_op>();
    uf.type = WMTRenderCommandUpdateFence;

    auto types = collect_types(reinterpret_cast<const wmtcmd_base *>(batch.head()));
    assert((types == std::vector<uint16_t>{
                WMTRenderCommandNop, WMTRenderCommandDraw, WMTRenderCommandDrawIndexed,
                WMTRenderCommandUpdateFence}));
  }
}
