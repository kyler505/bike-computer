// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "standalone_ride.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace kycycle_ride {

// Completed summaries only. Publish a new file after its contents are synced;
// a failed or interrupted write is never listed as a completed ride.
class History {
public:
  enum class Direction { Newest, Older, Newer };
  enum class Result { Found, Empty, Unavailable };

  struct Entry {
    uint32_t id = 0;
    uint32_t activeMs = 0;
    uint32_t distanceMeters = 0;
  };

  explicit History(const char *directory) : directory_(directory) {}

  bool prepare() const {
    if (::mkdir(directory_, 0755) == 0)
      return true;
    if (errno != EEXIST)
      return false;
    struct stat info {};
    return ::stat(directory_, &info) == 0 && S_ISDIR(info.st_mode);
  }

  Result read(Direction direction, uint32_t anchor, Entry &entry) const {
    uint32_t id = 0;
    const auto result = select(direction, anchor, id);
    if (result != Result::Found)
      return result;
    char path[96];
    filePath(path, id);
    FILE *file = std::fopen(path, "r");
    if (!file)
      return Result::Unavailable;
    unsigned long activeMs, meters;
    const bool valid = std::fscanf(file, "KYC1 %lu %lu", &activeMs, &meters) == 2 &&
                       activeMs <= UINT32_MAX && meters <= UINT32_MAX;
    std::fclose(file);
    if (!valid)
      return Result::Unavailable;
    entry = {id, static_cast<uint32_t>(activeMs), static_cast<uint32_t>(meters)};
    return Result::Found;
  }

  bool save(const Summary &summary) const {
    if (!prepare())
      return false;
    uint32_t newest = 0;
    if (select(Direction::Newest, 0, newest) == Result::Unavailable || newest == UINT32_MAX)
      return false;
    char path[96], temporary[96], text[64];
    filePath(path, newest + 1);
    std::snprintf(temporary, sizeof(temporary), "%s/pending", directory_);
    const auto distance = static_cast<unsigned long>(std::round(summary.distanceMeters));
    const int length = std::snprintf(text, sizeof(text), "KYC1 %lu %lu\n",
                                     static_cast<unsigned long>(summary.activeMs), distance);
    const int fd = ::open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
      return false;
    const bool written = ::write(fd, text, length) == length && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    if (written && closed && ::rename(temporary, path) == 0)
      return true;
    ::unlink(temporary);
    return false;
  }

private:
  void filePath(char (&path)[96], uint32_t id) const {
    std::snprintf(path, sizeof(path), "%s/%lu.ride", directory_, static_cast<unsigned long>(id));
  }

  Result select(Direction direction, uint32_t anchor, uint32_t &best) const {
    DIR *dir = ::opendir(directory_);
    if (!dir)
      return errno == ENOENT ? Result::Empty : Result::Unavailable;
    for (;;) {
      errno = 0;
      auto *file = ::readdir(dir);
      if (!file)
        break;
      const char *name = file->d_name;
      if (*name < '1' || *name > '9')
        continue;
      char *suffix;
      const auto id = std::strtoull(name, &suffix, 10);
      if (id > UINT32_MAX || std::strcmp(suffix, ".ride") != 0)
        continue;
      if ((direction == Direction::Newest && id > best) ||
          (direction == Direction::Older && id < anchor && id > best) ||
          (direction == Direction::Newer && id > anchor && (best == 0 || id < best))) {
        best = static_cast<uint32_t>(id);
      }
    }
    const bool failed = errno != 0;
    ::closedir(dir);
    if (failed)
      return Result::Unavailable;
    return best ? Result::Found : Result::Empty;
  }

  const char *directory_;
};

} // namespace kycycle_ride
