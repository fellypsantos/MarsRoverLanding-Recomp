// Mars Rover Landing PC launcher: streaming .tar.zst extraction.
//
// LLVM ships its Windows toolchain as a .tar.zst whose zstd frames need a
// window larger than Windows' own tar.exe accepts, and the plain tar would be
// 4 GB. So the archive is decompressed in memory (zstd, BSD license, in
// third_party/zstd) and the tar stream is parsed on the fly; only the entries
// the caller asks for are written.

#include "launcher.h"

#include <cstring>
#include <fstream>
#include <memory>

#include <zstd.h>

namespace {

uint64_t ParseOctal(const char* p, size_t n) {
  // GNU base-256 for large sizes.
  if ((unsigned char)p[0] & 0x80) {
    uint64_t v = 0;
    for (size_t i = 1; i < n; ++i) v = (v << 8) | (unsigned char)p[i];
    return v;
  }
  uint64_t v = 0;
  for (size_t i = 0; i < n && p[i]; ++i) {
    if (p[i] == ' ') continue;
    if (p[i] < '0' || p[i] > '7') break;
    v = v * 8 + (p[i] - '0');
  }
  return v;
}

std::string CString(const char* p, size_t n) { return std::string(p, strnlen(p, n)); }

// Tar stream parser: feed() it decompressed bytes in any chunking.
class TarReader {
 public:
  TarReader(const fs::path& dest, const TarFilter& filter) : dest_(dest), filter_(filter) {}

  bool Feed(const char* data, size_t n) {
    while (n) {
      if (state_ == State::Header) {
        size_t take = std::min(n, size_t(512) - hdr_fill_);
        memcpy(hdr_ + hdr_fill_, data, take);
        hdr_fill_ += take;
        data += take;
        n -= take;
        if (hdr_fill_ == 512) {
          hdr_fill_ = 0;
          if (!OnHeader()) return false;
        }
      } else {
        // Entry data (+ padding to 512).
        size_t take = (size_t)std::min<uint64_t>(n, remaining_);
        if (out_) out_->write(data, take);
        if (meta_) meta_->append(data, take);
        data += take;
        n -= take;
        remaining_ -= take;
        if (!remaining_) {
          if (!FinishEntry()) return false;
        }
      }
    }
    return true;
  }

  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }
  int written() const { return written_; }

 private:
  enum class State { Header, Data };

  bool OnHeader() {
    bool zero = true;
    for (char c : hdr_)
      if (c) {
        zero = false;
        break;
      }
    if (zero) return true;  // end-of-archive blocks
    uint64_t size = ParseOctal(hdr_ + 124, 12);
    char type = hdr_[156];
    std::string name = CString(hdr_, 100);
    if (!memcmp(hdr_ + 257, "ustar", 5)) {
      std::string prefix = CString(hdr_ + 345, 155);
      if (!prefix.empty()) name = prefix + "/" + name;
    }
    if (!long_name_.empty()) {
      name = long_name_;
      long_name_.clear();
    }
    entry_size_ = size;
    remaining_ = (size + 511) & ~uint64_t(511);
    out_.reset();
    meta_.reset();
    entry_type_ = type;
    if (type == 'L' || type == 'x') {
      meta_ = std::make_unique<std::string>();
    } else if (type == '0' || type == '\0' || type == '7') {
      if (auto rel = filter_(name)) {
        fs::path target = dest_ / *rel;
        std::error_code ec;
        fs::create_directories(target.parent_path(), ec);
        out_ = std::make_unique<std::ofstream>(target, std::ios::binary | std::ios::trunc);
        if (!*out_) {
          error_ = "cannot write " + U8(target);
          return false;
        }
        out_path_ = target;
        ++written_;
      }
    }
    if (remaining_ == 0) return FinishEntry();
    state_ = State::Data;
    return true;
  }

  bool FinishEntry() {
    state_ = State::Header;
    if (out_) {
      // Drop the 512-byte padding written past the real size.
      out_->close();
      std::error_code ec;
      fs::resize_file(out_path_, entry_size_, ec);
      out_.reset();
    }
    if (meta_) {
      std::string m = meta_->substr(0, (size_t)entry_size_);
      if (entry_type_ == 'L') {
        long_name_ = std::string(m.c_str());
      } else {
        // pax records: "<len> key=value\n"
        size_t pos = 0;
        while (pos < m.size()) {
          size_t sp = m.find(' ', pos);
          if (sp == std::string::npos) break;
          size_t len = strtoul(m.c_str() + pos, nullptr, 10);
          if (!len) break;
          std::string rec = m.substr(sp + 1, len - (sp - pos) - 2);
          if (rec.rfind("path=", 0) == 0) long_name_ = rec.substr(5);
          pos += len;
        }
      }
      meta_.reset();
    }
    return true;
  }

  fs::path dest_;
  const TarFilter& filter_;
  State state_ = State::Header;
  char hdr_[512];
  size_t hdr_fill_ = 0;
  uint64_t remaining_ = 0, entry_size_ = 0;
  char entry_type_ = 0;
  std::string long_name_;
  std::unique_ptr<std::ofstream> out_;
  fs::path out_path_;
  std::unique_ptr<std::string> meta_;
  std::string error_;
  int written_ = 0;
};

}  // namespace

bool ExtractTarZst(const fs::path& archive, const fs::path& dest, const TarFilter& filter, std::string& error) {
  std::ifstream in(archive, std::ios::binary);
  if (!in) {
    error = "cannot open " + U8(archive);
    return false;
  }
  std::error_code ec;
  uint64_t total = fs::file_size(archive, ec);
  ZSTD_DCtx* d = ZSTD_createDCtx();
  ZSTD_DCtx_setParameter(d, ZSTD_d_windowLogMax, 31);
  std::vector<char> ib(ZSTD_DStreamInSize()), ob(ZSTD_DStreamOutSize());
  TarReader tar(dest, filter);
  uint64_t done = 0;
  bool ok = true;
  while (ok && in) {
    if (g_cancel) {
      error = "cancelled";
      ok = false;
      break;
    }
    in.read(ib.data(), ib.size());
    size_t n = (size_t)in.gcount();
    if (!n) break;
    done += n;
    if (total) SetStep(Format(L("Descompactando o LLVM (%d%%)", "Unpacking LLVM (%d%%)"), int(done * 100 / total)),
                       float(double(done) / double(total)));
    ZSTD_inBuffer zin{ib.data(), n, 0};
    while (zin.pos < zin.size) {
      ZSTD_outBuffer zout{ob.data(), ob.size(), 0};
      size_t r = ZSTD_decompressStream(d, &zout, &zin);
      if (ZSTD_isError(r)) {
        error = std::string("zstd: ") + ZSTD_getErrorName(r);
        ok = false;
        break;
      }
      if (!tar.Feed(ob.data(), zout.pos)) {
        error = tar.error();
        ok = false;
        break;
      }
    }
  }
  ZSTD_freeDCtx(d);
  if (ok && !tar.written()) {
    error = "nothing extracted";
    ok = false;
  }
  return ok;
}
