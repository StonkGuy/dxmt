// Assigning the pointer a Com already holds, while it holds the last reference, keeps the object alive.
#include "com/com_pointer.hpp"
#include <cstdio>

struct Object {
  int refs = 0;
  bool destroyed = false;
  void AddRef() { ++refs; }
  void Release() { destroyed |= --refs == 0; }
  void AddRefPrivate() { AddRef(); }
  void ReleasePrivate() { Release(); }
};

template <bool Public>
static bool
check() {
  Object a, b;
  dxmt::Com<Object, Public> held = &a;
  held = held.ptr();
  bool ok = !a.destroyed && a.refs == 1;
  held = &b;
  ok &= a.destroyed && a.refs == 0 && b.refs == 1;
  held = static_cast<Object *>(nullptr);
  return ok && b.destroyed && held.ptr() == nullptr;
}

int
main() {
  if (check<true>() && check<false>())
    return 0;
  std::puts("Com released the object it was assigned");
  return 1;
}
