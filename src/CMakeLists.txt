include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

find_package(OpenSSL REQUIRED)
find_package(simdjson CONFIG REQUIRED)
find_package(boost_asio CONFIG REQUIRED)
find_package(boost_beast CONFIG REQUIRED)
find_package(cnats CONFIG REQUIRED)

# core: no Boost, OpenSSL or nats.c, so static consumers can link it alone.
add_library(cratchet_core STATIC
  backoff.cpp
  capture.cpp
  coinbase/parser.cpp
  coinbase/subscribe.cpp
  json.cpp
  log.cpp
  order_book.cpp
  tick.cpp
  timestamp.cpp
  version.cpp)

add_library(cratchet::core ALIAS cratchet_core)

target_include_directories(cratchet_core PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

target_compile_definitions(cratchet_core
  PRIVATE CRATCHET_VERSION="${PROJECT_VERSION}")

# cratchet_options (warnings, sanitizers) is private and build-only: consumers must not inherit
# it, and it is not part of the export set.
target_link_libraries(cratchet_core
  PUBLIC simdjson::simdjson
  PRIVATE $<BUILD_INTERFACE:cratchet_options>)

# net: feed handler, normalizer and publisher. shard needs OpenSSL for SHA-256.
add_library(cratchet_net STATIC
  config.cpp
  feed_client.cpp
  nats_publisher.cpp
  normalizer.cpp
  pipeline.cpp
  shard.cpp)

add_library(cratchet::net ALIAS cratchet_net)

target_compile_definitions(cratchet_net PUBLIC BOOST_ASIO_NO_DEPRECATED)

target_link_libraries(cratchet_net
  PUBLIC cratchet_core
  PRIVATE $<BUILD_INTERFACE:cratchet_options>
          Boost::asio Boost::beast cnats::nats_static OpenSSL::SSL OpenSSL::Crypto)

# Install and export. Static libraries keep their PRIVATE dependencies as link-only
# dependencies, so cratchetConfig.cmake re-finds them for the net component.
install(TARGETS cratchet_core cratchet_net
  EXPORT cratchetTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/cratchet
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
  FILES_MATCHING PATTERN "*.hpp")
install(EXPORT cratchetTargets
  NAMESPACE cratchet::
  FILE cratchetTargets.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cratchet)

# Export target names are cratchet_core/cratchet_net; map them to cratchet::core/net.
set_target_properties(cratchet_core PROPERTIES EXPORT_NAME core)
set_target_properties(cratchet_net PROPERTIES EXPORT_NAME net)

configure_package_config_file(
  ${PROJECT_SOURCE_DIR}/cmake/cratchetConfig.cmake.in
  ${PROJECT_BINARY_DIR}/cratchetConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cratchet)
write_basic_package_version_file(
  ${PROJECT_BINARY_DIR}/cratchetConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(FILES
  ${PROJECT_BINARY_DIR}/cratchetConfig.cmake
  ${PROJECT_BINARY_DIR}/cratchetConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cratchet)
