/*
 * dxmt-native embedder API.
 *
 *  - dxmt_event_*: kqueue-backed Win32-style events whose dup_fd() view is
 *    a pipe fd that survives SCM_RIGHTS (see
 *    src/winemetal/unix/dxmt_native_event.c).
 *  - dxmt_shared_texture_handle: the POD that
 *    IDXGIResource::GetSharedHandle returns a pointer to and
 *    ID3D11Device::OpenSharedResource accepts (see
 *    src/d3d11/d3d11_texture_shared_native.cpp).
 */

#ifndef DXMT_NATIVE_H
#define DXMT_NATIVE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* == Win32-style events ==================================================== */

#define DXMT_WAIT_INFINITE UINT64_MAX

typedef enum dxmt_wait_status {
    DXMT_WAIT_SIGNALED = 0,
    DXMT_WAIT_TIMEOUT  = 1,
    DXMT_WAIT_FAILED   = -1, /* not an event handle */
} dxmt_wait_status;

/* Create a Win32-style event. Returns an opaque handle to pass wherever the
 * D3D API takes an event HANDLE (ID3D11Fence::SetEventOnCompletion). */
void* dxmt_event_create(int manual_reset, int initial_state);
void  dxmt_event_signal(void* handle);
void  dxmt_event_clear(void* handle);
void  dxmt_event_close(void* handle);
/* A NEW poll(2)-able fd mirroring the event's signaled state; survives
 * SCM_RIGHTS to another process. Caller closes it. */
int   dxmt_event_dup_fd(void* handle);
dxmt_wait_status dxmt_event_wait(void* handle, uint64_t timeout_ns);

/* == Cross-process shared textures ========================================= */

#define DXMT_SHARED_TEXTURE_MAGIC 0x58544D44u /* 'DMTX' */
#define DXMT_SHARED_HANDLE_VERSION 2u
#define DXMT_SHARED_HANDLE_VERSION_V3 3u
#define DXMT_SHARED_FLAG_IOSURFACE    (1u << 0)
#define DXMT_SHARED_FLAG_SHARED_EVENT (1u << 1)
#define DXMT_SHARED_FLAG_SHARED_TEXTURE_HANDLE (1u << 2)

typedef struct dxmt_shared_texture_handle {
    uint32_t magic;         /* DXMT_SHARED_TEXTURE_MAGIC */
    uint32_t version;       /* DXMT_SHARED_HANDLE_VERSION */
    int32_t  fd;            /* process-local; send via SCM_RIGHTS, then patch */
    uint32_t width, height;
    uint32_t dxgi_format;   /* DXGI_FORMAT */
    uint32_t mip_levels, array_size, sample_count;
    uint32_t bind_flags, misc_flags, cpu_access;
    uint64_t stride;        /* bytesPerRow, byte-exact for the consumer */
    uint64_t size;          /* logical stride*height (NOT page-padded) */
    uint64_t offset;        /* byte offset of the surface within `fd`; 0 for
                               a surface that owns its whole object, nonzero
                               for a surface placed in a shared heap (one
                               object backs the heap). Not necessarily
                               page-aligned. */
} dxmt_shared_texture_handle;

typedef struct dxmt_shared_texture_handle_v3 {
    dxmt_shared_texture_handle base;
    uint32_t iosurface_id;
    uint32_t iosurface_mach_port;
    uint32_t shared_event_mach_port;
    uint32_t flags;
} dxmt_shared_texture_handle_v3;

/* == Direct Metal / SHM embedder interop =================================== */

/* Return the IOSurfaceID backing an ID3D11Texture2D* (or 0 if not IOSurface-backed). */
uint32_t dxmt_texture_iosurface_id(void *texture);

/* Create a new Mach send right for the IOSurface backing an ID3D11Texture2D*
 * (caller owns the right and must mach_port_deallocate it), or 0. */
uint32_t dxmt_texture_create_iosurface_mach_port(void *texture);

/* Create a new Mach send right for the MTLSharedEvent backing an ID3D11Fence*
 * (caller owns the right and must mach_port_deallocate it), or 0. */
uint32_t dxmt_fence_create_shared_event_mach_port(void *fence);

/* Alias a persistent SHM fd slice directly into an ID3D11Buffer* without copies.
 * Returns S_OK (0) on success or a negative HRESULT on failure. */
int32_t dxmt_buffer_import_shm(void *device, void *resource, int fd, uint64_t offset, uint64_t size);

#ifdef __cplusplus
}
#endif

#endif /* DXMT_NATIVE_H */
