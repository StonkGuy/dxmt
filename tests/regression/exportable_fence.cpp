#include "../../src/d3d11/d3d11_fence_export.hpp"
#include "com/com_object.hpp"
#include "winemetal_thunks.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <type_traits>
#include <unordered_map>
#include <utility>

static std::unordered_map<obj_handle_t, unsigned> g_shared_event_refs;

extern "C" void
NSObject_retain(obj_handle_t handle) {
  if (!handle)
    return;
  auto it = g_shared_event_refs.find(handle);
  assert(it != g_shared_event_refs.end());
  ++it->second;
}

extern "C" void
NSObject_release(obj_handle_t handle) {
  if (!handle)
    return;
  auto it = g_shared_event_refs.find(handle);
  assert(it != g_shared_event_refs.end() && it->second > 0);
  if (--it->second == 0)
    g_shared_event_refs.erase(it);
}

static WMT::Reference<WMT::SharedEvent>
make_shared_event(obj_handle_t handle) {
  if (handle) {
    auto [it, inserted] = g_shared_event_refs.emplace(handle, 1u);
    assert(inserted);
  }
  return WMT::Reference<WMT::SharedEvent>(handle);
}

namespace {

struct TestFenceBase : public ID3D11Fence {
  WMT::Reference<WMT::SharedEvent> event;
};

class TestFenceImpl final
    : public dxmt::MTLD3D11ExportableFenceMixin<dxmt::ComObject<TestFenceBase, IMTLD3D11ExportableFence>> {
public:
  unsigned unknown_queries = 0;

  explicit TestFenceImpl(WMT::Reference<WMT::SharedEvent> shared_event) {
    this->event = std::move(shared_event);
  }

  void STDMETHODCALLTYPE
  GetDevice(ID3D11Device **ppDevice) final {
    if (ppDevice)
      *ppDevice = nullptr;
  }

  HRESULT STDMETHODCALLTYPE
  GetPrivateData(REFGUID, UINT *, void *) final {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE
  SetPrivateData(REFGUID, UINT, const void *) final {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE
  SetPrivateDataInterface(REFGUID, const IUnknown *) final {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE
  CreateSharedHandle(const SECURITY_ATTRIBUTES *, DWORD, const WCHAR *, HANDLE *pHandle) final {
    if (pHandle)
      *pHandle = nullptr;
    return E_NOTIMPL;
  }

  UINT64 STDMETHODCALLTYPE
  GetCompletedValue() final {
    return 0;
  }

  HRESULT STDMETHODCALLTYPE
  SetEventOnCompletion(UINT64, HANDLE) final {
    return E_NOTIMPL;
  }

protected:
  void
  onUnknownInterface(REFIID) final {
    ++unknown_queries;
  }
};

void
test_vr_submit_abi() {
  static_assert(sizeof(obj_handle_t) == 8);
  static_assert(sizeof(WMTVREye) == 32);
  static_assert(alignof(WMTVREye) == 8);
  static_assert(offsetof(WMTVREye, texture) == 0);
  static_assert(offsetof(WMTVREye, x) == 8);
  static_assert(offsetof(WMTVREye, y) == 12);
  static_assert(offsetof(WMTVREye, w) == 16);
  static_assert(offsetof(WMTVREye, h) == 20);
  static_assert(offsetof(WMTVREye, flags) == 24);
  static_assert(offsetof(WMTVREye, slice) == 28);

  // V1 ABI prefix (184 bytes) must remain binary-identical.
  static_assert(offsetof(WMTVRSubmitInfo, frame_id) == 0);
  static_assert(offsetof(WMTVRSubmitInfo, display_time) == 8);
  static_assert(offsetof(WMTVRSubmitInfo, eye) == 16);
  static_assert(offsetof(WMTVRSubmitInfo, pose) == 80);
  static_assert(offsetof(WMTVRSubmitInfo, fov) == 136);
  static_assert(offsetof(WMTVRSubmitInfo, wait_event) == 168);
  static_assert(offsetof(WMTVRSubmitInfo, wait_value) == 176);

  // Appended copy-done signaling suffix (40 bytes -> total 224 bytes, zero padding).
  static_assert(offsetof(WMTVRSubmitInfo, signal_event) == 184);
  static_assert(offsetof(WMTVRSubmitInfo, signal_value) == 200);
  static_assert(offsetof(WMTVRSubmitInfo, flags) == 216);
  static_assert(offsetof(WMTVRSubmitInfo, reserved) == 220);
  static_assert(sizeof(WMTVRSubmitInfo) == 224);
  static_assert(alignof(WMTVRSubmitInfo) == 8);

  static_assert(sizeof(unixcall_wmtvr_submit) == sizeof(WMTVRSubmitInfo));
  static_assert(offsetof(unixcall_wmtvr_submit, info) == 0);

  static_assert(WMTVR_EYE_FLIP_Y == 1u);
  static_assert(WMTVR_EYE_SRGB == 2u);
  static_assert(WMTVR_SUBMIT_SIGNAL_ONLY == 1u);

  // V1 aggregate initialization leaves all new signal fields zeroed.
  WMTVRSubmitInfo v1_compat{};
  v1_compat.frame_id = 42;
  v1_compat.wait_event = 0x1001ULL;
  v1_compat.wait_value = 7;
  assert(v1_compat.signal_event[0] == 0 && v1_compat.signal_event[1] == 0);
  assert(v1_compat.signal_value[0] == 0 && v1_compat.signal_value[1] == 0);
  assert(v1_compat.flags == 0 && v1_compat.reserved == 0);

  // Signal-only submission fields carry independent per-eye events and values.
  WMTVRSubmitInfo signal_only{};
  signal_only.frame_id = 99;
  signal_only.signal_event[0] = 0xaaaa000000000001ULL;
  signal_only.signal_event[1] = 0xbbbb000000000002ULL;
  signal_only.signal_value[0] = 11;
  signal_only.signal_value[1] = 12;
  signal_only.flags = WMTVR_SUBMIT_SIGNAL_ONLY;
  assert((signal_only.flags & WMTVR_SUBMIT_SIGNAL_ONLY) == WMTVR_SUBMIT_SIGNAL_ONLY);
  assert(signal_only.signal_event[0] != signal_only.signal_event[1]);
  assert(signal_only.signal_value[0] == 11 && signal_only.signal_value[1] == 12);
}

void
test_exportable_fence_interface() {
  static_assert(std::is_base_of_v<IUnknown, IMTLD3D11ExportableFence>);
  static_assert(std::is_same_v<
                decltype(&IMTLD3D11ExportableFence::GetMetalSharedEvent),
                HRESULT (STDMETHODCALLTYPE IMTLD3D11ExportableFence::*)(UINT64 *)>);

  const GUID zero_guid{};
  assert(__uuidof(IMTLD3D11ExportableFence) != zero_guid);
#ifndef __MINGW32__
  assert(__uuidof(IMTLD3D11ExportableFence) == IID_IMTLD3D11ExportableFence);
#endif
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(IUnknown));
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(ID3D11DeviceChild));
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(ID3D11Fence));
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(IMTLD3D11ExportableTexture));
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(IMTLD3D11DeviceExt));
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(IMTLD3D11ContextExt));
  assert(__uuidof(IMTLD3D11ExportableFence) != __uuidof(IMTLD3D11ContextExt1));
}

void
test_fence_com_and_guards() {
  constexpr obj_handle_t kEventHandle = 0x123456789abcdef0ULL;

  // 1. Valid shared event: exercise production MTLD3D11ExportableFenceMixin QueryInterface and GetMetalSharedEvent.
  {
    auto *impl = new TestFenceImpl(make_shared_event(kEventHandle));
    dxmt::Com<ID3D11Fence> fence(static_cast<ID3D11Fence *>(impl));
    assert(g_shared_event_refs.at(kEventHandle) == 1);

    assert(fence->QueryInterface(__uuidof(IMTLD3D11ExportableFence), nullptr) == E_POINTER);
    assert(impl->unknown_queries == 0);

    void *sentinel = reinterpret_cast<void *>(0x1);
    assert(fence->QueryInterface(__uuidof(IMTLD3D11ExportableTexture), &sentinel) == E_NOINTERFACE);
    assert(sentinel == nullptr);
    assert(impl->unknown_queries == 1);

    dxmt::Com<IMTLD3D11ExportableFence> exportable;
    assert(fence->QueryInterface(IID_PPV_ARGS(&exportable)) == S_OK);
    assert(exportable != nullptr);
    assert(static_cast<void *>(exportable.ptr()) != static_cast<void *>(fence.ptr()));
    assert(exportable->QueryInterface(__uuidof(IMTLD3D11ExportableFence), nullptr) == E_POINTER);

    // Self-QI on IMTLD3D11ExportableFence with a non-null out-pointer.
    dxmt::Com<IMTLD3D11ExportableFence> exp_from_exp;
    assert(exportable->QueryInterface(__uuidof(IMTLD3D11ExportableFence), reinterpret_cast<void **>(&exp_from_exp)) ==
           S_OK);
    assert(exp_from_exp.ptr() == exportable.ptr());
    exp_from_exp = nullptr;

    // COM identity invariant: IUnknown from both interfaces must resolve to the same pointer.
    dxmt::Com<IUnknown> unk_from_fence;
    dxmt::Com<IUnknown> unk_from_exportable;
    assert(fence->QueryInterface(IID_PPV_ARGS(&unk_from_fence)) == S_OK);
    assert(exportable->QueryInterface(IID_PPV_ARGS(&unk_from_exportable)) == S_OK);
    assert(unk_from_fence.ptr() == unk_from_exportable.ptr());

    // Cross-QI from IMTLD3D11ExportableFence to ID3D11DeviceChild and ID3D11Fence.
    dxmt::Com<ID3D11DeviceChild> child_from_exportable;
    assert(exportable->QueryInterface(__uuidof(ID3D11DeviceChild), reinterpret_cast<void **>(&child_from_exportable)) ==
           S_OK);
    assert(child_from_exportable.ptr() == static_cast<ID3D11DeviceChild *>(fence.ptr()));
    dxmt::Com<ID3D11Fence> roundtrip = exportable.as<ID3D11Fence>();
    assert(roundtrip.ptr() == fence.ptr());
    child_from_exportable = nullptr;
    roundtrip = nullptr;
    unk_from_fence = nullptr;
    unk_from_exportable = nullptr;

    // Unknown QI through the IMTLD3D11ExportableFence vtable.
    sentinel = reinterpret_cast<void *>(0x1);
    assert(exportable->QueryInterface(__uuidof(IMTLD3D11ExportableTexture), &sentinel) == E_NOINTERFACE);
    assert(sentinel == nullptr);
    assert(impl->unknown_queries == 2);

    assert(exportable->GetMetalSharedEvent(nullptr) == E_POINTER);

    UINT64 exported_handle = 0;
    assert(exportable->GetMetalSharedEvent(&exported_handle) == S_OK);
    assert(exported_handle == kEventHandle);

    // Releasing ID3D11Fence keeps the object and shared event alive while IMTLD3D11ExportableFence is held.
    fence = nullptr;
    assert(g_shared_event_refs.at(kEventHandle) == 1);
    exported_handle = 0;
    assert(exportable->GetMetalSharedEvent(&exported_handle) == S_OK);
    assert(exported_handle == kEventHandle);
  }
  assert(g_shared_event_refs.empty());

  // 2. CreateFence/OpenSharedFence flow: Com(new Impl) -> QI(IMTLD3D11ExportableFence) -> drop Com -> caller Release.
  {
    void *raw = nullptr;
    {
      dxmt::Com<TestFenceImpl> created = new TestFenceImpl(make_shared_event(kEventHandle));
      assert(created->QueryInterface(__uuidof(IMTLD3D11ExportableFence), &raw) == S_OK);
      assert(raw != nullptr);
    }
    assert(g_shared_event_refs.at(kEventHandle) == 1);
    auto *exportable = static_cast<IMTLD3D11ExportableFence *>(raw);
    UINT64 exported_handle = 0;
    assert(exportable->GetMetalSharedEvent(&exported_handle) == S_OK);
    assert(exported_handle == kEventHandle);
    assert(exportable->Release() == 0);
  }
  assert(g_shared_event_refs.empty());

  // 3. Null shared event: E_POINTER on null out-ptr, E_FAIL + zeroed output on missing underlying event.
  {
    dxmt::Com<IMTLD3D11ExportableFence> exportable(
        static_cast<IMTLD3D11ExportableFence *>(new TestFenceImpl(make_shared_event(NULL_OBJECT_HANDLE))));
    assert(exportable->GetMetalSharedEvent(nullptr) == E_POINTER);

    UINT64 exported_handle = 0xfeedfacecafebeefULL;
    assert(exportable->GetMetalSharedEvent(&exported_handle) == E_FAIL);
    assert(exported_handle == 0);
  }
  assert(g_shared_event_refs.empty());
}

} // namespace

int
main() {
  test_vr_submit_abi();
  test_exportable_fence_interface();
  test_fence_com_and_guards();
  std::puts("exportable-fence: ok");
  return 0;
}
