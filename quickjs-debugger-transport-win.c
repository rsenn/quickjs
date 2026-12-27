#ifdef HAVE_QUICKJS_CONFIG_H
#include "quickjs-config.h"
#endif

#ifdef QUICKJS_DEBUGGER

#ifdef __MSYS__
#define __INSIDE_CYGWIN_NET__ 1
#endif

#include "quickjs-debugger.h"

#include <winsock2.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

__stdcall int inet_pton(int, const void*, void*);

struct js_transport_data {
  int handle;
} js_transport_data;

static size_t
js_transport_read(void* udata, char* buffer, size_t length) {
  struct js_transport_data* data = (struct js_transport_data*)udata;
  if(data->handle <= 0)
    return -1;

  if(length == 0)
    return -2;

  if(buffer == NULL)
    return -3;

  ssize_t ret = recv(data->handle, (void*)buffer, length, 0);
  if(ret < 0)
    return -4;

  if(ret == 0)
    return -5;

  if(ret > length)
    return -6;

  return ret;
}

static size_t
js_transport_write(void* udata, const char* buffer, size_t length) {
  struct js_transport_data* data = (struct js_transport_data*)udata;
  if(data->handle <= 0)
    return -1;

  if(length == 0)
    return -2;

  if(buffer == NULL)
    return -3;

  size_t ret = send(data->handle, (const void*)buffer, length, 0);
  if(ret <= 0 || ret > (ssize_t)length)
    return -4;

  return ret;
}

static size_t
js_transport_peek(void* udata) {
  fd_set fds;

  int select_rc;

  struct js_transport_data* data = (struct js_transport_data*)udata;
  if(data->handle <= 0)
    return -1;

  FD_ZERO(&fds);
  FD_SET(data->handle, &fds);

  select_rc = select(data->handle + 1, &fds, NULL, NULL, 0);
  if(select_rc < 0)
    return -2;
  if(select_rc > 1)
    return -3;
  // no data
  if(select_rc == 0)
    return 0;
  // has data
  return 1;
}

static void
js_transport_close(JSRuntime* rt, void* udata) {
  struct js_transport_data* data = (struct js_transport_data*)udata;
  if(data->handle <= 0)
    return;
  closesocket(data->handle);
  data->handle = 0;
  free(udata);
}

/* a failure to attach is reported and the program runs on without a debugger */
static void
js_debugger_error(const char* what, const char* address) {
  fprintf(stderr, "quickjs debugger: cannot %s %s: winsock error %d\n", what, address, WSAGetLastError());
}

/* returns 0 if address is not a usable HOST[:PORT] */
static int
js_debugger_parse_sockaddr(const char* address, struct sockaddr_in* addr) {
  char* port_string = strstr(address, ":");
  int port = 9229;
  char host_string[256];

  if(strlen(address) >= sizeof(host_string))
    return 0;
  strcpy(host_string, address);
  if(port_string) {
    port = atoi(port_string + 1);
    if(port < 0 || port > 65535)
      return 0;
    host_string[port_string - address] = 0;
  }

  struct hostent* host = gethostbyname(host_string);

  memset(addr, 0, sizeof(*addr));
  addr->sin_family = AF_INET;
  addr->sin_port = htons(port);

  if(host)
    memcpy((char*)&addr->sin_addr.s_addr, (char*)host->h_addr, host->h_length);
  else if(inet_pton(AF_INET, host_string, &addr->sin_addr) <= 0)
    return 0;

  return 1;
}

/* returns 0 if winsock cannot be used or the address is invalid */
static int
js_debugger_startup(const char* what, const char* address, struct sockaddr_in* addr) {
  WSADATA d;

  if(WSAStartup(MAKEWORD(2, 2), &d)) {
    fprintf(stderr, "quickjs debugger: cannot %s %s: no winsock\n", what, address);
    return 0;
  }

  if(!js_debugger_parse_sockaddr(address, addr)) {
    fprintf(stderr, "quickjs debugger: cannot %s %s: invalid address\n", what, address);
    return 0;
  }

  return 1;
}

/* without this Nagle's algorithm holds a message that follows another one
   back until the peer's delayed ACK (~40 ms) */
static void
js_transport_nodelay(SOCKET fd) {
  int on = 1;

  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
}

void
js_debugger_connect(JSContext* ctx, const char* address) {
  struct sockaddr_in addr;
  SOCKET client;

  if(!js_debugger_startup("connect to", address, &addr))
    return;

  client = socket(AF_INET, SOCK_STREAM, 0);

  if(client == INVALID_SOCKET || connect(client, (const struct sockaddr*)&addr, sizeof(addr))) {
    js_debugger_error("connect to", address);
    if(client != INVALID_SOCKET)
      closesocket(client);
    return;
  }

  struct js_transport_data* data = (struct js_transport_data*)malloc(sizeof(struct js_transport_data));
  memset(data, 0, sizeof(js_transport_data));
  js_transport_nodelay(client);
  data->handle = client;
  js_debugger_attach(ctx, js_transport_read, js_transport_write, js_transport_peek, js_transport_close, data);
}

void
js_debugger_wait_connection(JSContext* ctx, const char* address) {
  struct sockaddr_in addr;
  SOCKET server, client;
  int exclusive = 1;

  if(!js_debugger_startup("listen on", address, &addr))
    return;

  server = socket(AF_INET, SOCK_STREAM, 0);

  /* SO_REUSEADDR here would share a port that another program listens on */
  if(server == INVALID_SOCKET || setsockopt(server, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&exclusive, sizeof(exclusive)) ||
     bind(server, (struct sockaddr*)&addr, sizeof(addr)) || listen(server, 1)) {
    js_debugger_error("listen on", address);
    if(server != INVALID_SOCKET)
      closesocket(server);
    return;
  }

  struct sockaddr_in client_addr;
  int client_addr_size = sizeof(client_addr);

  client = accept(server, (struct sockaddr*)&client_addr, &client_addr_size);
  if(client == INVALID_SOCKET)
    js_debugger_error("accept on", address);
  closesocket(server);
  if(client == INVALID_SOCKET)
    return;

  struct js_transport_data* data = (struct js_transport_data*)malloc(sizeof(struct js_transport_data));
  memset(data, 0, sizeof(js_transport_data));
  js_transport_nodelay(client);
  data->handle = client;
  js_debugger_attach(ctx, js_transport_read, js_transport_write, js_transport_peek, js_transport_close, data);
}

#endif /* defined(QUICKJS_DEBUGGER) */
