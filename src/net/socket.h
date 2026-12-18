#pragma once
// Thin POSIX socket helpers (portable across macOS and Linux). No event-API includes here.
#include <cstdint>
#include <string>

namespace brake::net {

bool set_nonblocking(int fd);
void set_nodelay(int fd);
void ignore_sigpipe();
// Returns a non-blocking listening fd or -1. port 0 picks a free port; *bound receives it.
int listen_tcp(const std::string& host, uint16_t port, int backlog, uint16_t* bound);
// Non-blocking accept: fd, or -1 (EAGAIN or error).
int accept_nb(int listen_fd);
// Starts a non-blocking connect; returns fd (connect may be in progress) or -1.
int connect_nb(const std::string& host, uint16_t port);
// After writability on a connecting fd: 0 if connected, else errno value.
int connect_result(int fd);
// Close with RST (SO_LINGER 0): used when abandoning a connection, avoids TIME_WAIT buildup.
void close_abort(int fd);
// Raise RLIMIT_NOFILE soft limit toward the hard limit (best effort); returns the new limit.
long raise_fd_limit(long want);

}  // namespace brake::net
