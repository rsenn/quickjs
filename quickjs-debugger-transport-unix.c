#ifdef HAVE_QUICKJS_CONFIG_H
#include "quickjs-config.h"
#else 
#error No quickjs-config.h
#endif

#ifdef QUICKJS_DEBUGGER
#include "quickjs-debugger.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <string.h>
#ifdef HAVE_NETDB_H
#include <netdb.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <poll.h>
#include <arpa/inet.h>
#include <signal.h>
#include <errno.h>

#ifndef SO_REUSEADDR
#define SO_REUSEADDR 0
#endif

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

  ssize_t ret = read(data->handle, (void*)buffer, length);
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

  size_t ret = write(data->handle, (const void*)buffer, length);
  if(ret <= 0 || ret > (ssize_t)length)
    return -4;

  return ret;
}

static size_t
js_transport_peek(void* udata) {
  struct pollfd fds[1];
  int poll_rc;

  struct js_transport_data* data = (struct js_transport_data*)udata;
  if(data->handle <= 0)
    return -1;

  fds[0].fd = data->handle;
  fds[0].events = POLLIN;
  fds[0].revents = 0;

  poll_rc = poll(fds, 1, 0);
  if(poll_rc < 0)
    return -2;
  if(poll_rc > 1)
    return -3;
  // no data
  if(poll_rc == 0)
    return 0;
  // has data
  return 1;
}

static void
js_transport_close(JSRuntime* rt, void* udata) {
  struct js_transport_data* data = (struct js_transport_data*)udata;
  if(data->handle <= 0)
    return;
  close(data->handle);
  data->handle = 0;
  free(udata);
}

/* a failure to attach is reported and the program runs on without a debugger */
static void
js_debugger_error(const char* what, const char* address, const char* reason) {
  fprintf(stderr, "quickjs debugger: cannot %s %s: %s\n", what, address, reason);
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

  {
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port = htons(port);
    addr->sin_addr.s_addr = 0;

#ifdef HAVE_GETHOSTBYNAME
    {
      struct hostent* host = gethostbyname(host_string);
      if(!host)
        return 0;

      memcpy((char*)&addr->sin_addr.s_addr, (char*)host->h_addr, host->h_length);
    }
#elif defined(HAVE_INET_PTON)
    if(inet_pton(AF_INET, host_string, &addr->sin_addr) <= 0)
      return 0;
#else
# error No host name lookup
#endif
    return 1;
  }
}

/* without this Nagle's algorithm holds a message that follows another one
   back until the peer's delayed ACK (~40 ms) */
static void
js_transport_nodelay(int fd) {
  int on = 1;

  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

void
js_debugger_connect(JSContext* ctx, const char* address) {
  struct sockaddr_in addr;
  int client;

  if(!js_debugger_parse_sockaddr(address, &addr)) {
    js_debugger_error("connect to", address, "invalid address");
    return;
  }

  client = socket(AF_INET, SOCK_STREAM, 0);

  if(client < 0 || connect(client, (const struct sockaddr*)&addr, sizeof(addr)) < 0) {
    js_debugger_error("connect to", address, strerror(errno));
    if(client >= 0)
      close(client);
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
  int server, reuseAddress = 1;

  if(!js_debugger_parse_sockaddr(address, &addr)) {
    js_debugger_error("listen on", address, "invalid address");
    return;
  }

  signal(SIGPIPE, SIG_IGN);

  server = socket(AF_INET, SOCK_STREAM, 0);

  if(server < 0 || setsockopt(server, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuseAddress, sizeof(reuseAddress)) < 0 ||
     bind(server, (struct sockaddr*)&addr, sizeof(addr)) < 0 || listen(server, 1) < 0) {
    js_debugger_error("listen on", address, strerror(errno));
    if(server >= 0)
      close(server);
    return;
  }

  {
    /* report the actual port (needed when 0 was requested) */
    struct sockaddr_in bound;
    socklen_t bound_len = sizeof(bound);
    if(getsockname(server, (struct sockaddr*)&bound, &bound_len) == 0)
      fprintf(stderr, "quickjs debugger waiting for connection on %s:%d (pid %d)\n", inet_ntoa(bound.sin_addr), ntohs(bound.sin_port), (int)getpid());
  }

  struct sockaddr_in client_addr;
  socklen_t client_addr_size = (socklen_t)sizeof(addr);
  int client = accept(server, (struct sockaddr*)&client_addr, &client_addr_size);
  if(client < 0)
    js_debugger_error("accept on", address, strerror(errno));
  close(server);
  if(client < 0)
    return;

  struct js_transport_data* data = (struct js_transport_data*)malloc(sizeof(struct js_transport_data));
  memset(data, 0, sizeof(js_transport_data));
  js_transport_nodelay(client);
  data->handle = client;
  js_debugger_attach(ctx, js_transport_read, js_transport_write, js_transport_peek, js_transport_close, data);
}

#endif /* defined(QUICKJS_DEBUGGER) */
