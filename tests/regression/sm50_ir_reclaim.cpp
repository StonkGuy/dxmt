#include "../../src/airconv/airconv_public.h"
#include "../../src/winemetal/winemetal.h"
#include "../../src/util/util_win32_compat.h"
#include "../../src/dxmt/dxmt_tasks.hpp"
#include "../../src/winemetal/Metal.hpp"
#include <cassert>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

static_assert(AIRCONV_FORK_REVISION >= 3, "shader cache version must bump for AIR changes");
static_assert(WMT_COMPILE_FLAG_LOW_PRIORITY == (1u << 0));
static_assert(WMT_IMMUTABLE_BUFFERS_LOW_PRIORITY == (1u << 31),
              "bit 31 must stay outside Metal immutable buffer slots 0..30");
static_assert((SM50_SHADER_FLAG_LOW_PRIORITY &
               (SM50_SHADER_FLAG_SAMPLE_NAN_TO_ZERO | SM50_SHADER_FLAG_DEFUSE_FMA)) == 0);

struct DummyTask {
  bool done = false;
};

namespace dxmt {
template <> struct task_trait<DummyTask *> {
  DummyTask *run_task(DummyTask *t) { return t; }
  bool get_done(DummyTask *t) { return t->done; }
  void set_done(DummyTask *t) { t->done = true; }
};
} // namespace dxmt

static std::string
read_all(const char *path) {
  std::ifstream in(path, std::ios::binary);
  assert(in.is_open());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

int
main(int argc, char **argv) {
  assert(argc >= 3);

  // 1. Pipeline info zero-initialization and compile_flags layout.
  {
    WMTRenderPipelineInfo rinfo;
    WMT::InitializeRenderPipelineInfo(rinfo);
    assert(rinfo.compile_flags == 0);
    rinfo.compile_flags |= WMT_COMPILE_FLAG_LOW_PRIORITY;
    assert((rinfo.compile_flags & WMT_COMPILE_FLAG_LOW_PRIORITY) != 0);

    WMTMeshRenderPipelineInfo minfo;
    WMT::InitializeMeshRenderPipelineInfo(minfo);
    assert(minfo.compile_flags == 0);
    minfo.compile_flags |= WMT_COMPILE_FLAG_LOW_PRIORITY;
    assert((minfo.compile_flags & WMT_COMPILE_FLAG_LOW_PRIORITY) != 0);
  }

  // 2. TLS low-priority compile propagation and prewarm concurrency cap.
  {
    static_assert(dxmt::task_scheduler<DummyTask *>::kMaxPrewarmInFlight == 3);
    assert(!dxmt::IsLowPriorityCompileThread());
    {
      dxmt::ScopedLowPriorityCompile scope(false);
      assert(!dxmt::IsLowPriorityCompileThread());
    }
    {
      dxmt::ScopedLowPriorityCompile scope(true);
      assert(dxmt::IsLowPriorityCompileThread());
      {
        dxmt::ScopedLowPriorityCompile inner(false);
        assert(!dxmt::IsLowPriorityCompileThread());
      }
      assert(dxmt::IsLowPriorityCompileThread());
    }
    assert(!dxmt::IsLowPriorityCompileThread());
  }

  // 3. CachedSM50Shader IR release after SM50GetArgumentsInfo, lazy SM50Initialize re-parse,
  //    refcount-gated SM50Destroy, calloc arguments_info_buffer, and canonical acquire_sm50_pair.
  {
    std::string cache_src = read_all(argv[1]);
    assert(cache_src.find("calloc(") != std::string::npos);
    assert(cache_src.find("SM50GetArgumentsInfo(") != std::string::npos);
    auto args_pos = cache_src.find("SM50GetArgumentsInfo(");
    auto destroy_pos = cache_src.find("SM50Destroy(shader_transferred)", args_pos);
    assert(destroy_pos != std::string::npos && destroy_pos > args_pos);
    assert(cache_src.find("acquire_sm50()") != std::string::npos);
    assert(cache_src.find("SM50Initialize(bytecode_.data()") != std::string::npos);
    assert(cache_src.find("release_sm50()") != std::string::npos);

    std::string shader_src = read_all(argv[2]);
    assert(shader_src.find("acquire_sm50_pair(") != std::string::npos);
    assert(shader_src.find("SM50_SHADER_IA_INPUT_LAYOUT") != std::string::npos);
    assert(shader_src.find("SM50_SHADER_FLAG_LOW_PRIORITY") != std::string::npos);
  }

  return 0;
}
