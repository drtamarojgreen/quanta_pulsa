cmake_minimum_required(VERSION 3.10)
project(QuantaPulsa)

# Unit tests download GoogleTest at configure time. install.sh turns them off so an
# install needs no network access and builds only the application.
option(QUANTA_PULSA_BUILD_TESTS "Build the unit tests (downloads GoogleTest)" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(QuantaPulsa
    src/QuantaPulsa.cpp
    src/LogParser.cpp
    src/CognitiveEngine.cpp
    src/TelemetryExporter.cpp
    src/LegacyMonitoring.cpp
)

target_include_directories(QuantaPulsa PRIVATE include)

# --- CommitDivergence: git history similarity analysis CLI ---
add_library(commit_divergence_core STATIC
    src/GitHistory.cpp
    src/SimilarityAnalyzer.cpp
    src/TerminalChart.cpp
    src/TerminalChartConfig.cpp
    src/Config.cpp
    src/Screen.cpp
    src/Rules.cpp
)
target_include_directories(commit_divergence_core PUBLIC include)

add_executable(CommitDivergence src/CommitDivergence.cpp)
target_link_libraries(CommitDivergence PRIVATE commit_divergence_core)
install(TARGETS CommitDivergence RUNTIME DESTINATION bin)

if(QUANTA_PULSA_BUILD_TESTS)

# --- Google Test Setup ---
include(FetchContent)
enable_testing()

FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG    release-1.12.1
)

FetchContent_MakeAvailable(googletest)

# --- Test Executable for LogParser ---
add_executable(
  runLogParserTests
  tests/test_log_parser.cpp
  src/LogParser.cpp
)

target_include_directories(runLogParserTests PRIVATE include)

target_link_libraries(
  runLogParserTests
  gtest_main
)

include(GoogleTest)
gtest_add_tests(
  TARGET runLogParserTests
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)

# --- Test Executable for Monitoring ---
add_executable(
  runMonitoringTests
  tests/test_monitoring.cpp
  src/LegacyMonitoring.cpp
)

target_include_directories(runMonitoringTests PRIVATE include)

target_link_libraries(
  runMonitoringTests
  gtest_main
)

gtest_add_tests(
  TARGET runMonitoringTests
)

# --- Test Executable for Alerting ---
add_executable(
  runAlertingTests
  tests/test_alerting.cpp
)

target_include_directories(runAlertingTests PRIVATE include)

target_link_libraries(
  runAlertingTests
  gtest_main
)

gtest_add_tests(
  TARGET runAlertingTests
)

# --- Test Executable for CognitiveEngine ---
add_executable(
  runCognitiveEngineTests
  tests/test_cognitive_engine.cpp
  src/CognitiveEngine.cpp
)

target_include_directories(runCognitiveEngineTests PRIVATE include)

target_link_libraries(
  runCognitiveEngineTests
  gtest_main
)

gtest_add_tests(
  TARGET runCognitiveEngineTests
)

# --- Test Executable for CommitDivergence ---
add_executable(
  runCommitDivergenceTests
  tests/test_commit_divergence.cpp
)

target_link_libraries(
  runCommitDivergenceTests
  commit_divergence_core
  gtest_main
)

gtest_add_tests(
  TARGET runCommitDivergenceTests
)

# --- Test Executable for the interactive TerminalChart ---
add_executable(
  runTerminalChartTests
  tests/test_terminal_chart.cpp
)

target_link_libraries(
  runTerminalChartTests
  commit_divergence_core
  gtest_main
)

gtest_add_tests(
  TARGET runTerminalChartTests
)

# --- Test Executable for configuration files ---
add_executable(
  runConfigTests
  tests/test_config.cpp
)

target_link_libraries(
  runConfigTests
  commit_divergence_core
  gtest_main
)

gtest_add_tests(
  TARGET runConfigTests
)

# --- Test Executable for the cell-level screen renderer ---
add_executable(
  runScreenTests
  tests/test_screen.cpp
)

target_link_libraries(
  runScreenTests
  commit_divergence_core
  gtest_main
)

gtest_add_tests(
  TARGET runScreenTests
)

# --- Test Executable for the JSON report / CI contract (runs the real binary) ---
add_executable(
  runJsonOutputTests
  tests/test_json_output.cpp
)
target_include_directories(runJsonOutputTests PRIVATE include)
target_compile_definitions(runJsonOutputTests PRIVATE CD_BIN="$<TARGET_FILE:CommitDivergence>")
add_dependencies(runJsonOutputTests CommitDivergence)
target_link_libraries(
  runJsonOutputTests
  gtest_main
)
gtest_add_tests(
  TARGET runJsonOutputTests
)

endif() # QUANTA_PULSA_BUILD_TESTS
