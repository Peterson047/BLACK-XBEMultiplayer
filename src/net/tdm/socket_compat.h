#pragma once
// Winsock/POSIX socket portability shared by the TDM TLS transport (server
// and client). Mirrors the abstraction already established in discovery.cpp.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <cstddef>

namespace net::tdm {
#ifdef _WIN32
using NativeSocket=SOCKET;
using socklen_t=int;
using PollFd=WSAPOLLFD;
constexpr NativeSocket kInvalidSocket=INVALID_SOCKET;
constexpr int kStreamType=SOCK_STREAM;  // no SOCK_CLOEXEC equivalent; handles aren't inherited by default
inline void CloseSocket(NativeSocket fd){closesocket(fd);}
inline bool Nonblocking(NativeSocket fd){u_long one=1;return ioctlsocket(fd,FIONBIO,&one)==0;}
inline int Poll(PollFd* fds,size_t count,int timeout_ms){return WSAPoll(fds,ULONG(count),timeout_ms);}
inline int LastError(){return WSAGetLastError();}
constexpr int kInterrupted=-1;  // WSAPoll has no EINTR analogue; never matches
constexpr int kInProgress=WSAEWOULDBLOCK;
inline bool StartSockets(){static const bool started=[]{WSADATA data;return WSAStartup(MAKEWORD(2,2),&data)==0;}();return started;}
#else
using NativeSocket=int;
using PollFd=pollfd;
constexpr NativeSocket kInvalidSocket=-1;
constexpr int kStreamType=SOCK_STREAM|SOCK_CLOEXEC;
inline void CloseSocket(NativeSocket fd){::close(fd);}
inline bool Nonblocking(NativeSocket fd){return fcntl(fd,F_SETFL,fcntl(fd,F_GETFL,0)|O_NONBLOCK)>=0;}
inline int Poll(PollFd* fds,size_t count,int timeout_ms){return poll(fds,nfds_t(count),timeout_ms);}
inline int LastError(){return errno;}
constexpr int kInterrupted=EINTR;
constexpr int kInProgress=EINPROGRESS;
inline bool StartSockets(){return true;}
#endif
}
