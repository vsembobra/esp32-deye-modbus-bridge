#pragma once
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <fcntl.h>

int lwip_socket(int, int, int);
int lwip_bind(int, const sockaddr*, socklen_t);
int lwip_listen(int, int);
int lwip_accept(int, sockaddr*, socklen_t*);
int lwip_fcntl(int, int, int);
int lwip_setsockopt(int, int, int, const void*, socklen_t);
int lwip_close(int);
int lwip_recv(int, void*, size_t, int);
int lwip_send(int, const void*, size_t, int);
