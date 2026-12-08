// Mars Rover Landing PC launcher: strings, processes, hashing, downloads.

#include "launcher.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <fstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

// ---------------------------------------------------------------------------
// Strings.

std::wstring Widen(std::string_view s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

std::string Narrow(std::wstring_view w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

std::string U8(const fs::path& p) { return Narrow(p.native()); }

std::string Format(const char* fmt, ...) {
  char buf[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  return buf;
}

std::string HumanBytes(uint64_t b) {
  if (b >= (1ull << 30)) return Format("%.1f GB", b / double(1ull << 30));
  if (b >= (1ull << 20)) return Format("%.0f MB", b / double(1ull << 20));
  return Format("%.0f KB", b / 1024.0);
}

std::string ToLower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
  return s;
}

// Console tools write UTF-8 (cmake, ninja, clang, rexglue) or the OEM code page
// (cmd.exe messages, winget). Keep valid UTF-8 as it is, convert the rest.
static std::string ToUtf8(const std::string& raw) {
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), (int)raw.size(), nullptr, 0) > 0)
    return raw;
  int n = MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), w.data(), n);
  return Narrow(w);
}

// ---------------------------------------------------------------------------
// Processes. Build tools run inside a job object that kills them when the
// launcher closes or the player cancels.

static HANDLE g_job = nullptr;

void InitJob() {
  g_job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
  info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &info, sizeof(info));
}

void KillJob() {
  if (g_job) TerminateJobObject(g_job, 1);
}

int RunProcess(const std::wstring& cmdline, const fs::path& cwd, const LineFn& on_line, bool in_job,
               const std::wstring* env) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return kRunFailed;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr);

  STARTUPINFOW si{sizeof(si)};
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = nul;
  si.hStdOutput = wr;
  si.hStdError = wr;
  PROCESS_INFORMATION pi{};
  std::wstring cl = cmdline;
  std::wstring dir = cwd.empty() ? std::wstring() : cwd.native();
  BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                           env ? (LPVOID)env->c_str() : nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi);
  CloseHandle(wr);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    CloseHandle(rd);
    return kRunFailed;
  }
  if (in_job && g_job) AssignProcessToJobObject(g_job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  std::string pending;
  auto feed = [&](const char* data, size_t n) {
    for (size_t i = 0; i < n; ++i) {
      char c = data[i];
      if (c == '\n' || c == '\r') {
        if (!pending.empty() && on_line) on_line(ToUtf8(pending));
        pending.clear();
      } else {
        pending.push_back(c);
      }
    }
  };
  char buf[8192];
  bool cancelled = false;
  for (;;) {
    DWORD avail = 0;
    if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;  // every writer closed
    if (avail) {
      DWORD got = 0;
      if (!ReadFile(rd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || !got) break;
      feed(buf, got);
      continue;
    }
    if (g_cancel && !cancelled) {
      cancelled = true;
      if (in_job) KillJob();
      else TerminateProcess(pi.hProcess, 1);
    }
    if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) {
      // The process is gone; a child may still hold the pipe, so only drain
      // what is already there.
      while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
        DWORD got = 0;
        if (!ReadFile(rd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || !got) break;
        feed(buf, got);
      }
      break;
    }
  }
  if (!pending.empty() && on_line) on_line(ToUtf8(pending));
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(rd);
  if (cancelled || g_cancel) return kRunCancelled;
  return (int)code;
}

// ---------------------------------------------------------------------------
// SHA-256 (CNG).

bool Sha256File(const fs::path& file, std::string& hex, std::atomic<uint64_t>* bytes_done) {
  HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
            BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
  std::vector<unsigned char> buf(1 << 20);
  while (ok) {
    if (g_cancel) {
      ok = false;
      break;
    }
    DWORD got = 0;
    if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr)) ok = false;
    if (!ok || got == 0) break;
    ok = BCryptHashData(hash, buf.data(), got, 0) == 0;
    if (bytes_done) *bytes_done += got;
  }
  unsigned char digest[32];
  if (ok) ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
  if (hash) BCryptDestroyHash(hash);
  if (alg) BCryptCloseAlgorithmProvider(alg, 0);
  CloseHandle(h);
  if (!ok) return false;
  static const char* kHex = "0123456789abcdef";
  hex.clear();
  for (unsigned char b : digest) {
    hex.push_back(kHex[b >> 4]);
    hex.push_back(kHex[b & 15]);
  }
  return true;
}

// ---------------------------------------------------------------------------
// HTTPS download (WinHTTP follows GitHub's redirect to its download host).

bool Download(const std::wstring& url, const fs::path& dest, uint64_t expected_size,
              std::string& error) {
  URL_COMPONENTS uc{sizeof(uc)};
  wchar_t host[256], path[4096];
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = 4096;
  if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
    error = "bad URL";
    return false;
  }
  HINTERNET s = WinHttpOpen(L"MarsRoverLauncher/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
  HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                  : nullptr;
  auto cleanup = [&] {
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
  };
  if (!r || !WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(r, nullptr)) {
    error = Format("network error %lu", GetLastError());
    cleanup();
    return false;
  }
  DWORD status = 0, len = sizeof(status);
  WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
  if (status != 200) {
    error = Format("HTTP %lu", status);
    cleanup();
    return false;
  }
  uint64_t total = expected_size;
  wchar_t clen[32];
  len = sizeof(clen);
  if (WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, clen, &len,
                          WINHTTP_NO_HEADER_INDEX))
    total = _wcstoui64(clen, nullptr, 10);

  std::ofstream out(dest, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "cannot write " + U8(dest);
    cleanup();
    return false;
  }
  std::vector<char> buf(1 << 16);
  uint64_t done = 0;
  for (;;) {
    if (g_cancel) {
      error = "cancelled";
      cleanup();
      return false;
    }
    DWORD got = 0;
    if (!WinHttpReadData(r, buf.data(), (DWORD)buf.size(), &got)) {
      error = Format("network error %lu", GetLastError());
      cleanup();
      return false;
    }
    if (got == 0) break;
    out.write(buf.data(), got);
    done += got;
    if (total) SetFraction(float(double(done) / double(total)));
  }
  cleanup();
  out.close();
  if (!out) {
    error = "write failed";
    return false;
  }
  return true;
}
