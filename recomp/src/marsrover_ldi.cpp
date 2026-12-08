// marsrover - ReXGlue Recompiled Project
//
// LZX decompression for the kernel LDI imports (LDICreateDecompression,
// LDIDecompress, LDIResetDecompression, LDIDestroyDecompression), step 3.2.
// The runtime only has generic stubs for them.
//
// The NUI tracker databases (stexemplar:, read by sub_82D05BE0/sub_82D05A30)
// are XMem "native" streams: a 10 byte header (0xFACE, version 10, sizes)
// followed by chunks of [be16 compressed size][LZX data]. Each chunk is one
// LZX frame of up to 32 KB of output, and the LZX state (window, trees, LRU
// offsets) carries over from chunk to chunk. The game parses the chunks and
// calls LDIDecompress once per chunk.
//
// The decoder is libmspack's lzxd (third_party/libmspack, LGPL 2.1), patched so
// a request that ends on a frame boundary does not decode the next frame
// ahead. Before each chunk the bit reader is reset, because each chunk starts
// on a fresh 16 bit boundary in its own buffer.

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

extern "C" {
#include "mspack.h"
#include "lzx.h"
}

#include "generated/default/marsrover_funcs.h"
#include "marsrover_options.h"

namespace {

// The I/O handle lzxd reads from and writes to: one memory buffer, passed to
// lzxd as an opaque mspack_file pointer.
struct MemFile {
  unsigned char* data = nullptr;
  size_t size = 0;
  size_t pos = 0;
};

MemFile* AsMem(mspack_file* file) { return reinterpret_cast<MemFile*>(file); }
mspack_file* AsFile(MemFile* file) { return reinterpret_cast<mspack_file*>(file); }

using rex::be_u32;
using rex::u32;
using rex::u8;

// MDI/LDI error codes.
constexpr u32 kMDI_ERROR_NO_ERROR = 0;
constexpr u32 kMDI_ERROR_BAD_PARAMETERS = 2;
constexpr u32 kMDI_ERROR_NOT_ENOUGH_MEMORY = 3;
constexpr u32 kMDI_ERROR_FAILED = 7;

constexpr u32 kMaxBlockSize = 0x8000;  // One LZX frame.

// Start-up chatter: only with MARSROVER_DEBUG_LOG=1 (step 6.5).
#define LDI_LOG(n, fmt, ...)                                                   \
  do {                                                                         \
    if (MarsroverDebugLog()) {                                                 \
      REXLOG_CAT_FIRST(::rex::log::cpu, ::rex::log::Level::kInfo, n, "[ldi] " fmt \
                       __VA_OPT__(, ) __VA_ARGS__);                          \
    }                                                                          \
  } while (0)

int MemRead(mspack_file* handle, void* buffer, int bytes) {
  MemFile* file = AsMem(handle);
  if (!file || bytes < 0) {
    return -1;
  }
  const size_t left = file->size - file->pos;
  const size_t n = static_cast<size_t>(bytes) < left ? static_cast<size_t>(bytes) : left;
  std::memcpy(buffer, file->data + file->pos, n);
  file->pos += n;
  return static_cast<int>(n);
}

int MemWrite(mspack_file* handle, void* buffer, int bytes) {
  MemFile* file = AsMem(handle);
  if (!file || bytes < 0) {
    return -1;
  }
  const size_t left = file->size - file->pos;
  if (static_cast<size_t>(bytes) > left) {
    return -1;
  }
  std::memcpy(file->data + file->pos, buffer, static_cast<size_t>(bytes));
  file->pos += static_cast<size_t>(bytes);
  return bytes;
}

void* SysAlloc(mspack_system*, size_t bytes) { return std::malloc(bytes); }
void SysFree(void* ptr) { std::free(ptr); }
void SysCopy(void* src, void* dest, size_t bytes) { std::memmove(dest, src, bytes); }
void SysMessage(mspack_file*, const char*, ...) {}

mspack_system g_system = {
    nullptr,   // open
    nullptr,   // close
    MemRead,   // read
    MemWrite,  // write
    nullptr,   // seek
    nullptr,   // tell
    SysMessage, SysAlloc, SysFree, SysCopy,
    nullptr,  // null_ptr
};

struct LdiContext {
  int window_bits = 15;
  MemFile input;
  MemFile output;
  lzxd_stream* stream = nullptr;

  ~LdiContext() {
    if (stream) {
      lzxd_free(stream);
    }
  }

  bool Init() {
    if (stream) {
      lzxd_free(stream);
    }
    stream = lzxd_init(&g_system, AsFile(&input), AsFile(&output), window_bits, 0, 4096, 0, 0);
    return stream != nullptr;
  }
};

std::mutex g_ldi_mutex;
std::map<u32, std::unique_ptr<LdiContext>> g_ldi_contexts;
u32 g_ldi_next_handle = 0x4C440001;  // 'LD' 0001

int WindowBitsFor(u32 window_size) {
  int bits = 15;
  while (bits < 21 && (1u << bits) < window_size) {
    ++bits;
  }
  return bits;
}

// (UINT* pcbDataBlockMax, LZXDECOMPRESS* config, PFNALLOC, PFNFREE, void* workspace,
//  UINT* pcbSrcBufferMin, LDI_CONTEXT_HANDLE* handle). config is
// {WindowSize, CpuType}. The allocator and the workspace are not used: the
// state lives on the host.
u32 LDICreateDecompression_shim(be_u32* block_max, be_u32* config, u32 pfnma, u32 pfnmf,
                                u32 workspace, be_u32* src_buffer_min, be_u32* handle) {
  if (!handle) {
    return kMDI_ERROR_BAD_PARAMETERS;
  }
  const u32 window_size = config ? u32(config[0]) : kMaxBlockSize;
  auto context = std::make_unique<LdiContext>();
  context->window_bits = WindowBitsFor(window_size);
  if (!context->Init()) {
    LDI_LOG(8, "LDICreateDecompression(window {:#x}) -> failed", window_size);
    return kMDI_ERROR_NOT_ENOUGH_MEMORY;
  }
  if (block_max && (u32(*block_max) == 0 || u32(*block_max) > kMaxBlockSize)) {
    *block_max = kMaxBlockSize;
  }
  if (src_buffer_min) {
    *src_buffer_min = kMaxBlockSize + 6144;
  }
  std::lock_guard lock(g_ldi_mutex);
  const u32 id = g_ldi_next_handle++;
  g_ldi_contexts.emplace(id, std::move(context));
  *handle = id;
  LDI_LOG(8, "LDICreateDecompression(window {:#x}, alloc {:#x}, workspace {:#x}) -> {:#x}",
          window_size, pfnma, workspace, id);
  (void)pfnmf;
  return kMDI_ERROR_NO_ERROR;
}

// (handle, src, src_size, dst, UINT* dst_size). *dst_size holds the bytes the
// caller expects and receives the bytes produced.
u32 LDIDecompress_shim(u32 handle, u8* src, u32 src_size, u8* dst, be_u32* dst_size) {
  if (!src || !dst || !dst_size) {
    return kMDI_ERROR_BAD_PARAMETERS;
  }
  std::lock_guard lock(g_ldi_mutex);
  const auto it = g_ldi_contexts.find(handle);
  if (it == g_ldi_contexts.end()) {
    LDI_LOG(8, "LDIDecompress: unknown handle {:#x}", handle);
    return kMDI_ERROR_BAD_PARAMETERS;
  }
  LdiContext& c = *it->second;
  lzxd_stream* lzx = c.stream;

  u32 want = u32(*dst_size);
  if (want == 0 || want > kMaxBlockSize) {
    want = kMaxBlockSize;
  }

  c.input = MemFile{src, src_size, 0};
  c.output = MemFile{dst, want, 0};

  // Each chunk is its own buffer that starts on a 16 bit boundary.
  lzx->i_ptr = lzx->i_end = lzx->inbuf;
  lzx->bit_buffer = 0;
  lzx->bits_left = 0;
  lzx->input_end = 0;
  // The final frame may be short: the frame ends where this request ends.
  lzx->length = lzx->offset + static_cast<off_t>(want);

  const int err = lzxd_decompress(lzx, static_cast<off_t>(want));
  if (err != MSPACK_ERR_OK) {
    LDI_LOG(16, "LDIDecompress({:#x}, src {} bytes, want {}) -> lzxd error {}", handle, src_size,
            want, err);
    *dst_size = 0;
    return kMDI_ERROR_FAILED;
  }
  *dst_size = static_cast<u32>(c.output.pos);
  LDI_LOG(4, "LDIDecompress({:#x}, src {} bytes) -> {} bytes", handle, src_size,
          static_cast<u32>(c.output.pos));
  return kMDI_ERROR_NO_ERROR;
}

u32 LDIResetDecompression_shim(u32 handle) {
  std::lock_guard lock(g_ldi_mutex);
  const auto it = g_ldi_contexts.find(handle);
  if (it == g_ldi_contexts.end()) {
    return kMDI_ERROR_BAD_PARAMETERS;
  }
  if (!it->second->Init()) {
    return kMDI_ERROR_NOT_ENOUGH_MEMORY;
  }
  LDI_LOG(2, "LDIResetDecompression({:#x})", handle);
  return kMDI_ERROR_NO_ERROR;
}

u32 LDIDestroyDecompression_shim(u32 handle) {
  std::lock_guard lock(g_ldi_mutex);
  const bool found = g_ldi_contexts.erase(handle) != 0;
  LDI_LOG(8, "LDIDestroyDecompression({:#x}){}", handle, found ? "" : " unknown");
  return found ? kMDI_ERROR_NO_ERROR : kMDI_ERROR_BAD_PARAMETERS;
}

}  // namespace

REX_EXPORT(__imp__LDICreateDecompression, LDICreateDecompression_shim);
REX_EXPORT(__imp__LDIDecompress, LDIDecompress_shim);
REX_EXPORT(__imp__LDIResetDecompression, LDIResetDecompression_shim);
REX_EXPORT(__imp__LDIDestroyDecompression, LDIDestroyDecompression_shim);
