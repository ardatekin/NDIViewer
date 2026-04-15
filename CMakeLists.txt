cmake_minimum_required(VERSION 3.16)

project(ndiViewer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
#set(CMAKE_BUILD_TYPE Debug)
#set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -O0")

find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia) 

qt_standard_project_setup()

qt_add_executable(ndiViewer
    main.cpp
    ndimainwindow.cpp
    ndimainwindow.h
    sourcediscoveryworker.cpp
    ndimainwindow.ui
)

target_include_directories(ndiViewer PRIVATE ./NDI/include)
target_link_libraries(ndiViewer PRIVATE Qt6::Widgets Qt6::Multimedia ${CMAKE_SOURCE_DIR}/NDI/lib/x86_64-linux-gnu/libndi.so)
