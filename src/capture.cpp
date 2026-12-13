#include "cratchet/capture.hpp"

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <utility>

#include "cratchet/json.hpp"

namespace cratchet {

capture_reader::capture_reader(const std::string& path) : in_(path), path_(path) {
  if (!in_) {
    throw std::runtime_error("cannot open capture " + path);
  }
}

std::optional<capture_frame> capture_reader::next() {
  if (!std::getline(in_, line_)) {
    return std::nullopt;
  }
  ++line_number_;

  buffer_.resize(line_.size() + simdjson::SIMDJSON_PADDING);
  std::copy(line_.begin(), line_.end(), buffer_.begin());
  const simdjson::padded_string_view padded(buffer_.data(), line_.size(), buffer_.size());

  capture_frame frame;
  simdjson::ondemand::document doc;
  simdjson::ondemand::object object;
  if (json_.iterate(padded).get(doc) != simdjson::SUCCESS ||
      doc.get_object().get(object) != simdjson::SUCCESS ||
      object.find_field_unordered("recv_ns").get_int64().get(frame.recv_ns) != simdjson::SUCCESS ||
      object.find_field_unordered("msg").get_string().get(frame.msg) != simdjson::SUCCESS) {
    throw std::runtime_error(path_ + ":" + std::to_string(line_number_) +
                             R"x(: not a capture line ({"recv_ns": int, "msg": string}))x");
  }
  return frame;
}

capture_writer::capture_writer(const std::string& path)
    : out_(path, std::ios::binary | std::ios::app), path_(path) {
  if (!out_) {
    throw std::runtime_error("cannot open capture " + path + " for writing");
  }
}

namespace {

constexpr std::int64_t ns_per_day = 86'400'000'000'000;

std::int64_t floor_day(std::int64_t recv_ns) {
  std::int64_t day = recv_ns / ns_per_day;
  if (recv_ns % ns_per_day < 0) {
    --day;
  }
  return day;
}

// Howard Hinnant's civil_from_days.
std::string day_string(std::int64_t days) {
  days += 719468;
  const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const auto doe = static_cast<std::uint64_t>(days - era * 146097);
  const std::uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const std::int64_t year = static_cast<std::int64_t>(yoe) + era * 400;
  const std::uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const std::uint64_t mp = (5 * doy + 2) / 153;
  const std::uint64_t day = doy - (153 * mp + 2) / 5 + 1;
  const std::uint64_t month = mp < 10 ? mp + 3 : mp - 9;
  const std::int64_t y = year + (month <= 2 ? 1 : 0);
  auto two = [](std::uint64_t v) {
    return std::string{static_cast<char>('0' + v / 10), static_cast<char>('0' + v % 10)};
  };
  std::string ys = std::to_string(y < 0 ? -y : y);
  if (ys.size() < 4) {
    ys.insert(0, 4 - ys.size(), '0');
  }
  return (y < 0 ? "-" : "") + ys + "-" + two(month) + "-" + two(day);
}

bool is_day_string(std::string_view s) {
  if (s.size() != 10 || s[4] != '-' || s[7] != '-') {
    return false;
  }
  return std::all_of(s.begin(), s.end(),
                     [](char ch) { return ch == '-' || (ch >= '0' && ch <= '9'); });
}

}  // namespace

std::string capture_day_string(std::int64_t recv_ns) { return day_string(floor_day(recv_ns)); }

capture_writer capture_writer::rotating(const std::string& dir) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    throw std::runtime_error("cannot create capture directory " + dir + ": " + ec.message());
  }
  capture_writer writer;
  writer.dir_ = dir;
  return writer;
}

void capture_writer::rotate_to(std::int64_t day) {
  if (out_.is_open()) {
    flush();
    out_.close();
    if (out_.fail()) {
      throw std::runtime_error("close of capture " + path_ + " failed");
    }
  }
  out_.clear();
  path_ = (std::filesystem::path(dir_) / (day_string(day) + ".jsonl")).string();
  out_.open(path_, std::ios::binary | std::ios::app);
  if (!out_) {
    throw std::runtime_error("cannot open capture " + path_ + " for writing");
  }
  day_ = day;
  has_day_ = true;
}

void capture_writer::write(std::int64_t recv_ns, std::string_view msg) {
  if (!dir_.empty()) {
    const std::int64_t day = floor_day(recv_ns);
    if (!has_day_ || day > day_) {
      rotate_to(day);
    }
  }
  line_.clear();
  line_ += R"({"recv_ns": )";
  json::append_int(line_, recv_ns);
  line_ += R"(, "msg": )";
  json::append_string(line_, msg);
  line_ += "}\n";
  out_.write(line_.data(), static_cast<std::streamsize>(line_.size()));
  if (!out_) {
    throw std::runtime_error("write to capture " + path_ + " failed");
  }
  ++frames_;
}

void capture_writer::flush() {
  out_.flush();
  if (!out_) {
    throw std::runtime_error("flush of capture " + path_ + " failed");
  }
}

}  // namespace cratchet

namespace cratchet {

std::vector<std::string> capture_files_in_range(const std::string& dir, std::string_view first_day,
                                                std::string_view last_day) {
  std::vector<std::pair<std::string, std::string>> found;  // (day, path)
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    const auto& p = entry.path();
    const std::string stem = p.stem().string();
    if (!entry.is_regular_file() || p.extension() != ".jsonl" || !is_day_string(stem)) {
      continue;
    }
    if ((!first_day.empty() && stem < first_day) || (!last_day.empty() && stem > last_day)) {
      continue;
    }
    found.emplace_back(stem, p.string());
  }
  std::sort(found.begin(), found.end());
  std::vector<std::string> paths;
  paths.reserve(found.size());
  for (auto& item : found) {
    paths.push_back(std::move(item.second));
  }
  return paths;
}

capture_range_reader::capture_range_reader(std::vector<std::string> paths)
    : paths_(std::move(paths)) {}

std::optional<capture_frame> capture_range_reader::next() {
  while (true) {
    if (!reader_) {
      if (index_ >= paths_.size()) {
        return std::nullopt;
      }
      reader_.emplace(paths_[index_++]);
    }
    if (auto frame = reader_->next()) {
      return frame;
    }
    reader_.reset();
  }
}

}  // namespace cratchet
