#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dxmt {

/**
 * \brief Marks bound slots matching a predicate as dirty inside a BindingSet.
 */
template <typename BindingSetT, typename Pred>
inline void
MarkMatchingBindingsDirty(BindingSetT &bindings, Pred &&matches) {
  for (const auto &[slot, entry] : bindings) {
    if (matches(entry)) {
      bindings.set_dirty(slot);
    }
  }
}

/**
 * \brief Marks dirty binding slots after Map(D3D11_MAP_WRITE_DISCARD).
 *
 * When optimize is true, only slots actually bound to `resource` are marked
 * dirty; otherwise falls back to marking all slots of each enabled stage/type.
 */
template <typename ContextStateT, typename ResourceT>
inline void
MarkResourceDirtyOnDiscard(
    ContextStateT &state, const ResourceT *resource, bool dirty_vb, bool dirty_cb, bool dirty_srv, bool optimize
) {
  if (!optimize) {
    if (dirty_vb) {
      state.InputAssembler.VertexBuffers.set_dirty();
    }
    if (dirty_cb) {
      for (auto &stage : state.ShaderStages) {
        stage.ConstantBuffers.set_dirty();
      }
    }
    if (dirty_srv) {
      for (auto &stage : state.ShaderStages) {
        stage.SRVs.set_dirty();
      }
    }
    return;
  }

  if (dirty_vb) {
    MarkMatchingBindingsDirty(state.InputAssembler.VertexBuffers, [resource](const auto &entry) {
      return entry.Buffer.ptr() == resource;
    });
  }
  if (dirty_cb || dirty_srv) {
    for (auto &stage : state.ShaderStages) {
      if (dirty_cb) {
        MarkMatchingBindingsDirty(stage.ConstantBuffers, [resource](const auto &entry) {
          return entry.Buffer.ptr() == resource;
        });
      }
      if (dirty_srv) {
        MarkMatchingBindingsDirty(stage.SRVs, [resource](const auto &entry) {
          return entry.SRV && entry.SRV->resourcePtr() == resource;
        });
      }
    }
  }
}

/**
 * \brief Returns true if IASetInputLayout can skip updating pipeline state.
 */
template <typename InputLayoutT>
inline bool
ShouldSkipInputLayoutUpdate(const InputLayoutT *current, const InputLayoutT *target, bool optimize) {
  return optimize && current == target;
}

/**
 * \brief Returns true if IASetIndexBuffer needs to rebind the index buffer.
 */
template <typename BufferT>
inline bool
ShouldEmitIndexBufferUpdate(const BufferT *current, const BufferT *target, bool optimize) {
  return !optimize || current != target;
}

/**
 * \brief Updates cached stride/offset on a retained vertex buffer binding.
 *
 * Returns true if a bindVertexBufferOffset command should be emitted.
 */
template <typename BindingSetT, typename EntryT, typename StrideT, typename OffsetT>
inline bool
UpdateVertexBufferBindingOffset(
    BindingSetT &vertex_buffers, size_t slot, EntryT &entry, const StrideT *stride, const OffsetT *offset, bool optimize
) {
  bool changed = false;
  if (stride && *stride != entry.Stride) {
    entry.Stride = *stride;
    changed = true;
  }
  if (offset && *offset != entry.Offset) {
    entry.Offset = *offset;
    changed = true;
  }
  if (changed) {
    vertex_buffers.set_dirty(slot);
  }
  return !optimize || changed;
}

/**
 * \brief Updates cached blend factor and returns true if dirty state must be set.
 */
inline bool
UpdateBlendFactor(float (&current)[4], const float *blend_factor, bool optimize) {
  float target[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  if (blend_factor) {
    std::memcpy(target, blend_factor, sizeof(target));
  }
  if (optimize && std::memcmp(current, target, sizeof(target)) == 0) {
    return false;
  }
  std::memcpy(current, target, sizeof(target));
  return true;
}

enum class DepthStencilDirtyAction {
  None,
  DepthStencilState,
  StencilRefOnly,
};

/**
 * \brief Evaluates what dirty flag OMSetDepthStencilState needs to set.
 */
template <typename DepthStencilStateT, typename StencilRefT>
inline DepthStencilDirtyAction
UpdateDepthStencilState(
    DepthStencilStateT *&current_state, StencilRefT &current_stencil_ref, DepthStencilStateT *target_state,
    StencilRefT target_stencil_ref, bool optimize
) {
  if (!optimize) {
    current_state = target_state;
    current_stencil_ref = target_stencil_ref;
    return DepthStencilDirtyAction::DepthStencilState;
  }
  bool state_changed = current_state != target_state;
  bool stencil_changed = current_stencil_ref != target_stencil_ref;
  if (!state_changed && !stencil_changed) {
    return DepthStencilDirtyAction::None;
  }
  current_state = target_state;
  current_stencil_ref = target_stencil_ref;
  return state_changed ? DepthStencilDirtyAction::DepthStencilState : DepthStencilDirtyAction::StencilRefOnly;
}

} // namespace dxmt
