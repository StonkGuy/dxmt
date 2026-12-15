#pragma once

#include "Metal.hpp"
#include "com/com_pointer.hpp"
#include "d3d11_3.h"
#include "d3d11_interfaces.hpp"

namespace dxmt {

/**
 * Shared QueryInterface and IMTLD3D11ExportableFence implementation for fence COM objects.
 *
 * `Base` must inherit both `ID3D11Fence` (exposing `event` as a `WMT::Reference<WMT::SharedEvent>`)
 * and `IMTLD3D11ExportableFence`, and implement `AddRef()` and `Release()`.
 */
template <typename Base>
class MTLD3D11ExportableFenceMixin : public Base {
public:
  using Base::Base;

  HRESULT STDMETHODCALLTYPE
  QueryInterface(REFIID riid, void **ppvObject) final {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D11DeviceChild) || riid == __uuidof(ID3D11Fence)) {
      *ppvObject = ref_and_cast<ID3D11Fence>(this);
      return S_OK;
    }

    if (riid == __uuidof(IMTLD3D11ExportableFence)) {
      *ppvObject = ref_and_cast<IMTLD3D11ExportableFence>(this);
      return S_OK;
    }

    onUnknownInterface(riid);
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE
  GetMetalSharedEvent(UINT64 *pSharedEvent) final {
    if (!pSharedEvent)
      return E_POINTER;
    *pSharedEvent = 0;
    if (!this->event)
      return E_FAIL;
    *pSharedEvent = this->event.handle;
    return S_OK;
  }

protected:
  virtual void
  onUnknownInterface(REFIID) {}
};

} // namespace dxmt
