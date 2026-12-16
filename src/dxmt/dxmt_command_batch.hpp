#pragma once

#include "winemetal.h"
#include <cassert>
#include <cstddef>

namespace dxmt {

/**
 * Chains prologue and epilogue wmtcmd_* entries around an encoder's body list
 * so an encoder pass is submitted in a single encodeCommands() call instead of
 * one call per fence/buffer setup command.
 */
template <typename NopCmd, typename AllocFn>
class CommandListBatch {
public:
  explicit CommandListBatch(AllocFn &alloc) : alloc_(alloc) {
    head_.type = {};
    head_.next.set(nullptr);
    tail_ = reinterpret_cast<wmtcmd_base *>(&head_);
  }

  template <typename Cmd>
  Cmd &
  append() {
    auto *storage = reinterpret_cast<Cmd *>(alloc_(sizeof(Cmd), alignof(Cmd)));
    storage->next.set(nullptr);
    tail_->next.set(storage);
    tail_ = reinterpret_cast<wmtcmd_base *>(storage);
    return *storage;
  }

  void
  splice(NopCmd &body_head, wmtcmd_base *body_tail) {
    if (reinterpret_cast<void *>(body_tail) == &body_head)
      return;
    assert(body_head.next.get() != nullptr);
    tail_->next.set(body_head.next.get());
    tail_ = body_tail;
  }

  bool
  empty() const {
    return tail_ == reinterpret_cast<const wmtcmd_base *>(&head_);
  }

  const NopCmd *
  head() const {
    return &head_;
  }

private:
  AllocFn &alloc_;
  NopCmd head_{};
  wmtcmd_base *tail_;
};

/**
 * Merges a former render encoder's command list ahead of a latter render
 * encoder's command list while maintaining latter's cmd_tail invariant even
 * when latter had no commands of its own.
 */
template <typename NopCmd>
inline void
PrependCommandList(NopCmd &former_head, wmtcmd_base *&former_tail, NopCmd &latter_head,
                   wmtcmd_base *&latter_tail) {
  if (reinterpret_cast<void *>(former_tail) == &former_head)
    return;
  if (reinterpret_cast<void *>(latter_tail) == &latter_head)
    latter_tail = former_tail;
  former_tail->next.set(latter_head.next.get());
  latter_head.next.set(former_head.next.get());
  former_head.next.set(nullptr);
  former_tail = reinterpret_cast<wmtcmd_base *>(&former_head);
}

} // namespace dxmt
