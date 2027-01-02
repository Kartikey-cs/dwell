# Builds Dwell's three programs into build\: Dwell-Tracker.exe, viewer.exe and dwell-web.exe.
# MinGW:  cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel && cmake --build build
# MSVC:   cmake -B build && cmake --build build --config MinSizeRel  (not tested)
# Then install with "Install Dwell.cmd", or make a release zip with package.ps1.
cmake_minimum_required(VERSION 3.15)
project(dwell C CXX RC) # RC: the icon and version info (dwell.rc)

add_executable(Dwell-Tracker WIN32 tracker.cpp sqlite3.c tracker.rc)
target_compile_definitions(Dwell-Tracker PRIVATE
	SQLITE_THREADSAFE=0 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_OMIT_LOAD_EXTENSION
	SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE SQLITE_OMIT_PROGRESS_CALLBACK SQLITE_DQS=0)
target_link_libraries(Dwell-Tracker PRIVATE user32 wtsapi32 advapi32 shell32)

if(MSVC)
	set_property(TARGET Dwell-Tracker PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
else()
	target_link_options(Dwell-Tracker PRIVATE -static -s)
endif()

add_executable(viewer WIN32 viewer.cpp sqlite3.c viewer.rc)
target_compile_definitions(viewer PRIVATE
	SQLITE_THREADSAFE=0 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_OMIT_LOAD_EXTENSION
	SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE SQLITE_OMIT_PROGRESS_CALLBACK SQLITE_DQS=0)
target_link_libraries(viewer PRIVATE user32 d2d1 dwrite dwmapi advapi32 shell32 ole32 winmm windowscodecs)

if(MSVC)
	set_property(TARGET viewer PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
else()
	target_link_options(viewer PRIVATE -static -s)
endif()

# Native-messaging host for the browser extension (extension/). A console program: browsers talk to it over stdin.
add_executable(dwell-web web.cpp sqlite3.c web.rc)
target_compile_definitions(dwell-web PRIVATE
	SQLITE_THREADSAFE=0 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_OMIT_LOAD_EXTENSION
	SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE SQLITE_OMIT_PROGRESS_CALLBACK SQLITE_DQS=0)

if(MSVC)
	set_property(TARGET dwell-web PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
else()
	target_link_options(dwell-web PRIVATE -static -s)
endif()
target_link_libraries(dwell-web PRIVATE advapi32 user32 shell32)
