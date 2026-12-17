
#include <algorithm>
#include <chrono>
#include "Metal.hpp"
#include "config/config.hpp"
#include "dxmt_format.hpp"
#include "dxmt_presenter.hpp"
#include "dxmt_present_blit.hpp"
#include "util_likely.hpp"


namespace dxmt {

Presenter::Presenter(WMT::Device device, WMT::MetalLayer layer, InternalCommandLibrary &lib, float scale_factor, uint8_t sample_count) :
    device_(device),
    layer_(layer),
    lib_(lib),
    sample_count_(sample_count),
    display_setting_throttle_(
        static_cast<uint64_t>(std::max(0, Config::getInstance().getOption<int>("dxgi.displaySettingRefreshMs", 1000)))
    ) {
  layer_.getProps(layer_props_);
  layer_props_.device = device;
  layer_props_.opaque = true;
  layer_props_.display_sync_enabled = false;
  layer_props_.framebuffer_only = Config::getInstance().getOption<bool>("dxgi.framebufferOnly", true);
  layer_props_.contents_scale = layer_props_.contents_scale * scale_factor;

  WMTTextureInfo texture_info;
  texture_info.type = WMTTextureType2D;
  texture_info.pixel_format = WMTPixelFormatRGBA32Float;
  texture_info.usage = WMTTextureUsageShaderRead;
  texture_info.options = WMTResourceStorageModeShared;
  texture_info.width = DXMT_GAMMA_CP_COUNT;
  texture_info.height = 1;
  texture_info.depth = 1;
  texture_info.mipmap_level_count = 1;
  texture_info.sample_count = 1;
  texture_info.array_length = 1;
  gamma_lut_texture_ = device.newTexture(texture_info);
}

bool
Presenter::changeLayerProperties(
    WMTPixelFormat format, WMTColorSpace colorspace, double width, double height, uint8_t sample_count
) {
  bool should_invalidated = colorspace_ != colorspace;
  should_invalidated |= source_format_ != format;
  source_format_ = format;
  should_invalidated |= sample_count_ != sample_count;
  sample_count_ = sample_count;
  layer_props_.pixel_format = Forget_sRGB(format);
  layer_props_.drawable_height = height;
  layer_props_.drawable_width = width;
  colorspace_ = colorspace;
  if (should_invalidated)
    pso_valid.clear(); // defer changes
  else
    layer_.setProps(layer_props_);
  display_setting_throttle_.invalidate();
  return should_invalidated;
}

bool
Presenter::changeLayerColorSpace(WMTColorSpace colorspace) {
  bool should_invalidated = colorspace_ != colorspace;
  colorspace_ = colorspace;
  if (should_invalidated) {
    pso_valid.clear();
    display_setting_throttle_.invalidate();
  }
  return should_invalidated;
}

void
Presenter::changeHDRMetadata(const WMTHDRMetadata *metadata) {
  if (metadata) {
    has_hdr_metadata_ = true;
    hdr_metadata_ = *metadata;
    pso_valid.clear();
    display_setting_throttle_.invalidate();
  } else {
    if (has_hdr_metadata_) {
      has_hdr_metadata_ = false;
      pso_valid.clear();
      display_setting_throttle_.invalidate();
    }
  }
}

void
Presenter::changeGammaRamp(const DXMTGammaRamp *gamma_ramp) {
  if (!gamma_ramp && gamma_version_ != 0) {
    gamma_version_ = 0;
    pso_valid.clear();
    return;
  }
  if (gamma_ramp && gamma_version_ != gamma_ramp->version) {
    gamma_version_ = gamma_ramp->version;
    for (uint32_t i = 0; i < DXMT_GAMMA_CP_COUNT; i++) {
      gamma_lut_rgba_[i * 4 + 0] = std::clamp(gamma_ramp->red[i], 0.f, 1.f);
      gamma_lut_rgba_[i * 4 + 1] = std::clamp(gamma_ramp->green[i], 0.f, 1.f);
      gamma_lut_rgba_[i * 4 + 2] = std::clamp(gamma_ramp->blue[i], 0.f, 1.f);
      gamma_lut_rgba_[i * 4 + 3] = 1.0f;
    }
    gamma_lut_texture_.replaceRegion(
          {0, 0, 0}, {DXMT_GAMMA_CP_COUNT, 1, 1}, 0, 0,
          gamma_lut_rgba_.data(),
          DXMT_GAMMA_CP_COUNT * sizeof(float) * 4,
          0);
    pso_valid.clear();
  }
}

Presenter::PresentState
Presenter::synchronizeLayerProperties() {
  uint64_t display_setting_version = display_setting_version_;
  uint64_t now_ms = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
  );

  uint64_t query_gen = 0;
  if (display_setting_throttle_.shouldQuery(now_ms, &query_gen)) {
    display_setting_version = 0;
    WMTQueryDisplaySettingForLayer(
        layer_.handle, &display_setting_version, &display_colorspace_, &display_hdr_metadata_, &display_edr_value_
    );
    display_setting_throttle_.markQueried(now_ms, query_gen);
  }

  if (display_setting_version != display_setting_version_) {
    display_setting_version_ = display_setting_version;
    pso_valid.clear();
  }

  auto final_colorspace = display_setting_version_ > 0 ? display_colorspace_ : colorspace_;
  auto is_hdr = WMT_COLORSPACE_IS_HDR(final_colorspace);
  auto hdr_metadata = display_setting_version_ > 0 ? &display_hdr_metadata_
                      : has_hdr_metadata_          ? &hdr_metadata_
                                                   : nullptr;
  if (unlikely(!pso_valid.test_and_set())) {
    frame_presented_.wait(frame_requested_);
    buildRenderPipelineState(final_colorspace == WMTColorSpaceHDR_PQ, is_hdr && hdr_metadata != nullptr, sample_count_ > 1, gamma_version_ != 0);
    layer_.setProps(layer_props_);
    layer_.setColorSpace(final_colorspace);
  }

  DXMTPresentMetadata metadata;

  metadata.edr_scale = 1.0;
  metadata.max_content_luminance = 10000;
  metadata.max_display_luminance = display_edr_value_.maximum_potential_edr_color_component_value * 100;

  if (is_hdr) {
    metadata.edr_scale = display_edr_value_.maximum_edr_color_component_value /
                display_edr_value_.maximum_potential_edr_color_component_value;

    if (hdr_metadata) {
      metadata.max_content_luminance = std::max<uint32_t>(
          {(uint32_t)metadata.max_display_luminance, hdr_metadata->max_content_light_level,
           hdr_metadata->max_mastering_luminance, hdr_metadata->max_frame_average_light_level}
      );
    }
  }

  if (final_colorspace == WMTColorSpaceHDR_scRGB)
    metadata.edr_scale *= 0.8;

  return {metadata, ++frame_requested_, this};
}

WMT::MetalDrawable
Presenter::encodeCommands(
    WMT::CommandBuffer cmdbuf, WMT::Texture backbuffer, uint32_t backbuffer_width, uint32_t backbuffer_height,
    DXMTPresentMetadata metadata,
    const obj_handle_t *wait_fences, size_t num_wait_fences,
    const obj_handle_t *update_fences, size_t num_update_fences
) {
  auto drawable = layer_.nextDrawable();

  WMTRenderPassInfo info;
  WMT::InitializeRenderPassInfo(info);
  info.colors[0].load_action = WMTLoadActionDontCare;
  info.colors[0].store_action = WMTStoreActionStore;
  info.colors[0].texture = drawable.texture();
  auto encoder = cmdbuf.renderCommandEncoder(info);

  double width = layer_props_.drawable_width;
  double height = layer_props_.drawable_height;

  wmtcmd_render_nop head{};
  head.type = WMTRenderCommandNop;
  wmtcmd_base *tail = reinterpret_cast<wmtcmd_base *>(&head);
  auto append_cmd = [&](auto &cmd) {
    tail->next.set(&cmd);
    tail = reinterpret_cast<wmtcmd_base *>(&cmd);
  };

  constexpr size_t kMaxInlineFences = 64;
  std::vector<wmtcmd_render_fence_op> overflow_wait;
  wmtcmd_render_fence_op inline_wait[kMaxInlineFences];
  wmtcmd_render_fence_op *wait_cmds = inline_wait;
  const size_t safe_wait_fences = wait_fences ? num_wait_fences : 0;
  if (safe_wait_fences > kMaxInlineFences) {
    overflow_wait.resize(safe_wait_fences);
    wait_cmds = overflow_wait.data();
  }
  for (size_t i = 0; i < safe_wait_fences; i++) {
    wait_cmds[i] = {};
    wait_cmds[i].type = WMTRenderCommandWaitForFence;
    wait_cmds[i].fence = wait_fences[i];
    wait_cmds[i].stages = WMTRenderStageFragment;
    append_cmd(wait_cmds[i]);
  }

  wmtcmd_render_settexture tex0{};
  tex0.type = WMTRenderCommandSetFragmentTexture;
  tex0.texture = backbuffer;
  tex0.index = 0;
  append_cmd(tex0);
  wmtcmd_render_settexture tex1{};
  tex1.type = WMTRenderCommandSetFragmentTexture;
  tex1.texture = gamma_lut_texture_;
  tex1.index = 1;
  append_cmd(tex1);
  wmtcmd_render_setbytes bytes{};
  bytes.type = WMTRenderCommandSetFragmentBytes;
  bytes.bytes.set(&metadata);
  bytes.length = sizeof(metadata);
  bytes.index = 0;
  append_cmd(bytes);
  wmtcmd_render_setpso pso{};
  wmtcmd_render_setviewport vp{};
  wmtcmd_render_draw draw{};
  auto present_pso =
      PresentIsUnscaled(backbuffer_width, backbuffer_height, width, height) ? present_blit_ : present_scale_;
  /* PSO creation failed at startup; skip the quad instead of encoding a draw with no pipeline state. */
  if (present_pso != nullptr) {
    pso.type = WMTRenderCommandSetPSO;
    pso.pso = present_pso;
    append_cmd(pso);
    vp.type = WMTRenderCommandSetViewport;
    vp.viewport = {0, 0, width, height, 0, 1};
    append_cmd(vp);
    draw.type = WMTRenderCommandDraw;
    draw.primitive_type = WMTPrimitiveTypeTriangle;
    draw.vertex_start = 0;
    draw.vertex_count = 3;
    draw.base_instance = 0;
    draw.instance_count = 1;
    append_cmd(draw);
  }

  std::vector<wmtcmd_render_fence_op> overflow_update;
  wmtcmd_render_fence_op inline_update[kMaxInlineFences];
  wmtcmd_render_fence_op *update_cmds = inline_update;
  const size_t safe_update_fences = update_fences ? num_update_fences : 0;
  if (safe_update_fences > kMaxInlineFences) {
    overflow_update.resize(safe_update_fences);
    update_cmds = overflow_update.data();
  }
  for (size_t i = 0; i < safe_update_fences; i++) {
    update_cmds[i] = {};
    update_cmds[i].type = WMTRenderCommandUpdateFence;
    update_cmds[i].fence = update_fences[i];
    update_cmds[i].stages = WMTRenderStageFragment;
    append_cmd(update_cmds[i]);
  }

  wmtcmd_render_nop end{};
  end.type = WMTRenderCommandEndEncoding;
  append_cmd(end);
  tail->next.set(nullptr);
  encoder.encodeCommands(&head);

  return drawable;
}

WMT::MetalDrawable
Presenter::encodeCommands(
    WMT::CommandBuffer cmdbuf, WMT::Texture backbuffer, uint32_t backbuffer_width, uint32_t backbuffer_height,
    DXMTPresentMetadata metadata,
    std::function<void(WMT::RenderCommandEncoder)> &&wait_fences,
    std::function<void(WMT::RenderCommandEncoder)> &&update_fences
) {
  auto drawable = layer_.nextDrawable();

  WMTRenderPassInfo info;
  WMT::InitializeRenderPassInfo(info);
  info.colors[0].load_action = WMTLoadActionDontCare;
  info.colors[0].store_action = WMTStoreActionStore;
  info.colors[0].texture = drawable.texture();
  auto encoder = cmdbuf.renderCommandEncoder(info);
  wait_fences(encoder);

  double width = layer_props_.drawable_width;
  double height = layer_props_.drawable_height;

  wmtcmd_render_nop head{};
  head.type = WMTRenderCommandNop;
  wmtcmd_render_settexture tex0{};
  tex0.type = WMTRenderCommandSetFragmentTexture;
  tex0.texture = backbuffer;
  tex0.index = 0;
  wmtcmd_render_settexture tex1{};
  tex1.type = WMTRenderCommandSetFragmentTexture;
  tex1.texture = gamma_lut_texture_;
  tex1.index = 1;
  wmtcmd_render_setbytes bytes{};
  bytes.type = WMTRenderCommandSetFragmentBytes;
  bytes.bytes.set(&metadata);
  bytes.length = sizeof(metadata);
  bytes.index = 0;
  auto present_pso =
      PresentIsUnscaled(backbuffer_width, backbuffer_height, width, height) ? present_blit_ : present_scale_;
  wmtcmd_render_setpso pso{};
  pso.type = WMTRenderCommandSetPSO;
  pso.pso = present_pso;
  wmtcmd_render_setviewport vp{};
  vp.type = WMTRenderCommandSetViewport;
  vp.viewport = {0, 0, width, height, 0, 1};
  wmtcmd_render_draw draw{};
  draw.type = WMTRenderCommandDraw;
  draw.primitive_type = WMTPrimitiveTypeTriangle;
  draw.vertex_start = 0;
  draw.vertex_count = 3;
  draw.base_instance = 0;
  draw.instance_count = 1;
  wmtcmd_render_nop end{};
  end.type = WMTRenderCommandEndEncoding;

  head.next.set(&tex0);
  tex0.next.set(&tex1);
  tex1.next.set(&bytes);
  if (present_pso != nullptr) {
    bytes.next.set(&pso);
    pso.next.set(&vp);
    vp.next.set(&draw);
    draw.next.set(update_fences ? nullptr : &end);
  } else {
    bytes.next.set(update_fences ? nullptr : &end);
  }
  end.next.set(nullptr);
  encoder.encodeCommands(&head);

  if (update_fences) {
    update_fences(encoder);
    encoder.endEncoding();
  }

  return drawable;
}

void
Presenter::buildRenderPipelineState(bool is_pq, bool with_hdr_metadata, bool is_ms, bool gamma_enable) {
  auto pool = WMT::MakeAutoreleasePool();

  auto library = lib_.getLibrary();

  uint32_t true_data = true, false_data = false;
  WMTFunctionConstant constants[6];
  constants[0].data.set(&true_data);
  constants[0].type = WMTDataTypeBool;
  constants[0].index = kPresentFCIndex_BackbufferSizeMatched;
  constants[1].data.set(is_pq ? &true_data : &false_data);
  constants[1].type = WMTDataTypeBool;
  constants[1].index = kPresentFCIndex_HDRPQ;
  constants[2].data.set(with_hdr_metadata ? &true_data : &false_data);
  constants[2].type = WMTDataTypeBool;
  constants[2].index = kPresentFCIndex_WithHDRMetadata;
  constants[3].data.set(Is_sRGBVariant(source_format_) ? &true_data : &false_data);
  constants[3].type = WMTDataTypeBool;
  constants[3].index = kPresentFCIndex_BackbufferIsSRGB;
  constants[4].data.set(is_ms ? &true_data : &false_data);
  constants[4].type = WMTDataTypeBool;
  constants[4].index = kPresentFCIndex_BackbufferIsMS;
  constants[5].data.set(gamma_enable ? &true_data : &false_data);
  constants[5].type  = WMTDataTypeBool;
  constants[5].index = kPresentFCIndex_GammaEnabled;

  WMT::Reference<WMT::Error> error;
  auto vs_present_quad = library.newFunction("vs_present_quad");
  auto fs_present_quad = library.newFunctionWithConstants("fs_present_quad", constants, std::size(constants), error);

  constants[0].data.set(&false_data);
  auto fs_present_quad_scaled =
      library.newFunctionWithConstants("fs_present_quad", constants, std::size(constants), error);
  {
    WMTRenderPipelineInfo present_pipeline;
    WMT::InitializeRenderPipelineInfo(present_pipeline);
    present_pipeline.colors[0].pixel_format = layer_props_.pixel_format;
    present_pipeline.vertex_function = vs_present_quad;
    present_pipeline.fragment_function = fs_present_quad;
    present_blit_ = device_.newRenderPipelineState(present_pipeline, error);
    present_pipeline.fragment_function = fs_present_quad_scaled;
    present_scale_ = device_.newRenderPipelineState(present_pipeline, error);
  }
}

} // namespace dxmt