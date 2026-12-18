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

add_library(brake_core STATIC core/safe_retry.cpp core/budget.cpp core/retry_policy.cpp core/admission.cpp)
target_link_libraries(brake_core PUBLIC brake_util)

add_library(brake_sidecar_lib STATIC sidecar/upstream.cpp sidecar/http_server.cpp)
target_link_libraries(brake_sidecar_lib PUBLIC brake_net brake_proto brake_core brake_util)

add_executable(brake_sidecar sidecar/sidecar_main.cpp)
target_link_libraries(brake_sidecar PRIVATE brake_sidecar_lib)

# ---- testbed (M2) ----
add_library(brake_testbed STATIC testbed/blocking_client.cpp)
target_link_libraries(brake_testbed PUBLIC brake_net brake_proto)

add_executable(brake_loadgen testbed/loadgen.cpp)
target_link_libraries(brake_loadgen PRIVATE brake_net brake_proto brake_util)

add_executable(brake_tier testbed/tier.cpp)
target_link_libraries(brake_tier PRIVATE brake_testbed Threads::Threads)
find_path(PG_INCLUDE libpq-fe.h HINTS /opt/homebrew/opt/libpq/include /usr/include/postgresql)
find_library(PG_LIB pq HINTS /opt/homebrew/opt/libpq/lib)
if(PG_INCLUDE AND PG_LIB)
  target_compile_definitions(brake_tier PRIVATE BRAKE_HAVE_PG)
  target_include_directories(brake_tier SYSTEM PRIVATE ${PG_INCLUDE})
  target_link_libraries(brake_tier PRIVATE ${PG_LIB})
else()
  message(WARNING "libpq not found: bottom tier will be built without PostgreSQL")
endif()
