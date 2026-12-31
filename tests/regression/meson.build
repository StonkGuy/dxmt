project('dxmt-regression', 'cpp', default_options: ['cpp_std=c++20', 'warning_level=2'])

fs = import('fs')
inc = include_directories('../../src/util', '../../src/winemetal',
                          '../../include/native/windows', '../../include/native/directx')
threads = dependency('threads')
test('scheduler-lifetime', executable('scheduler-lifetime', 'scheduler_lifetime.cpp',
     include_directories: inc, dependencies: threads), timeout: 30)
test('reference-ownership', executable('reference-ownership', 'reference_ownership.cpp',
     include_directories: inc))
test('shader-bitcode-cleanup', executable('shader-bitcode-cleanup', 'shader_bitcode_cleanup.cpp',
     include_directories: [inc, include_directories('../../src/airconv')]))
test('packed-variant-list', executable('packed-variant-list', 'packed_variant_list.cpp',
     include_directories: include_directories('../../src/airconv')))
test('command-buffer-finish', executable('command-buffer-finish', 'command_buffer_finish.cpp',
     include_directories: inc))
test('airconv-cache-version', executable('airconv-cache-version', 'airconv_cache_version.cpp',
     include_directories: [inc, include_directories('../../src/airconv')]))
test('scheduler-thread-limit', executable('scheduler-thread-limit', 'scheduler_thread_limit.cpp',
     include_directories: inc, dependencies: threads), timeout: 30)
test('event-seq-mirror', executable('event-seq-mirror', 'event_seq_mirror.cpp',
     include_directories: inc))
test('event-query-rescue', executable('event-query-rescue', 'event_query_rescue.cpp',
     include_directories: inc),
     args: [meson.current_source_dir() / '../../src/d3d11/d3d11_context_imm.cpp'])
test('linear-alignment-cache', executable('linear-alignment-cache', 'linear_alignment_cache.cpp',
     include_directories: inc))
test('present-blit', executable('present-blit', 'present_blit.cpp', include_directories: inc),
     args: [meson.current_source_dir() / '../../src/dxmt/dxmt_presenter.cpp'])
test('buffer-pool', executable('buffer-pool', 'buffer_pool.cpp', include_directories: inc))
test('residency-set-batch', executable('residency-set-batch', 'residency_set_batch.cpp',
     include_directories: [inc, include_directories('../../include')]))
test('encoder-command-batch', executable('encoder-command-batch', 'encoder_command_batch.cpp',
     include_directories: inc))
test('render-pass-store-action', executable('render-pass-store-action', 'render_pass_store_action.cpp',
     include_directories: inc))
test('discard-view-opt', executable('discard-view-opt', 'discard_view_opt.cpp',
     include_directories: inc))
test('presenter-display-cache', executable('presenter-display-cache', 'presenter_display_cache.cpp',
     include_directories: inc))
test('pipeline-prewarm-catalog', executable('pipeline-prewarm-catalog', 'pipeline_prewarm_catalog.cpp',
     include_directories: inc, dependencies: threads), timeout: 30)
test('pixel-format-view-defer', executable('pixel-format-view-defer', 'pixel_format_view_defer.cpp',
     include_directories: inc))
exportable_fence_inc = [inc]
if not fs.is_file(meson.current_source_dir() / '../../include/native/directx/d3d11.h')
  exportable_fence_inc += [include_directories('stubs')]
endif
test('exportable-fence', executable('exportable-fence', 'exportable_fence.cpp',
     include_directories: exportable_fence_inc))
test('airconv-sha256-sig', executable('airconv-sha256-sig', 'airconv_sha256_sig.cpp',
     include_directories: [exportable_fence_inc, include_directories('../../src/airconv'), include_directories('../../libs/DXBCParser')]))
test('context-state-dirty', executable('context-state-dirty', 'context_state_dirty.cpp',
     include_directories: inc))
test('linear-texture-buffer-pool', executable('linear-texture-buffer-pool',
     'linear_texture_buffer_pool.cpp', '../../src/dxmt/dxmt_texture.cpp', '../../src/dxmt/dxmt_allocation.cpp',
     include_directories: [inc, include_directories('../../include')]))
test('uav-binding-dirty', executable('uav-binding-dirty',
     'uav_binding_dirty.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')]),
     args: [
       meson.current_source_dir() / '../../src/d3d11/d3d11_context_impl.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_context.hpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_context.cpp',
     ])
test('staging-shared-map', executable('staging-shared-map',
     'staging_shared_map.cpp',
     '../../src/dxmt/dxmt_resource_initializer.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads))
test('residency-pool-reuse', executable('residency-pool-reuse',
     'residency_pool_reuse.cpp', '../../src/dxmt/dxmt_buffer.cpp', '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     include_directories: [inc, include_directories('../../include')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096']))
test('residency-budget-guard', executable('residency-budget-guard',
     'residency_budget_guard.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     include_directories: [inc, include_directories('../../include')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096']))
test('sm50-ir-reclaim', executable('sm50-ir-reclaim',
     'sm50_ir_reclaim.cpp',
     include_directories: [inc, include_directories('../../src/airconv')],
     dependencies: threads),
     args: [
       meson.current_source_dir() / '../../src/d3d11/d3d11_pipeline_cache.cpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_shader.cpp',
     ])
test('pipeline-catalog-async', executable('pipeline-catalog-async',
     'pipeline_catalog_async.cpp',
     include_directories: inc, dependencies: threads), timeout: 30)
test('w6b-bone-fixes', executable('w6b-bone-fixes',
     'w6b_bone_fixes.cpp',
     include_directories: [inc, include_directories('../../include')],
     dependencies: threads), timeout: 30)
test('w6b-review-fixes', executable('w6b-review-fixes',
     'w6b_review_fixes.cpp',
     '../../src/dxmt/dxmt_resource_initializer.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads),
     args: [
       meson.current_source_dir() / '../../src/dxmt/dxmt_command_queue.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_context.cpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_context_impl.cpp',
       meson.current_source_dir() / '../../src/winemetal/unix/winemetal_unix.c',
       meson.current_source_dir() / '../../src/winemetal/winemetal_thunks.c',
     ], timeout: 30)
test('w6c-fixes', executable('w6c-fixes',
     'w6c_fixes.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     '../../src/dxmt/dxmt_dynamic.cpp',
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads), timeout: 30)
test('track-a-opt', executable('track-a-opt',
     'track_a_opt.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     '../../src/dxmt/dxmt_dynamic.cpp',
     '../../src/dxmt/dxmt_staging.cpp',
     '../../src/dxmt/dxmt_resource_initializer.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     include_directories: [exportable_fence_inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads),
     args: [
       meson.current_source_dir() / '../../src/winemetal/unix/winemetal_unix.c',
       meson.current_source_dir() / '../../src/winemetal/unix/cache.c',
       meson.current_source_dir() / '../../src/dxmt/dxmt_context.cpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_context_impl.cpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_context_imm.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_command_queue.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_command.cpp',
     ], timeout: 30)
test('dxmt-rb-perf2', executable('dxmt-rb-perf2',
     'dxmt_rb_perf2.cpp',
     '../../src/dxmt/dxmt_context.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     '../../src/dxmt/dxmt_dynamic.cpp',
     '../../src/dxmt/dxmt_staging.cpp',
     '../../src/dxmt/dxmt_resource_initializer.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads),
     args: [
       meson.current_source_dir() / '../../src/d3d11/d3d11_device_child.hpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_context_impl.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_buffer.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_texture.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_staging.cpp',
     ], timeout: 30)
test('deptrack-fence-window', executable('deptrack-fence-window',
     'deptrack_fence_window.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     include_directories: [inc, include_directories('../../include')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096']))
test('com-self-assign', executable('com-self-assign', 'com_self_assign.cpp',
     include_directories: inc))
test('deptrack-clz-equiv', executable('deptrack-clz-equiv',
     'deptrack_clz_equiv.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     include_directories: [inc, include_directories('../../include')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096']))
test('w7-opt', executable('w7-opt',
     'w7_opt.cpp',
     '../../src/dxmt/dxmt_context.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     '../../src/dxmt/dxmt_dynamic.cpp',
     '../../src/dxmt/dxmt_staging.cpp',
     '../../src/dxmt/dxmt_resource_initializer.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads), timeout: 30)
test('w8-opt', executable('w8-opt',
     'w8_opt.cpp',
     '../../src/dxmt/dxmt_context.cpp',
     '../../src/dxmt/dxmt_deptrack.cpp',
     '../../src/dxmt/dxmt_texture.cpp',
     '../../src/dxmt/dxmt_buffer.cpp',
     '../../src/dxmt/dxmt_allocation.cpp',
     '../../src/dxmt/dxmt_dynamic.cpp',
     '../../src/dxmt/dxmt_staging.cpp',
     '../../src/dxmt/dxmt_resource_initializer.cpp',
     '../../src/dxmt/dxmt_counter.cpp',
     include_directories: [inc, include_directories('../../include'), include_directories('../../src/airconv')],
     cpp_args: ['-DDXMT_PAGE_SIZE=4096'],
     dependencies: threads),
     args: [
       meson.current_source_dir() / '../../src/winemetal/unix/winemetal_unix.c',
       meson.current_source_dir() / '../../src/d3d11/d3d11_pipeline_cache.cpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_texture_device.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_context.cpp',
       meson.current_source_dir() / '../../src/d3d11/d3d11_swapchain.cpp',
       meson.current_source_dir() / '../../src/dxmt/dxmt_command.cpp',
     ], timeout: 30)
if host_machine.system() == 'darwin' and add_languages('objcpp', required: false, native: false)
  metal_dep = dependency('appleframeworks', modules: ['Metal', 'Foundation'])
  test('pixel-format-view-metal', executable('pixel-format-view-metal', 'pixel_format_view_metal.mm',
       dependencies: metal_dep, override_options: ['cpp_std=c++20']),
       env: ['MTL_DEBUG_LAYER=1'])
  test('encoder-end-encoding-metal', executable('encoder-end-encoding-metal', 'encoder_end_encoding_metal.mm',
       include_directories: inc, dependencies: metal_dep, override_options: ['cpp_std=c++20']),
       args: [meson.current_source_dir() / '../../src/winemetal/unix/winemetal_unix.c'],
       env: ['MTL_DEBUG_LAYER=1'])
  if add_languages('objc', required: false, native: false)
    listener_inc = custom_target('shared-event-listener-inc', input: '../../src/winemetal/unix/winemetal_unix.c',
         output: 'shared_event_listener.inc', command: [find_program('python3'), files('extract_listener.py'), '@INPUT@', '@OUTPUT@'])
    test('shared-event-listener', executable('shared-event-listener', 'shared_event_listener.m', listener_inc,
         include_directories: inc, dependencies: dependency('appleframeworks', modules: ['Metal', 'Foundation'])), timeout: 120)
  endif
  test('w8-binary-archive-metal', executable('w8-binary-archive-metal', 'w8_binary_archive_metal.mm',
       include_directories: inc, dependencies: metal_dep, override_options: ['cpp_std=c++20']))
endif
