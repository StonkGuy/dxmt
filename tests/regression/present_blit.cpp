#include "../../src/dxmt/dxmt_present_blit.hpp"
#include <cassert>
#include <fstream>
#include <iterator>
#include <string>

int main(int argc, char **argv) {
  // the choice between the plain and the scaled present pipeline, from the recorded backbuffer size
  static_assert(dxmt::PresentIsUnscaled(1024, 768, 1024.0, 768.0));
  static_assert(!dxmt::PresentIsUnscaled(1024, 768, 2048.0, 1536.0));
  static_assert(!dxmt::PresentIsUnscaled(1024, 768, 1024.0, 769.0));
  static_assert(!dxmt::PresentIsUnscaled(1023, 768, 1024.0, 768.0));
  // a fractional drawable size compares as the size Metal gives the drawable (truncated)
  static_assert(dxmt::PresentIsUnscaled(1024, 768, 1024.5, 768.9));

  // the presenter does not ask the backbuffer's MTLTexture for its size (two round trips a frame)
  assert(argc == 2);
  std::ifstream in(argv[1]);
  assert(in.good());
  std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  assert(source.find("PresentIsUnscaled(backbuffer_width, backbuffer_height") != std::string::npos);
  assert(source.find("backbuffer.width()") == std::string::npos);
  assert(source.find("backbuffer.height()") == std::string::npos);
  return 0;
}
