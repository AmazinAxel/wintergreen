#pragma once

// The local end of `books --reuse`. The homelab's tar stream is unpacked into
// a new empty directory, never over ~/Downloads/books: links left there by an
// earlier run would be followed, and tar's '*.epub' also matches everything
// below a directory of that name.

#include <sys/stat.h>

#include <filesystem>
#include <string>
#include <vector>

namespace books {

inline constexpr off_t kMaxFetchedEpub = off_t{1} << 30;
inline constexpr long long kMaxFetch = 8LL << 30;  // whole stream

// Moves the books in `want` that arrived in `from` as plain files to `to`
// (same filesystem; a rename replaces a link there, it never follows one).
// Returns how many.
inline size_t take_epubs(const std::filesystem::path& from, const std::filesystem::path& to,
                         const std::vector<std::string>& want) {
  size_t taken = 0;
  for (const auto& name : want) {
    if (name.find('/') != std::string::npos || name.size() <= 5 || name.compare(name.size() - 5, 5, ".epub") != 0)
      continue;
    struct stat st;
    const auto p = from / name;
    if (lstat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size > kMaxFetchedEpub)
      continue;
    std::error_code ec;
    std::filesystem::rename(p, to / name, ec);
    taken += !ec;
  }
  return taken;
}

}  // namespace books
