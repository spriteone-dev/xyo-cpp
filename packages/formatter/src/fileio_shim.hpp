// xyo-fmt: UTF-8 パスのファイル I/O ヘルパ（単体ヘッダ）。
#pragma once

#include <cstdio>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace xyo::fmt {

#ifdef _WIN32
namespace fileio_detail {

inline std::wstring widen(const char* utf8) {
    if (!utf8) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w.data(), n);
    return w;
}

} // namespace fileio_detail
#endif

inline std::FILE* fopenUtf8(const char* path, const char* mode) {
#ifdef _WIN32
    const std::wstring wp = fileio_detail::widen(path);
    std::wstring wm;
    for (const char* p = mode; p && *p; ++p)
        wm.push_back(static_cast<wchar_t>(*p));
    if (wp.empty() || wm.empty()) return nullptr;
    return _wfopen(wp.c_str(), wm.c_str());
#else
    return std::fopen(path, mode);
#endif
}

} // namespace xyo::fmt
