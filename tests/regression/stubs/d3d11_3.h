#pragma once

#include "d3d11.h"

DEFINE_GUID(IID_ID3D11Fence, 0xaffde9d1, 0x1df7, 0x4bb7, 0x8a, 0x34, 0x0f, 0x46, 0x25, 0x1d, 0xab, 0x80)
struct ID3D11Fence : public ID3D11DeviceChild {
  virtual HRESULT STDMETHODCALLTYPE CreateSharedHandle(
      const SECURITY_ATTRIBUTES *pAttributes, DWORD Access, const WCHAR *Name, HANDLE *pHandle
  ) = 0;
  virtual UINT64 STDMETHODCALLTYPE GetCompletedValue() = 0;
  virtual HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64 Value, HANDLE Event) = 0;
};
DECLARE_UUIDOF_HELPER(ID3D11Fence, 0xaffde9d1, 0x1df7, 0x4bb7, 0x8a, 0x34, 0x0f, 0x46, 0x25, 0x1d, 0xab, 0x80)
