cmake_minimum_required(VERSION 3.22.1)
project(srtla_android LANGUAGES C CXX)

# Build the existing SRTLA sender and its shared helpers into the JNI library.
# ANDROID is explicitly defined because the upstream fork guards its Android
# socket/JNI integration with #ifdef ANDROID (the NDK defines __ANDROID__).
add_library(srtla_android SHARED
    srtla_android_jni.cpp
)

# The source tree is: repository-root/srtla and repository-root/srtla-lib.
get_filename_component(REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)

target_sources(srtla_android PRIVATE
    "${REPOSITORY_ROOT}/srtla/srtla_send.c"
    "${REPOSITORY_ROOT}/srtla/common.c"
)

target_include_directories(srtla_android PRIVATE
    "${REPOSITORY_ROOT}/srtla"
)

target_compile_definitions(srtla_android PRIVATE ANDROID=1 VERSION=\"SUCPRO-5G-BONDING\")
target_compile_features(srtla_android PRIVATE c_std_11 cxx_std_17)

find_library(android-log-lib log REQUIRED)
target_link_libraries(srtla_android PRIVATE ${android-log-lib})

set_target_properties(srtla_android PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)
