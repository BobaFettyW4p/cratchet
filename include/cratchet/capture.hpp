#pragma once

#include <simdjson.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cratchet {

// One recorded ws-feed frame.
struct capture_frame {
  std::int64_t recv_ns{};  // wall clock at receive, ns since the Unix epoch
  std::string_view msg;    // the raw frame text; valid until the next call to next()
};

// Reads feed captures: JSON Lines of {"recv_ns": <int>, "msg": "<raw frame>"}, the format
// scripts/capture_coinbase.py writes (docs/contract.md §9).
class capture_reader {
 public:
  // Throws std::runtime_error if the file cannot be opened.
  explicit capture_reader(const std::string& path);

  // The next frame, or nullopt at end of file. Throws std::runtime_error on a malformed line.
  std::optional<capture_frame> next();

  // 1-based number of the line most recently returned.
  [[nodiscard]] std::size_t line_number() const noexcept { return line_number_; }

 private:
  std::ifstream in_;
  std::string path_;
  std::string line_;
  std::string buffer_;  // line copy with simdjson padding
  simdjson::ondemand::parser json_;
  std::size_t line_number_ = 0;
};

// "YYYY-MM-DD" (UTC) for the day containing recv_ns.
std::string capture_day_string(std::int64_t recv_ns);

// Writes feed captures in the same format as capture_reader reads and
// scripts/capture_coinbase.py writes: {"recv_ns": <int>, "msg": "<raw frame>"} per line.
// Buffered; call flush() to push complete lines to disk (also done on destruction).
//
// Two modes:
//  - single file: everything goes to one path (tests, --record).
//  - rotating: one file per UTC day, <dir>/<YYYY-MM-DD>.jsonl. The day is decided by each
//    frame's recv_ns, not the wall clock. On a day change the old file is flushed and closed
//    before the new one is opened. Files are opened in append mode, so a restart on the same
//    day continues the file. The day never goes backwards: a frame whose recv_ns falls on an
//    earlier day than the current file (clock step) is written to the current file.
class capture_writer {
 public:
  // Single-file mode: appends to `path`, creating it if needed. Throws std::runtime_error if it
  // cannot be opened.
  explicit capture_writer(const std::string& path);

  // Rotating mode: creates `dir` if needed. The first file opens on the first write(). Throws
  // std::runtime_error if the directory cannot be created.
  [[nodiscard]] static capture_writer rotating(const std::string& dir);

  // Throws std::runtime_error if the write fails (e.g. disk full) or a new file cannot be opened.
  void write(std::int64_t recv_ns, std::string_view msg);
  void flush();

  [[nodiscard]] std::size_t frames_written() const noexcept { return frames_; }

  // Path of the file currently open (empty in rotating mode before the first write).
  [[nodiscard]] const std::string& current_path() const noexcept { return path_; }

 private:
  capture_writer() = default;
  void rotate_to(std::int64_t day);

  std::ofstream out_;
  std::string path_;
  std::string dir_;       // non-empty in rotating mode
  std::int64_t day_ = 0;  // days since the Unix epoch of the open file (rotating mode)
  bool has_day_ = false;
  std::string line_;
  std::size_t frames_ = 0;
};

// Capture files in `dir` named <YYYY-MM-DD>.jsonl whose date is within [first_day, last_day]
// (inclusive, "YYYY-MM-DD"; an empty bound is open), sorted by date. Other files are ignored.
std::vector<std::string> capture_files_in_range(const std::string& dir,
                                                std::string_view first_day = {},
                                                std::string_view last_day = {});

// Reads several capture files back to back as one stream of frames.
class capture_range_reader {
 public:
  // Throws std::runtime_error if a file cannot be opened (when reached).
  explicit capture_range_reader(std::vector<std::string> paths);

  // The next frame, or nullopt after the last file. Throws on a malformed line.
  std::optional<capture_frame> next();

 private:
  std::vector<std::string> paths_;
  std::size_t index_ = 0;
  std::optional<capture_reader> reader_;
};

}  // namespace cratchet
