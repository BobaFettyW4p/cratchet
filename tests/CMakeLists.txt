find_package(GTest CONFIG REQUIRED)
find_package(boost_asio CONFIG REQUIRED)
find_package(boost_beast CONFIG REQUIRED)
find_package(cnats CONFIG REQUIRED)

# Core-only tests: link cratchet::core and nothing else.
add_executable(cratchet_core_tests
  capture_test.cpp
  coinbase_parser_test.cpp
  hello_test.cpp
  json_test.cpp
  order_book_test.cpp
  result_test.cpp
  spsc_ring_test.cpp
  timestamp_test.cpp)

target_compile_definitions(cratchet_core_tests PRIVATE
  CRATCHET_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

target_link_libraries(cratchet_core_tests PRIVATE
  cratchet_options
  cratchet::core
  GTest::gtest_main)

# Net tests (config, feed, normalizer, pipeline, shard, NATS, replay via normalizer).
add_executable(cratchet_tests
  config_test.cpp
  feed_client_test.cpp
  feed_pieces_test.cpp
  nats_publisher_test.cpp
  normalizer_test.cpp
  pipeline_test.cpp
  replay_test.cpp
  shard_test.cpp)

target_compile_definitions(cratchet_tests PRIVATE
  CRATCHET_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

target_link_libraries(cratchet_tests PRIVATE
  cratchet_options
  cratchet::net
  Boost::asio
  Boost::beast
  cnats::nats_static
  GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(cratchet_core_tests)
gtest_discover_tests(cratchet_tests)
