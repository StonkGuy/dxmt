#pragma once

#include "winemetal.h"
#include <type_traits>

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

template <typename AttViewRef, typename ContainerViewRef>
inline bool
IsAttachmentContainedInView(const AttViewRef &att, const ContainerViewRef &container) {
  if (!att || !container)
    return false;
  if constexpr (std::is_same_v<AttViewRef, ContainerViewRef>) {
    if (att == container)
      return true;
  }
  return att->allocation == container->allocation &&
         container->key.mip_start <= att->key.mip_start &&
         container->key.mip_end >= att->key.mip_end &&
         container->key.array_start <= att->key.array_start &&
         container->key.array_end >= att->key.array_end;
}

/**
 * When a Clear encoder immediately follows a Render encoder (with no intervening
 * encoder depending on the Render encoder's outputs), downgrade the store action
 * of any matching color/depth/stencil attachment to avoid writing dead tile data
 * (or storing MSAA samples in addition to resolving them).
 *
 * Read-only depth/stencil attachments are excluded because two consecutive
 * read-only passes do not fence-depend on each other.
 */
template <typename RenderData, typename ClearData>
inline void
OptimizeRenderToClearStoreActions(RenderData *render, const ClearData *clear) {
  if (render->render_target_array_length != clear->array_length)
    return;
  if (clear->clear_dsv) {
    if ((clear->clear_dsv & 1) && !(render->dsv_readonly_flags & 1) &&
        render->depth.depth_plane == 0 && render->depth.level == 0 &&
        render->depth.slice == 0 && IsSameAttachmentSubresource(render->depth.attachment, clear->attachment))
      render->depth.store_action = DowngradeStoreActionOnClear(render->depth.store_action);
    if ((clear->clear_dsv & 2) && !(render->dsv_readonly_flags & 2) &&
        render->stencil.depth_plane == 0 && render->stencil.level == 0 &&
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
  if (r1->depth.load_action == WMTLoadActionClear && !(r0->dsv_readonly_flags & 1) && !(r1->dsv_readonly_flags & 1) &&
      r0->depth.depth_plane == r1->depth.depth_plane && r0->depth.level == r1->depth.level &&
      r0->depth.slice == r1->depth.slice &&
      IsSameAttachmentSubresource(r0->depth.attachment, r1->depth.attachment)) {
    r0->depth.store_action = DowngradeStoreActionOnClear(r0->depth.store_action);
  }
  if (r1->stencil.load_action == WMTLoadActionClear && !(r0->dsv_readonly_flags & 2) && !(r1->dsv_readonly_flags & 2) &&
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

/**
 * When a DiscardView/DiscardResource follows a Render encoder (with no intervening
 * encoder depending on the Render encoder's outputs), downgrade the store action of
 * any attachment whose subresource range is covered by the discard.
 *
 * Read-only depth/stencil attachments are excluded because two consecutive
 * read-only passes do not fence-depend on each other.
 */
template <typename RenderData, typename DiscardData>
inline void
OptimizeRenderToDiscardStoreActions(RenderData *render, const DiscardData *discard) {
  if (!discard->attachment || !discard->discard_planes)
    return;
  if ((discard->discard_planes & 1) && !(render->dsv_readonly_flags & 1) &&
      (discard->full_resource ||
       (render->depth.depth_plane == 0 && render->depth.level == 0 && render->depth.slice == 0)) &&
      IsAttachmentContainedInView(render->depth.attachment, discard->attachment)) {
    render->depth.store_action = DowngradeStoreActionOnClear(render->depth.store_action);
  }
  if ((discard->discard_planes & 2) && !(render->dsv_readonly_flags & 2) &&
      (discard->full_resource ||
       (render->stencil.depth_plane == 0 && render->stencil.level == 0 && render->stencil.slice == 0)) &&
      IsAttachmentContainedInView(render->stencil.attachment, discard->attachment)) {
    render->stencil.store_action = DowngradeStoreActionOnClear(render->stencil.store_action);
  }
  if (discard->discard_planes & 1) {
    for (unsigned i = 0; i < render->render_target_count; i++) {
      auto &color = render->colors[i];
      if (!color.attachment)
        continue;
      if ((discard->full_resource || (color.depth_plane == 0 && color.level == 0 && color.slice == 0)) &&
          IsAttachmentContainedInView(color.attachment, discard->attachment)) {
        color.store_action = DowngradeStoreActionOnClear(color.store_action);
      }
    }
  }
}

/**
 * When a DiscardView/DiscardResource follows a Clear encoder covering the
 * discarded subresource and planes, clear the redundant Clear planes and return
 * true when the entire Clear encoder has been superseded.
 */
template <typename ClearData, typename DiscardData>
inline bool
OptimizeClearToDiscard(ClearData *clear, const DiscardData *discard) {
  if (!discard->attachment || !discard->discard_planes || !clear->attachment)
    return false;
  if (!IsAttachmentContainedInView(clear->attachment, discard->attachment))
    return false;
  if (clear->clear_dsv) {
    clear->clear_dsv &= ~discard->discard_planes;
    if (clear->clear_dsv == 0) {
      clear->attachment = nullptr;
      return true;
    }
    return false;
  }
  if (discard->discard_planes & 1) {
    clear->attachment = nullptr;
    return true;
  }
  return false;
}

/**
 * Folds a Clear depth/stencil encoder into a subsequent Render encoder only when
 * every cleared plane in `clear->clear_dsv` matches a writable DSV plane.
 * Read-only planes are never folded (they use WMTStoreActionDontCare), and a
 * combined `clear_dsv == 3` clear is never partially folded so `clear->fence_update`
 * is never dropped.
 */
template <typename ClearData, typename RenderData, typename DepthMatchFn, typename StencilMatchFn>
inline bool
TryFoldClearDepthStencilIntoRender(
    ClearData *clear, RenderData *render, DepthMatchFn &&match_depth, StencilMatchFn &&match_stencil
) {
  if (!clear->clear_dsv || render->render_target_array_length != clear->array_length)
    return false;

  const bool need_depth = (clear->clear_dsv & 1) != 0;
  const bool need_stencil = (clear->clear_dsv & 2) != 0;

  auto *depth_attachment =
      (need_depth && !(render->dsv_readonly_flags & 1)) ? match_depth(clear, render) : nullptr;
  auto *stencil_attachment =
      (need_stencil && !(render->dsv_readonly_flags & 2)) ? match_stencil(clear, render) : nullptr;

  if ((need_depth && !depth_attachment) || (need_stencil && !stencil_attachment))
    return false;

  if (depth_attachment) {
    if (depth_attachment->load_action == WMTLoadActionLoad) {
      depth_attachment->clear_depth = clear->depth_stencil.first;
      depth_attachment->load_action = WMTLoadActionClear;
    }
    depth_attachment->store_action = WMTStoreActionStore;
    render->depth_written = true;
    clear->clear_dsv &= ~1;
  }
  if (stencil_attachment) {
    if (stencil_attachment->load_action == WMTLoadActionLoad) {
      stencil_attachment->clear_stencil = clear->depth_stencil.second;
      stencil_attachment->load_action = WMTLoadActionClear;
    }
    stencil_attachment->store_action = WMTStoreActionStore;
    render->stencil_written = true;
    clear->clear_dsv &= ~2;
  }
  return clear->clear_dsv == 0;
}

template <typename ClearData, typename RenderData>
inline bool
TryFoldClearDepthStencilIntoRender(ClearData *clear, RenderData *render) {
  return TryFoldClearDepthStencilIntoRender(
      clear, render,
      [](ClearData *c, RenderData *r) {
        return (!(r->dsv_readonly_flags & 1) && r->depth.attachment == c->attachment) ? &r->depth : nullptr;
      },
      [](ClearData *c, RenderData *r) {
        return (!(r->dsv_readonly_flags & 2) && r->stencil.attachment == c->attachment) ? &r->stencil : nullptr;
      }
  );
}

/**
 * Safely applies OptimizeClearToDiscard between encoders[clear_idx] and
 * encoders[discard_idx] while preserving Metal fence invariants (including
 * FenceLocalityCheck's WEAK_FENCE_MASK 64-encoder lookback).
 *
 * - Partial DSV discard: Clear stays live and keeps its own fences.
 * - Full Clear elimination: transfers clear's fence_wait / fence_update onto
 *   a surviving fence-capable carrier encoder in the same command buffer
 *   (earliest carrier after clear_idx, or latest carrier before clear_idx whose
 *   fence_update already satisfies clear->fence_wait). If no carrier exists,
 *   keeps Clear intact so no fence update is ever dropped.
 *
 * Returns true iff the Clear encoder was fully eliminated (caller must mark
 * it Null and destroy it).
 */
template <
    typename EncoderBase, typename ClearData, typename DiscardData, typename RenderData,
    typename IsNullFn, typename IsDiscardFn, typename IsFenceCarrierFn, typename IsBarrierFn, typename IsRenderFn>
inline bool
TryEliminateClearWithDiscard(
    EncoderBase **encoders, unsigned encoder_count, unsigned clear_idx, unsigned discard_idx,
    IsNullFn &&is_null, IsDiscardFn &&is_discard, IsFenceCarrierFn &&is_fence_carrier,
    IsBarrierFn &&is_barrier, IsRenderFn &&is_render
) {
  auto *clear = static_cast<ClearData *>(encoders[clear_idx]);
  const auto *discard = static_cast<const DiscardData *>(encoders[discard_idx]);
  if (!discard->attachment || !discard->discard_planes || !clear->attachment)
    return false;
  if (!IsAttachmentContainedInView(clear->attachment, discard->attachment))
    return false;

  if (clear->clear_dsv) {
    unsigned remaining = clear->clear_dsv & ~discard->discard_planes;
    if (remaining == clear->clear_dsv)
      return false;
    if (remaining != 0) {
      // Partial DSV discard: Clear still runs and signals its own fences.
      return OptimizeClearToDiscard(clear, discard);
    }
  } else if ((discard->discard_planes & 1) == 0) {
    return false;
  }

  // Full Clear elimination: find a surviving fence-capable carrier encoder.
  // 1. Prefer earliest surviving carrier after clear_idx (before any event/timestamp barrier).
  EncoderBase *carrier = nullptr;
  for (unsigned k = clear_idx + 1; k < encoder_count; ++k) {
    EncoderBase *cand = encoders[k];
    if (is_null(cand) || is_discard(cand))
      continue;
    if (is_barrier(cand))
      break;
    if (is_fence_carrier(cand)) {
      carrier = cand;
      break;
    }
    break;
  }
  if (carrier) {
    if (is_render(carrier)) {
      auto *r = static_cast<RenderData *>(carrier);
      if (r->fence_wait_vertex.intersectedWith(clear->fence_update)) {
        r->fence_wait_vertex.merge(clear->fence_wait);
        r->fence_wait_vertex.subtract(clear->fence_update);
      }
    }
    carrier->fence_wait.merge(clear->fence_wait);
    carrier->fence_wait.subtract(clear->fence_update);
    carrier->fence_update.merge(clear->fence_update);
    return OptimizeClearToDiscard(clear, discard);
  }

  // 2. Fallback: latest surviving carrier before clear_idx (after any event/timestamp barrier),
  //    valid when clear->fence_wait is empty or already satisfied by carrier's fence_update.
  for (unsigned k = clear_idx; k > 0; --k) {
    EncoderBase *cand = encoders[k - 1];
    if (is_null(cand) || is_discard(cand))
      continue;
    if (is_barrier(cand))
      break;
    if (is_fence_carrier(cand)) {
      auto carrier_updates = cand->fence_update;
      if (is_render(cand)) {
        carrier_updates.merge(static_cast<RenderData *>(cand)->fence_update_vertex);
      }
      if (clear->fence_wait.empty() || carrier_updates.contains(clear->fence_wait)) {
        cand->fence_update.merge(clear->fence_update);
        return OptimizeClearToDiscard(clear, discard);
      }
    }
    break;
  }

  // No carrier available in this command buffer; keep Clear so fence_update is never dropped.
  return false;
}

} // namespace dxmt
