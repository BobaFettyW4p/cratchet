#include "cratchet/capture.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

class capture_test : public ::testing::Test {
 protected:
  void TearDown() override { std::filesystem::remove(path_); }

  std::string write(const std::string& contents) {
    std::ofstream(path_) << contents;
    return path_.string();
  }

 private:
  std::filesystem::path path_ =
      std::filesystem::temp_directory_path() /
      ("cratchet_capture_test_" +
       std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + ".jsonl");
};

TEST_F(capture_test, reads_frames_in_order) {
  cratchet::capture_reader reader(
      write("{\"recv_ns\": 1795053206583964000, \"msg\": \"{\\\"type\\\":\\\"heartbeat\\\"}\"}\n"
            "{\"msg\": \"second\", \"recv_ns\": 2}\n"));

  // (recv_ns, msg) of the next frame, or (-1, "<eof>").
  auto next = [&reader]() -> std::pair<std::int64_t, std::string> {
    const auto frame = reader.next();
    if (!frame) {
      return {-1, "<eof>"};
    }
    return {frame->recv_ns, std::string(frame->msg)};
  };

  EXPECT_EQ(next(),
            (std::pair<std::int64_t, std::string>{1795053206583964000, R"({"type":"heartbeat"})"}));
  EXPECT_EQ(reader.line_number(), 1U);
  EXPECT_EQ(next(), (std::pair<std::int64_t, std::string>{2, "second"}));
  EXPECT_FALSE(reader.next());
}

TEST_F(capture_test, malformed_line_reports_its_number) {
  cratchet::capture_reader reader(write("{\"recv_ns\": 1, \"msg\": \"ok\"}\n{\"recv_ns\": 2}\n"));
  EXPECT_TRUE(reader.next());
  try {
    (void)reader.next();
    FAIL() << "expected std::runtime_error";
  } catch (const std::runtime_error& e) {
    EXPECT_NE(std::string(e.what()).find(".jsonl:2:"), std::string::npos) << e.what();
  }
}

TEST(capture, missing_file_throws) {
  EXPECT_THROW(cratchet::capture_reader("/nonexistent/capture.jsonl"), std::runtime_error);
}

}  // namespace

namespace {

constexpr std::int64_t ns_per_second = 1'000'000'000;
// 2026-11-30T23:59:58Z and the instants around the next UTC midnight.
constexpr std::int64_t t_2026_11_30_235958 = 1796083198 * ns_per_second;
constexpr std::int64_t midnight = 1796083200 * ns_per_second;  // 2026-12-01T00:00:00Z

class rotation_test : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("cratchet_rotation_test_" +
            std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    std::filesystem::remove_all(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  std::vector<std::pair<std::int64_t, std::string>> read(const std::vector<std::string>& paths) {
    cratchet::capture_range_reader reader(paths);
    std::vector<std::pair<std::int64_t, std::string>> out;
    while (const auto frame = reader.next()) {
      out.emplace_back(frame->recv_ns, std::string(frame->msg));
    }
    return out;
  }

  std::filesystem::path dir_;
};

TEST(capture_day, formats_utc_dates) {
  EXPECT_EQ(cratchet::capture_day_string(0), "1970-01-01");
  EXPECT_EQ(cratchet::capture_day_string(-1), "1969-12-31");
  EXPECT_EQ(cratchet::capture_day_string(midnight - 1), "2026-11-30");
  EXPECT_EQ(cratchet::capture_day_string(midnight), "2026-12-01");
  EXPECT_EQ(cratchet::capture_day_string(1709164800LL * ns_per_second), "2024-02-29");
}

TEST_F(rotation_test, rolls_over_at_utc_midnight_without_loss_or_split) {
  using frames = std::vector<std::pair<std::int64_t, std::string>>;
  const frames input{{t_2026_11_30_235958, "a"},
                     {midnight - 1, "b"},
                     {midnight, "c"},
                     {midnight + ns_per_second, "d"}};
  {
    auto writer = cratchet::capture_writer::rotating(dir_.string());
    for (const auto& [ns, msg] : input) {
      writer.write(ns, msg);
    }
    EXPECT_EQ(writer.frames_written(), 4U);
  }

  const auto day1 = (dir_ / "2026-11-30.jsonl").string();
  const auto day2 = (dir_ / "2026-12-01.jsonl").string();
  EXPECT_EQ(read({day1}), (frames{input[0], input[1]}));
  EXPECT_EQ(read({day2}), (frames{input[2], input[3]}));
  EXPECT_EQ(cratchet::capture_files_in_range(dir_.string()),
            (std::vector<std::string>{day1, day2}));
  EXPECT_EQ(read(cratchet::capture_files_in_range(dir_.string())), input);
}

TEST_F(rotation_test, restart_on_the_same_day_appends) {
  {
    auto writer = cratchet::capture_writer::rotating(dir_.string());
    writer.write(midnight + 1, "first");
  }
  {
    auto writer = cratchet::capture_writer::rotating(dir_.string());
    writer.write(midnight + 2, "second");
  }
  const auto files = cratchet::capture_files_in_range(dir_.string());
  ASSERT_EQ(files.size(), 1U);
  EXPECT_EQ(read(files), (std::vector<std::pair<std::int64_t, std::string>>{
                             {midnight + 1, "first"}, {midnight + 2, "second"}}));
}

TEST_F(rotation_test, an_earlier_day_after_a_clock_step_stays_in_the_current_file) {
  auto writer = cratchet::capture_writer::rotating(dir_.string());
  writer.write(midnight, "new day");
  writer.write(midnight - 5, "stepped back");
  writer.flush();
  const auto files = cratchet::capture_files_in_range(dir_.string());
  ASSERT_EQ(files.size(), 1U);
  EXPECT_EQ(read(files).size(), 2U);
}

TEST_F(rotation_test, date_range_selects_and_ignores_other_files) {
  {
    auto writer = cratchet::capture_writer::rotating(dir_.string());
    writer.write(t_2026_11_30_235958, "a");
    writer.write(midnight, "b");
    writer.write(midnight + 86'400 * ns_per_second, "c");
  }
  std::ofstream(dir_ / "notes.jsonl") << "junk\n";
  std::ofstream(dir_ / "2026-12-01.jsonl.gz") << "junk\n";

  const auto all = cratchet::capture_files_in_range(dir_.string());
  EXPECT_EQ(all.size(), 3U);
  EXPECT_EQ(cratchet::capture_files_in_range(dir_.string(), "2026-12-01").size(), 2U);
  const auto one = cratchet::capture_files_in_range(dir_.string(), "2026-12-01", "2026-12-01");
  ASSERT_EQ(one.size(), 1U);
  EXPECT_EQ(read(one).front().second, "b");
  EXPECT_TRUE(cratchet::capture_files_in_range(dir_.string(), "2027-01-01").empty());
}

TEST_F(rotation_test, creates_the_directory_and_reads_nothing_from_an_empty_range) {
  auto writer = cratchet::capture_writer::rotating((dir_ / "nested" / "capture").string());
  EXPECT_TRUE(std::filesystem::is_directory(dir_ / "nested" / "capture"));
  cratchet::capture_range_reader reader({});
  EXPECT_FALSE(reader.next());
}

}  // namespace
