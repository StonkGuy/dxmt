#pragma once
#include <concepts>
#include <functional>
#include <type_traits>

namespace dxmt {

template <typename F, typename context>
concept CommandWithContext = requires(F f, context &ctx) {
  { f(ctx) } -> std::same_as<void>;
};

namespace impl {
template <typename context> class CommandBase {
public:
  virtual void invoke(context &) = 0;
  virtual ~CommandBase() noexcept = default;
  CommandBase<context> *next = nullptr;
};

template <typename context> class NonTrivialCommandBase : public CommandBase<context> {
public:
  ~NonTrivialCommandBase() noexcept override = default;
  NonTrivialCommandBase<context> *next_dtor = nullptr;
};

template <typename context, typename F>
using LambdaCommandBase =
    std::conditional_t<std::is_trivially_destructible_v<F>, CommandBase<context>, NonTrivialCommandBase<context>>;

template <typename context, typename F> class LambdaCommand final : public LambdaCommandBase<context, F> {
public:
  void
  invoke(context &ctx) final {
    std::invoke(func, ctx);
  };
  ~LambdaCommand() noexcept final = default;
  LambdaCommand(F &&ff) : LambdaCommandBase<context, F>(), func(std::forward<F>(ff)) {}
  LambdaCommand(const LambdaCommand &copy) = delete;
  LambdaCommand &operator=(const LambdaCommand &copy_assign) = delete;

private:
  F func;
};

template <typename context> class EmptyCommand final : public CommandBase<context> {
public:
  void invoke(context &ctx) final{/* nop */};
  ~EmptyCommand() noexcept = default;
};

template <typename value_t> struct LinkedListNode {
  value_t value;
  LinkedListNode *next;
};

} // namespace impl

template <typename Context> class CommandList {

  impl::EmptyCommand<Context> empty;
  impl::CommandBase<Context> *list_end;
  impl::NonTrivialCommandBase<Context> *dtor_head_ = nullptr;
  impl::NonTrivialCommandBase<Context> *dtor_tail_ = nullptr;

public:
  CommandList() : list_end(&empty) {
    empty.next = nullptr;
  }
  ~CommandList() {
    reset();
  }

  void
  reset() {
    impl::NonTrivialCommandBase<Context> *cur = dtor_head_;
    while (cur) {
      auto next = cur->next_dtor;
      cur->~NonTrivialCommandBase<Context>(); // call destructor
      cur = next;
    }
    dtor_head_ = nullptr;
    dtor_tail_ = nullptr;
    empty.next = nullptr;
    list_end = &empty;
  }

  CommandList(const CommandList &copy) = delete;
  CommandList(CommandList &&move)
      : list_end(move.empty.next ? move.list_end : &empty),
        dtor_head_(move.dtor_head_),
        dtor_tail_(move.dtor_tail_) {
    empty.next = move.empty.next;
    move.empty.next = nullptr;
    move.list_end = &move.empty;
    move.dtor_head_ = nullptr;
    move.dtor_tail_ = nullptr;
  }

  CommandList& operator=(CommandList&& move) {
    if (this == &move)
      return *this;
    this->reset();
    empty.next = move.empty.next;
    list_end = move.empty.next ? move.list_end : &empty;
    dtor_head_ = move.dtor_head_;
    dtor_tail_ = move.dtor_tail_;
    move.empty.next = nullptr;
    move.list_end = &move.empty;
    move.dtor_head_ = nullptr;
    move.dtor_tail_ = nullptr;
    return *this;
  }

  template <CommandWithContext<Context> Fn>
  constexpr unsigned
  calculateCommandSize() {
    using command_t = impl::LambdaCommand<Context, Fn>;
    return sizeof(command_t);
  }

  template <CommandWithContext<Context> Fn>
  unsigned
  emit(Fn &&cmd, void *buffer) {
    if (!buffer)
      return 0;
    using command_t = impl::LambdaCommand<Context, Fn>;
    auto cmd_h = new (buffer) command_t(std::forward<Fn>(cmd));
    list_end->next = cmd_h;
    list_end = cmd_h;
    if constexpr (!std::is_trivially_destructible_v<Fn>) {
      cmd_h->next_dtor = nullptr;
      if (dtor_tail_) {
        dtor_tail_->next_dtor = cmd_h;
      } else {
        dtor_head_ = cmd_h;
      }
      dtor_tail_ = cmd_h;
    }
    return sizeof(command_t);
  }

  void append(CommandList &&list) {
    if (this == &list)
      return;
    if (list.empty.next) {
      list_end->next = list.empty.next;
      list_end = list.list_end;
      list.empty.next = nullptr;
      list.list_end = &list.empty;
    }
    if (list.dtor_head_) {
      if (dtor_tail_) {
        dtor_tail_->next_dtor = list.dtor_head_;
      } else {
        dtor_head_ = list.dtor_head_;
      }
      dtor_tail_ = list.dtor_tail_;
      list.dtor_head_ = nullptr;
      list.dtor_tail_ = nullptr;
    }
  }

  void
  execute(Context &context) {
    impl::CommandBase<Context> *cur = &empty;
    while (cur) {
      cur->invoke(context);
      cur = cur->next;
    }
  };
};

}; // namespace dxmt
