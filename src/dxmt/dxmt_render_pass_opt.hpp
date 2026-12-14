#pragma once

#include "winemetal.h"

namespace dxmt {

inline WMTStoreAction
DowngradeStoreActionOnClear(WMTStoreAction action) {
  switch (action) {
  case WMTStoreActionStore:
    return WMTStoreActionDontCare;
  case WMTStoreActionStoreAndMultisampleResolve:
    return WMTStoreActionMultisampleResolve;
  default:
    return action;
  }
}

template <typename ViewRef>
inline bool
IsSameAttachmentSubresource(const ViewRef &a, const ViewRef &b) {
  if (!a || !b)
    return false;
  if (a == b)
    return true;
  return a->allocation == b->allocation && a->key.mip_start == b->key.mip_start &&
         a->key.mip_end == b->key.mip_end && a->key.array_start == b->key.array_start &&
         a->key.array_end == b->key.array_end;
}

/**
 * When a Clear encoder immediately follows a Render encoder (with no intervening
 * encoder depending on the Render encoder's outputs), downgrade the store action
 * of any matching color/depth/stencil attachment to avoid writing dead tile data
 * (or storing MSAA samples in addition to resolving them).
 */
template <typename RenderData, typename ClearData>
inline void
OptimizeRenderToClearStoreActions(RenderData *render, const ClearData *clear) {
  if (render->render_target_array_length != clear->array_length)
    return;
  if (clear->clear_dsv) {
    if ((clear->clear_dsv & 1) && render->depth.depth_plane == 0 && render->depth.level == 0 &&
        render->depth.slice == 0 && IsSameAttachmentSubresource(render->depth.attachment, clear->attachment))
      render->depth.store_action = DowngradeStoreActionOnClear(render->depth.store_action);
    if ((clear->clear_dsv & 2) && render->stencil.depth_plane == 0 && render->stencil.level == 0 &&
        render->stencil.slice == 0 && IsSameAttachmentSubresource(render->stencil.attachment, clear->attachment))
      render->stencil.store_action = DowngradeStoreActionOnClear(render->stencil.store_action);
  } else {
    for (unsigned i = 0; i < render->render_target_count; i++) {
      auto &color = render->colors[i];
      if (color.depth_plane == 0 && color.level == 0 && color.slice == 0 &&
          IsSameAttachmentSubresource(color.attachment, clear->attachment))
        color.store_action = DowngradeStoreActionOnClear(color.store_action);
    }
  }
}

/**
 * When an earlier Clear was absorbed into r1's WMTLoadActionClear before r0 was
 * visited, r0 sees r1 directly instead of the Clear. Downgrade r0's store action
 * for any attachment that r1 overwrites with a full-area WMTLoadActionClear.
 */
template <typename RenderData>
inline void
OptimizeRenderToRenderStoreActions(RenderData *r0, const RenderData *r1) {
  if (r0->render_target_array_length != r1->render_target_array_length)
    return;
  if (r1->render_target_width < r0->render_target_width || r1->render_target_height < r0->render_target_height)
    return;
  if (r1->depth.load_action == WMTLoadActionClear && !(r1->dsv_readonly_flags & 1) &&
      r0->depth.depth_plane == r1->depth.depth_plane && r0->depth.level == r1->depth.level &&
      r0->depth.slice == r1->depth.slice &&
      IsSameAttachmentSubresource(r0->depth.attachment, r1->depth.attachment)) {
    r0->depth.store_action = DowngradeStoreActionOnClear(r0->depth.store_action);
  }
  if (r1->stencil.load_action == WMTLoadActionClear && !(r1->dsv_readonly_flags & 2) &&
      r0->stencil.depth_plane == r1->stencil.depth_plane && r0->stencil.level == r1->stencil.level &&
      r0->stencil.slice == r1->stencil.slice &&
      IsSameAttachmentSubresource(r0->stencil.attachment, r1->stencil.attachment)) {
    r0->stencil.store_action = DowngradeStoreActionOnClear(r0->stencil.store_action);
  }
  for (unsigned i = 0; i < r0->render_target_count; i++) {
    auto &c0 = r0->colors[i];
    if (!c0.attachment)
      continue;
    for (unsigned k = 0; k < r1->render_target_count; k++) {
      const auto &c1 = r1->colors[k];
      if (c1.load_action == WMTLoadActionClear && c0.depth_plane == c1.depth_plane && c0.level == c1.level &&
          c0.slice == c1.slice && IsSameAttachmentSubresource(c0.attachment, c1.attachment)) {
        c0.store_action = DowngradeStoreActionOnClear(c0.store_action);
        break;
      }
    }
  }
}

} // namespace dxmt
