#include "../../src/dxmt/dxmt_pipeline_catalog.hpp"
#include <cassert>
#include <cstdio>
#include <string>
#include <unistd.h>
#include <vector>

static dxmt::Sha1Digest
make_digest(uint32_t id) {
  dxmt::Sha1Digest d{};
  for (size_t i = 0; i < sizeof(d.data); ++i)
    d.data[i] = static_cast<uint8_t>((id * 31u + i * 17u) & 0xffu);
  return d;
}

int
main() {
  std::string path = "/tmp/dxmt_pipeline_catalog_async_" + std::to_string(getpid()) + ".bin";
  std::string tmp_path = path + ".tmp";
  std::remove(path.c_str());
  std::remove(tmp_path.c_str());

  // Reject recipes with invalid num_color_attachments > 8.
  {
    dxmt::PipelineCatalog bad_cat(/*cache_version=*/3, /*metal_version=*/320);
    dxmt::PipelineRecipe bad{};
    bad.num_color_attachments = 9;
    bad.sample_count = 1;
    assert(!bad_cat.record(bad));
    assert(bad_cat.size() == 0);
  }

  const uint32_t total = dxmt::PipelineCatalog::kFlushBatch * 2 + 5;
  {
    dxmt::PipelineCatalog catalog(/*cache_version=*/3, /*metal_version=*/320);
    catalog.setPath(path);

    for (uint32_t i = 0; i < total; ++i) {
      dxmt::PipelineRecipe r{};
      r.vs_sha1 = make_digest(i + 1);
      r.ps_sha1 = make_digest(i + 1001);
      r.il_sha1 = make_digest(i + 2001);
      r.has_ps = 1;
      r.has_il = 1;
      r.num_color_attachments = 1;
      r.color_formats[0] = 80;
      r.depth_stencil_format = 252;
      r.topology_class = i & 3u;
      r.sample_mask = ~0u;
      r.gs_passthrough = i;
      assert(catalog.record(r));
      assert(!catalog.record(r)); // duplicate suppressed
    }
    assert(catalog.size() == total);
    // ~PipelineCatalog() joins the async writer thread and flushes remaining recipes.
  }

  // Reload into a fresh catalog and verify checksum, count, and recipe triggering.
  {
    dxmt::PipelineCatalog reloaded(/*cache_version=*/3, /*metal_version=*/320);
    assert(reloaded.loadFromFile(path));
    assert(reloaded.size() == total);

    auto vs0 = make_digest(1);
    auto ps0 = make_digest(1001);
    auto il0 = make_digest(2001);
    assert(reloaded.onVertexShaderLoaded(vs0).empty());
    assert(reloaded.onPixelShaderLoaded(ps0).empty());
    auto ready = reloaded.onInputLayoutLoaded(il0);
    assert(ready.size() == 1);
    assert(ready[0].vs_sha1 == vs0 && ready[0].ps_sha1 == ps0 && ready[0].il_sha1 == il0);
  }

  // Concurrent flush and record monotonicity.
  {
    std::remove(path.c_str());
    dxmt::PipelineCatalog conc(/*cache_version=*/3, /*metal_version=*/320);
    conc.setPath(path);
    for (uint32_t i = 0; i < 40; ++i) {
      dxmt::PipelineRecipe r{};
      r.vs_sha1 = make_digest(5000 + i);
      r.num_color_attachments = 1;
      r.sample_count = 1;
      conc.record(r);
      if ((i % 7) == 0)
        conc.flush();
    }
    conc.flush();
    dxmt::PipelineCatalog check(/*cache_version=*/3, /*metal_version=*/320);
    assert(check.loadFromFile(path));
    assert(check.size() == 40);
  }

  std::remove(path.c_str());
  std::remove(tmp_path.c_str());
  return 0;
}
