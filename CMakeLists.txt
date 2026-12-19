cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(gcb-mobile VERSION 1.0.0)

add_library(${PROJECT_NAME} SHARED src/main.cpp src/Clickpack.cpp src/Menu.cpp src/Db.cpp src/Mixer.cpp)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not defined")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})

set(IMGUI_VERSION "v1.92.3")
set(IMGUI_ILL_HANDLE_TOUCHES ON CACHE BOOL "" FORCE)
CPMAddPackage("gh:matcool/gd-imgui-cocos#934958c68b1f050a8976d893584fa71368c1df1f")
target_link_libraries(${PROJECT_NAME} imgui-cocos ${CMAKE_DL_LIBS})
