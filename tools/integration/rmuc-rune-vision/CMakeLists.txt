cmake_minimum_required(VERSION 3.20)
project(rmsim_rune_vision LANGUAGES CXX)

find_package(Eigen3 CONFIG REQUIRED)
find_package(OpenCV CONFIG REQUIRED)
set(UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/hwauto_buff2026")
# Expose the fitter's existing counter in a build-tree copy of the pinned header.
set(TRACKER_HEADER "${UPSTREAM}/include/buff_algo/tracker/buff_tracker.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TRACKER_HEADER}")
file(READ "${TRACKER_HEADER}" TRACKER_TEXT)
foreach(ANCHOR IN ITEMS "    bool ransac_ready() const;" "    StatusType status() const;")
    string(FIND "${TRACKER_TEXT}" "${ANCHOR}" ANCHOR_OFFSET)
    if(ANCHOR_OFFSET EQUAL -1)
        message(FATAL_ERROR "Pinned rune tracker header changed: ${ANCHOR}")
    endif()
endforeach()
string(REPLACE "    bool ransac_ready() const;"
    "    bool ransac_ready() const;\n    int rmsim_fit_inliers() const { return ransac_->best_result_.inliers; }"
    TRACKER_TEXT "${TRACKER_TEXT}")
string(REPLACE "    StatusType status() const;"
    "    StatusType status() const;\n    int rmsim_fit_inliers() const { return big_buff_observer_->rmsim_fit_inliers(); }"
    TRACKER_TEXT "${TRACKER_TEXT}")
set(TRACKER_OBSERVER_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/observer-include")
file(WRITE "${TRACKER_OBSERVER_INCLUDE}/buff_algo/tracker/buff_tracker.hpp" "${TRACKER_TEXT}")
add_library(rmsim_rune_vision SHARED
    vision.cpp
    ${UPSTREAM}/src/detector/detector_common.cpp
    ${UPSTREAM}/src/locate/buff_pnp_solver.cpp
    ${UPSTREAM}/src/selector/buff_selector.cpp
    ${UPSTREAM}/src/tracker/buff_tracker.cpp
    ${UPSTREAM}/src/tracker/kalman_filter.cpp
    ${UPSTREAM}/src/tracker/ransac_filter.cpp
    ${UPSTREAM}/src/tracker/tracker_status.cpp
    ${UPSTREAM}/src/predictor/buff_predictor.cpp)
target_compile_features(rmsim_rune_vision PRIVATE cxx_std_20)
target_include_directories(rmsim_rune_vision PRIVATE ${TRACKER_OBSERVER_INCLUDE} ${UPSTREAM}/include)
target_link_libraries(rmsim_rune_vision PRIVATE Eigen3::Eigen ${OpenCV_LIBS})
if(MSVC)
    target_compile_options(rmsim_rune_vision PRIVATE /utf-8)
    target_compile_definitions(rmsim_rune_vision PRIVATE _USE_MATH_DEFINES)
endif()
if(OpenCV_VERSION VERSION_GREATER_EQUAL 5)
    if(MSVC)
        target_compile_options(rmsim_rune_vision PRIVATE /FIopencv2/geometry/3d.hpp)
    else()
        target_compile_options(rmsim_rune_vision PRIVATE -include opencv2/geometry/3d.hpp)
    endif()
endif()
