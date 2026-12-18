add_library(brake_util STATIC util/metrics.cpp)
target_include_directories(brake_util PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(brake_net STATIC net/loop_base.cpp net/socket.cpp)
if(APPLE)
  target_sources(brake_net PRIVATE net/kqueue_loop.cpp)
elseif(UNIX)
  message(FATAL_ERROR "Linux epoll backend is a future milestone (docs/linux-port.md)")
endif()
target_link_libraries(brake_net PUBLIC brake_util)

add_library(brake_proto STATIC proto/http.cpp proto/codec.cpp)
target_link_libraries(brake_proto PUBLIC brake_util)
