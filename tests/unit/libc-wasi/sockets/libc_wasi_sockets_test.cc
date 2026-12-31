/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/*
 * The socket calls of libc-wasi, the address pool and the name lookup list.
 *
 * Each call goes through the guest, and a socket of the host checks what it
 * did: it is the peer of a connection, or it reads the socket of the guest
 * itself. Only the loopback is used, on ports that the system gives.
 */

#include "gtest/gtest.h"
#include "test_helper.h"

#include "bh_read_file.h"
#include "platform_api_extension.h"
#include "platform_wasi_types.h"
#include "wasm_export.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

/* Where the arguments and results live in the memory of the guest */
const uint32_t FD_OUT = 0x10;
const uint32_t LEN_OUT = 0x20;
const uint32_t FLAGS_OUT = 0x30;
const uint32_t OPT_OUT = 0x40;
const uint32_t OPT2_OUT = 0x50;
const uint32_t ADDR = 0x100;
const uint32_t ADDR_OUT = 0x200;
const uint32_t IOVS = 0x300;
const uint32_t HOST_NAME = 0x400;
const uint32_t SERVICE = 0x500;
const uint32_t HINTS = 0x600;
const uint32_t DATA = 0x1000;
const uint32_t MEMORY_END = 0x10000;

/* The guest has only the three standard fds and the sockets it opens */
const uint32_t NOT_A_SOCKET = 0;
const uint32_t BAD_FD = 1000;

/* A call that should find its data waiting fails after this, not hangs */
const int PATIENCE_S = 10;

std::string
with_port(const std::string &ip, uint16_t port)
{
    return ip + " port " + std::to_string(port);
}

/* A socket of the host, or the host's view of one of the guest */
class HostSocket
{
  private:
    int fd_;
    bool owned_;

  public:
    HostSocket(int fd, bool owned)
      : fd_(fd)
      , owned_(owned)
    {
        struct timeval patience = { PATIENCE_S, 0 };
        EXPECT_GE(fd, 0) << strerror(errno);
        if (owned)
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience,
                       sizeof(patience));
    }
    HostSocket(int family, int type)
      : HostSocket(socket(family, type, 0), true)
    {
    }
    HostSocket(HostSocket &&other)
      : fd_(other.fd_)
      , owned_(other.owned_)
    {
        other.owned_ = false;
    }
    HostSocket(const HostSocket &) = delete;
    ~HostSocket()
    {
        if (owned_)
            close(fd_);
    }

    int fd() const { return fd_; }

    int option(int level, int name) const
    {
        int value = -1;
        socklen_t size = sizeof(value);
        EXPECT_EQ(getsockopt(fd_, level, name, &value, &size), 0)
            << strerror(errno);
        return value;
    }

    void set_option(int level, int name, int value) const
    {
        EXPECT_EQ(setsockopt(fd_, level, name, &value, sizeof(value)), 0)
            << strerror(errno);
    }
};

/* Turn the textual `ip` into a socket address. Returns its size. */
socklen_t
parse_ip(const std::string &ip, uint16_t port, struct sockaddr_storage *out)
{
    struct sockaddr_in *v4 = (struct sockaddr_in *)out;
    struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)out;

    memset(out, 0, sizeof(*out));
    if (inet_pton(AF_INET, ip.c_str(), &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        v4->sin_port = htons(port);
        return sizeof(*v4);
    }
    EXPECT_EQ(inet_pton(AF_INET6, ip.c_str(), &v6->sin6_addr), 1) << ip;
    v6->sin6_family = AF_INET6;
    v6->sin6_port = htons(port);
    return sizeof(*v6);
}

std::string
describe(const struct sockaddr_storage &addr)
{
    char ip[INET6_ADDRSTRLEN] = { 0 };

    if (addr.ss_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)&addr;
        inet_ntop(AF_INET, &v4->sin_addr, ip, sizeof(ip));
        return with_port(ip, ntohs(v4->sin_port));
    }
    const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)&addr;
    inet_ntop(AF_INET6, &v6->sin6_addr, ip, sizeof(ip));
    return with_port(ip, ntohs(v6->sin6_port));
}

std::string
name_of(const HostSocket &socket)
{
    struct sockaddr_storage addr = {};
    socklen_t size = sizeof(addr);
    EXPECT_EQ(getsockname(socket.fd(), (struct sockaddr *)&addr, &size), 0);
    return describe(addr);
}

uint16_t
port_of(const HostSocket &socket)
{
    struct sockaddr_storage addr = {};
    socklen_t size = sizeof(addr);
    EXPECT_EQ(getsockname(socket.fd(), (struct sockaddr *)&addr, &size), 0);
    /* The port is at the same place in both families */
    return ntohs(((struct sockaddr_in *)&addr)->sin_port);
}

void
bind_to(const HostSocket &socket, const std::string &ip)
{
    struct sockaddr_storage addr;
    socklen_t size = parse_ip(ip, 0, &addr);
    ASSERT_EQ(bind(socket.fd(), (struct sockaddr *)&addr, size), 0)
        << strerror(errno);
}

std::string
receive(const HostSocket &socket)
{
    char data[256];
    ssize_t size = recv(socket.fd(), data, sizeof(data), 0);
    EXPECT_GE(size, 0) << strerror(errno);
    return size < 0 ? "" : std::string(data, size);
}

bool
host_has_ipv6()
{
    struct sockaddr_storage addr;
    socklen_t size = parse_ip("::1", 0, &addr);
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    bool bound = fd >= 0 && bind(fd, (struct sockaddr *)&addr, size) == 0;
    if (fd >= 0)
        close(fd);
    return bound;
}

#define SKIP_WITHOUT_IPV6()                                         \
    do {                                                            \
        if (!host_has_ipv6())                                       \
            GTEST_SKIP() << "this machine has no IPv6 on loopback"; \
    } while (0)

/* An instance of sockets.wasm, with an address pool and a lookup list */
class Guest
{
  private:
    wasm_module_t module_ = nullptr;
    wasm_module_inst_t inst_ = nullptr;
    wasm_exec_env_t exec_env_ = nullptr;
    std::vector<uint8_t> bytes_;
    /* The module keeps the pointers it is given */
    std::vector<const char *> pool_;
    std::vector<const char *> lookup_;
    std::string error_;

  public:
    Guest(std::vector<const char *> pool, std::vector<const char *> lookup = {},
          bool by_instantiation_args = false)
      : pool_(pool)
      , lookup_(lookup)
    {
        char error[256] = { 0 };
        uint32_t size = 0;
        std::string path = get_test_binary_dir() + "/sockets.wasm";
        char *file = bh_read_file_to_buffer(path.c_str(), &size);

        if (!file) {
            ADD_FAILURE() << "cannot read " << path;
            return;
        }
        bytes_.assign(file, file + size);
        wasm_runtime_free(file);

        module_ = wasm_runtime_load(bytes_.data(), size, error, sizeof(error));
        if (!module_) {
            ADD_FAILURE() << error;
            return;
        }

        if (by_instantiation_args) {
            struct InstantiationArgs2 *args;
            if (!wasm_runtime_instantiation_args_create(&args)) {
                ADD_FAILURE() << "cannot create the instantiation args";
                return;
            }
            wasm_runtime_instantiation_args_set_default_stack_size(args, 8192);
            wasm_runtime_instantiation_args_set_wasi_addr_pool(
                args, pool_.data(), pool_.size());
            wasm_runtime_instantiation_args_set_wasi_ns_lookup_pool(
                args, lookup_.data(), lookup_.size());
            inst_ = wasm_runtime_instantiate_ex2(module_, args, error,
                                                 sizeof(error));
            wasm_runtime_instantiation_args_destroy(args);
        }
        else {
            /* NOT_A_SOCKET is /dev/null, and not what the test was given */
            wasm_runtime_set_wasi_args_ex(module_, NULL, 0, NULL, 0, NULL, 0,
                                          NULL, 0, open("/dev/null", O_RDWR),
                                          -1, -1);
            wasm_runtime_set_wasi_addr_pool(module_, pool_.data(),
                                            pool_.size());
            wasm_runtime_set_wasi_ns_lookup_pool(module_, lookup_.data(),
                                                 lookup_.size());
            inst_ = wasm_runtime_instantiate(module_, 8192, 0, error,
                                             sizeof(error));
        }
        error_ = error;
        if (inst_)
            exec_env_ = wasm_runtime_create_exec_env(inst_, 8192);
    }
    Guest(const Guest &) = delete;
    ~Guest()
    {
        if (exec_env_)
            wasm_runtime_destroy_exec_env(exec_env_);
        if (inst_)
            wasm_runtime_deinstantiate(inst_);
        if (module_)
            wasm_runtime_unload(module_);
    }

    bool instantiated() const { return exec_env_ != nullptr; }
    const std::string &error() const { return error_; }

    template<typename T>
    T *at(uint32_t offset)
    {
        return (T *)wasm_runtime_addr_app_to_native(inst_, offset);
    }

    /* Call the export, and say what it trapped with, or "" */
    std::string trap_of(const char *name, std::vector<uint32_t> args,
                        uint32_t *result = nullptr)
    {
        wasm_function_inst_t func =
            wasm_runtime_lookup_function(inst_, wasm_name_of(name));
        if (!func)
            return std::string("no export ") + name;

        uint32_t argc = args.size();
        if (!wasm_runtime_call_wasm(exec_env_, func, argc, args.data())) {
            std::string trap = wasm_runtime_get_exception(inst_);
            wasm_runtime_clear_exception(inst_);
            return trap;
        }
        if (result)
            *result = args[0];
        return "";
    }

    /* Call the export, and return the WASI errno that it gives */
    uint32_t call(const char *name, std::vector<uint32_t> args)
    {
        uint32_t result = UINT32_MAX;
        EXPECT_EQ(trap_of(name, args, &result), "") << name;
        return result;
    }

    void put_text(uint32_t offset, const std::string &text)
    {
        memcpy(at<char>(offset), text.c_str(), text.size() + 1);
    }

    void put_ip(__wasi_addr_type_t *kind, __wasi_addr_ip4_t *ip4,
                __wasi_addr_ip6_t *ip6, const std::string &ip)
    {
        struct sockaddr_storage addr;
        parse_ip(ip, 0, &addr);
        if (addr.ss_family == AF_INET) {
            *kind = IPv4;
            memcpy(ip4, &((struct sockaddr_in *)&addr)->sin_addr, 4);
        }
        else {
            uint16_t parts[8];
            *kind = IPv6;
            memcpy(parts, &((struct sockaddr_in6 *)&addr)->sin6_addr, 16);
            *ip6 = { ntohs(parts[0]), ntohs(parts[1]), ntohs(parts[2]),
                     ntohs(parts[3]), ntohs(parts[4]), ntohs(parts[5]),
                     ntohs(parts[6]), ntohs(parts[7]) };
        }
    }

    void put_addr(uint32_t offset, const std::string &ip, uint16_t port)
    {
        __wasi_addr_t *addr = at<__wasi_addr_t>(offset);
        put_ip(&addr->kind, &addr->addr.ip4.addr, &addr->addr.ip6.addr, ip);
        if (addr->kind == IPv4)
            addr->addr.ip4.port = port;
        else
            addr->addr.ip6.port = port;
    }

    std::string addr_at(uint32_t offset)
    {
        const __wasi_addr_t *addr = at<__wasi_addr_t>(offset);
        char ip[INET6_ADDRSTRLEN] = { 0 };

        if (addr->kind == IPv4) {
            inet_ntop(AF_INET, &addr->addr.ip4.addr, ip, sizeof(ip));
            return with_port(ip, addr->addr.ip4.port);
        }
        EXPECT_EQ(addr->kind, (uint32_t)IPv6);
        const __wasi_addr_ip6_t &n = addr->addr.ip6.addr;
        uint16_t parts[8] = { htons(n.n0), htons(n.n1), htons(n.n2),
                              htons(n.n3), htons(n.h0), htons(n.h1),
                              htons(n.h2), htons(n.h3) };
        inet_ntop(AF_INET6, parts, ip, sizeof(ip));
        return with_port(ip, addr->addr.ip6.port);
    }

    /* Describe buffers of these sizes, one after the other from DATA on */
    uint32_t put_iovs(std::vector<uint32_t> sizes)
    {
        uint32_t *iov = at<uint32_t>(IOVS);
        uint32_t offset = DATA;
        for (uint32_t size : sizes) {
            *iov++ = offset;
            *iov++ = size;
            offset += size;
        }
        return sizes.size();
    }

    uint32_t len_out() { return *at<uint32_t>(LEN_OUT); }
    std::string data(uint32_t size)
    {
        return std::string(at<char>(DATA), size);
    }
};

/* A socket of the guest: its fd there, and the host's view of it */
struct GuestSocket {
    uint32_t fd;
    HostSocket host;
};

class SocketsTest : public testing::Test
{
  protected:
    WasmRuntimeRAII<4 * 1024 * 1024> runtime;

    /* Run a call that makes one socket. POSIX gives it the lowest free fd of
     * the host, so the test knows which one it is. */
    GuestSocket socket_from(Guest &guest, const char *call,
                            std::vector<uint32_t> args)
    {
        int host_fd = dup(STDERR_FILENO);
        struct stat info;

        close(host_fd);
        EXPECT_EQ(guest.call(call, args), __WASI_ESUCCESS);
        EXPECT_EQ(fstat(host_fd, &info), 0);
        EXPECT_TRUE(S_ISSOCK(info.st_mode));
        return { *guest.at<uint32_t>(FD_OUT), HostSocket(host_fd, false) };
    }

    GuestSocket open_socket(Guest &guest, int family, int type)
    {
        return socket_from(
            guest, "sock_open",
            { 0, (uint32_t)(family == AF_INET ? INET4 : INET6),
              (uint32_t)(type == SOCK_STREAM ? SOCKET_STREAM : SOCKET_DGRAM),
              FD_OUT });
    }

    void be_patient(const GuestSocket &socket)
    {
        struct timeval patience = { PATIENCE_S, 0 };
        ASSERT_EQ(setsockopt(socket.host.fd(), SOL_SOCKET, SO_RCVTIMEO,
                             &patience, sizeof(patience)),
                  0);
    }
};

/* The traffic, over each family */
class SocketTrafficTest
  : public SocketsTest
  , public testing::WithParamInterface<int>
{
  protected:
    int family = GetParam();
    std::string ip = family == AF_INET ? "127.0.0.1" : "::1";
    Guest guest{ { "127.0.0.1/32", "::1/128" } };

    void SetUp() override
    {
        if (family == AF_INET6)
            SKIP_WITHOUT_IPV6();
        ASSERT_TRUE(guest.instantiated()) << guest.error();
    }

    void expect_echo(const GuestSocket &socket, const HostSocket &peer)
    {
        /* The two buffers are sent as one run of bytes */
        guest.put_text(DATA, "from the guest");
        EXPECT_EQ(
            guest.call("sock_send", { socket.fd, IOVS, guest.put_iovs({ 5, 9 }),
                                      0, LEN_OUT }),
            __WASI_ESUCCESS);
        EXPECT_EQ(guest.len_out(), 14u);
        EXPECT_EQ(receive(peer), "from the guest");

        /* fd_write sends on a socket as well, an empty buffer included */
        guest.put_text(DATA, "by fd_write");
        EXPECT_EQ(
            guest.call("fd_write", { socket.fd, IOVS,
                                     guest.put_iovs({ 3, 0, 8 }), LEN_OUT }),
            __WASI_ESUCCESS);
        EXPECT_EQ(guest.len_out(), 11u);
        EXPECT_EQ(receive(peer), "by fd_write");

        /* What arrives fills the first buffers, and the rest stays as is */
        memset(guest.at<char>(DATA), '.', 32);
        ASSERT_EQ(send(peer.fd(), "from the host", 13, 0), 13);
        EXPECT_EQ(guest.call("sock_recv",
                             { socket.fd, IOVS, guest.put_iovs({ 4, 5, 20 }), 0,
                               LEN_OUT, FLAGS_OUT }),
                  __WASI_ESUCCESS);
        EXPECT_EQ(guest.len_out(), 13u);
        EXPECT_EQ(guest.data(16), "from the host...");
    }
};

INSTANTIATE_TEST_SUITE_P(Families, SocketTrafficTest,
                         testing::Values(AF_INET, AF_INET6),
                         [](const testing::TestParamInfo<int> &info) {
                             return info.param == AF_INET ? "IPv4" : "IPv6";
                         });

TEST_P(SocketTrafficTest, OpenGivesTheKindAskedFor)
{
    for (int type : { SOCK_STREAM, SOCK_DGRAM }) {
        GuestSocket socket = open_socket(guest, family, type);
        EXPECT_EQ(socket.host.option(SOL_SOCKET, SO_DOMAIN), family);
        EXPECT_EQ(socket.host.option(SOL_SOCKET, SO_TYPE), type);
    }
}

TEST_P(SocketTrafficTest, TcpServer)
{
    GuestSocket server = open_socket(guest, family, SOCK_STREAM);
    be_patient(server);

    guest.put_addr(ADDR, ip, 0);
    EXPECT_EQ(guest.call("sock_bind", { server.fd, ADDR }), __WASI_ESUCCESS);
    EXPECT_EQ(guest.call("sock_listen", { server.fd, 1 }), __WASI_ESUCCESS);
    EXPECT_EQ(server.host.option(SOL_SOCKET, SO_ACCEPTCONN), 1);

    /* The guest learns here which port it got */
    EXPECT_EQ(guest.call("sock_addr_local", { server.fd, ADDR_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.addr_at(ADDR_OUT), name_of(server.host));
    EXPECT_NE(port_of(server.host), 0);

    HostSocket client(family, SOCK_STREAM);
    struct sockaddr_storage addr;
    socklen_t size = parse_ip(ip, port_of(server.host), &addr);
    ASSERT_EQ(connect(client.fd(), (struct sockaddr *)&addr, size), 0)
        << strerror(errno);

    GuestSocket accepted =
        socket_from(guest, "sock_accept", { server.fd, 0, FD_OUT });
    EXPECT_NE(accepted.fd, server.fd);
    EXPECT_EQ(guest.call("sock_addr_remote", { accepted.fd, ADDR_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.addr_at(ADDR_OUT), name_of(client));

    be_patient(accepted);
    expect_echo(accepted, client);

    /* The client sees the end of what the guest sends */
    EXPECT_EQ(guest.call("sock_shutdown",
                         { accepted.fd, __WASI_SHUT_RD | __WASI_SHUT_WR }),
              __WASI_ESUCCESS);
    EXPECT_EQ(receive(client), "");
}

TEST_P(SocketTrafficTest, TcpClient)
{
    HostSocket server(family, SOCK_STREAM);
    bind_to(server, ip);
    ASSERT_EQ(listen(server.fd(), 1), 0);

    GuestSocket client = open_socket(guest, family, SOCK_STREAM);
    be_patient(client);
    guest.put_addr(ADDR, ip, port_of(server));
    EXPECT_EQ(guest.call("sock_connect", { client.fd, ADDR }), __WASI_ESUCCESS);

    struct sockaddr_storage addr = {};
    socklen_t size = sizeof(addr);
    HostSocket accepted(accept(server.fd(), (struct sockaddr *)&addr, &size),
                        true);
    EXPECT_EQ(guest.call("sock_addr_local", { client.fd, ADDR_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.addr_at(ADDR_OUT), describe(addr));
    EXPECT_EQ(guest.call("sock_addr_remote", { client.fd, ADDR_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.addr_at(ADDR_OUT), name_of(server));

    expect_echo(client, accepted);

    EXPECT_EQ(guest.call("sock_connect", { client.fd, ADDR }), __WASI_EISCONN);

    /* The end of the stream is a receive of no bytes */
    ASSERT_EQ(shutdown(accepted.fd(), SHUT_WR), 0);
    EXPECT_EQ(guest.call("sock_recv", { client.fd, IOVS, guest.put_iovs({ 8 }),
                                        0, LEN_OUT, FLAGS_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.len_out(), 0u);

    EXPECT_EQ(guest.call("fd_close", { client.fd }), __WASI_ESUCCESS);
    EXPECT_EQ(guest.call("sock_addr_local", { client.fd, ADDR_OUT }),
              __WASI_EBADF);
}

TEST_P(SocketTrafficTest, Udp)
{
    HostSocket peer(family, SOCK_DGRAM);
    bind_to(peer, ip);

    GuestSocket socket = open_socket(guest, family, SOCK_DGRAM);
    be_patient(socket);
    guest.put_addr(ADDR, ip, 0);
    EXPECT_EQ(guest.call("sock_bind", { socket.fd, ADDR }), __WASI_ESUCCESS);

    guest.put_addr(ADDR, ip, port_of(peer));
    guest.put_text(DATA, "a datagram");
    EXPECT_EQ(
        guest.call("sock_send_to", { socket.fd, IOVS, guest.put_iovs({ 2, 8 }),
                                     0, ADDR, LEN_OUT }),
        __WASI_ESUCCESS);
    EXPECT_EQ(guest.len_out(), 10u);

    char data[32];
    struct sockaddr_storage from = {};
    socklen_t size = sizeof(from);
    ASSERT_EQ(recvfrom(peer.fd(), data, sizeof(data), 0,
                       (struct sockaddr *)&from, &size),
              10);
    EXPECT_EQ(std::string(data, 10), "a datagram");
    EXPECT_EQ(describe(from), name_of(socket.host));

    memset(guest.at<char>(DATA), '.', 32);
    ASSERT_EQ(
        sendto(peer.fd(), "an answer", 9, 0, (struct sockaddr *)&from, size),
        9);
    EXPECT_EQ(guest.call("sock_recv_from",
                         { socket.fd, IOVS, guest.put_iovs({ 6, 6 }), 0,
                           ADDR_OUT, LEN_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.len_out(), 9u);
    EXPECT_EQ(guest.data(12), "an answer...");
    EXPECT_EQ(guest.addr_at(ADDR_OUT), name_of(peer));
}

TEST_F(SocketsTest, FailuresOfTheHostReachTheGuest)
{
    Guest guest({ "127.0.0.1/32" });
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    /* Bound and not listening, so nothing else can take the port */
    HostSocket taken(AF_INET, SOCK_STREAM);
    bind_to(taken, "127.0.0.1");

    GuestSocket tcp = open_socket(guest, AF_INET, SOCK_STREAM);
    guest.put_addr(ADDR, "127.0.0.1", port_of(taken));
    EXPECT_EQ(guest.call("sock_bind", { tcp.fd, ADDR }), __WASI_EADDRINUSE);
    EXPECT_EQ(guest.call("sock_connect", { tcp.fd, ADDR }),
              __WASI_ECONNREFUSED);
    EXPECT_EQ(guest.call("sock_addr_remote", { tcp.fd, ADDR_OUT }),
              __WASI_ENOTCONN);
    EXPECT_EQ(guest.call("sock_shutdown",
                         { tcp.fd, __WASI_SHUT_RD | __WASI_SHUT_WR }),
              __WASI_ENOTCONN);
    EXPECT_EQ(guest.call("sock_accept", { tcp.fd, 0, FD_OUT }), __WASI_EINVAL);

    GuestSocket udp = open_socket(guest, AF_INET, SOCK_DGRAM);
    EXPECT_EQ(guest.call("sock_listen", { udp.fd, 1 }), __WASI_ENOTSUP);
    EXPECT_EQ(guest.call("sock_send",
                         { udp.fd, IOVS, guest.put_iovs({ 1 }), 0, LEN_OUT }),
              __WASI_EDESTADDRREQ);

    /* A timeout of 10 ms, and no data */
    EXPECT_EQ(guest.call("sock_set_recv_timeout", { udp.fd, 10000, 0 }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.call("sock_recv", { udp.fd, IOVS, guest.put_iovs({ 1 }), 0,
                                        LEN_OUT, FLAGS_OUT }),
              __WASI_EAGAIN);

    EXPECT_EQ(guest.call("sock_set_tcp_keep_idle", { tcp.fd, 0 }),
              __WASI_EINVAL);
    EXPECT_EQ(guest.call("sock_set_tcp_keep_intvl", { tcp.fd, 0 }),
              __WASI_EINVAL);
}

TEST_F(SocketsTest, OptionsOnOrOff)
{
    struct {
        const char *name;
        int family, type, level, option;
    } options[] = {
        { "broadcast", AF_INET, SOCK_DGRAM, SOL_SOCKET, SO_BROADCAST },
        { "keep_alive", AF_INET, SOCK_STREAM, SOL_SOCKET, SO_KEEPALIVE },
        { "reuse_addr", AF_INET, SOCK_STREAM, SOL_SOCKET, SO_REUSEADDR },
        { "reuse_port", AF_INET, SOCK_STREAM, SOL_SOCKET, SO_REUSEPORT },
        { "tcp_no_delay", AF_INET, SOCK_STREAM, IPPROTO_TCP, TCP_NODELAY },
        { "tcp_quick_ack", AF_INET, SOCK_STREAM, IPPROTO_TCP, TCP_QUICKACK },
        { "tcp_fastopen_connect", AF_INET, SOCK_STREAM, IPPROTO_TCP,
          TCP_FASTOPEN_CONNECT },
        { "ipv6_only", AF_INET6, SOCK_STREAM, IPPROTO_IPV6, IPV6_V6ONLY },
    };
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    for (const auto &option : options) {
        SCOPED_TRACE(option.name);
        if (option.family == AF_INET6 && !host_has_ipv6()) {
            printf("no IPv6 here: %s not tested\n", option.name);
            continue;
        }
        GuestSocket socket = open_socket(guest, option.family, option.type);
        std::string get = std::string("sock_get_") + option.name;
        std::string set = std::string("sock_set_") + option.name;
        uint8_t *out = guest.at<uint8_t>(OPT_OUT);

        for (uint32_t value : { 1, 0 }) {
            EXPECT_EQ(guest.call(set.c_str(), { socket.fd, value }),
                      __WASI_ESUCCESS);
            EXPECT_EQ(socket.host.option(option.level, option.option) != 0,
                      value != 0);
        }
        for (uint8_t value : { 1, 0 }) {
            socket.host.set_option(option.level, option.option, value);
            memset(out, 0xaa, 2);
            EXPECT_EQ(guest.call(get.c_str(), { socket.fd, OPT_OUT }),
                      __WASI_ESUCCESS);
            EXPECT_EQ(out[0], value);
            /* A bool of the guest is one byte */
            EXPECT_EQ(out[1], 0xaa);
        }
    }
}

TEST_F(SocketsTest, OptionsWithANumber)
{
    struct {
        const char *name;
        int type, level, option;
        uint32_t size;
    } options[] = {
        { "tcp_keep_idle", SOCK_STREAM, IPPROTO_TCP, TCP_KEEPIDLE, 4 },
        { "tcp_keep_intvl", SOCK_STREAM, IPPROTO_TCP, TCP_KEEPINTVL, 4 },
        { "ip_ttl", SOCK_DGRAM, IPPROTO_IP, IP_TTL, 1 },
        { "ip_multicast_ttl", SOCK_DGRAM, IPPROTO_IP, IP_MULTICAST_TTL, 1 },
    };
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    for (const auto &option : options) {
        SCOPED_TRACE(option.name);
        GuestSocket socket = open_socket(guest, AF_INET, option.type);
        std::string get = std::string("sock_get_") + option.name;
        std::string set = std::string("sock_set_") + option.name;
        uint8_t expected[8] = { 43 };

        EXPECT_EQ(guest.call(set.c_str(), { socket.fd, 42 }), __WASI_ESUCCESS);
        EXPECT_EQ(socket.host.option(option.level, option.option), 42);

        socket.host.set_option(option.level, option.option, 43);
        memset(expected + option.size, 0xaa, sizeof(expected) - option.size);
        memset(guest.at<uint8_t>(OPT_OUT), 0xaa, sizeof(expected));
        EXPECT_EQ(guest.call(get.c_str(), { socket.fd, OPT_OUT }),
                  __WASI_ESUCCESS);
        EXPECT_EQ(
            memcmp(guest.at<uint8_t>(OPT_OUT), expected, sizeof(expected)), 0);
    }
}

TEST_F(SocketsTest, BufferSizes)
{
    struct {
        const char *get, *set;
        int option;
    } sizes[] = {
        { "sock_get_send_buf_size", "sock_set_send_buf_size", SO_SNDBUF },
        { "sock_get_recv_buf_size", "sock_set_recv_buf_size", SO_RCVBUF },
    };
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    for (const auto &size : sizes) {
        SCOPED_TRACE(size.set);
        GuestSocket socket = open_socket(guest, AF_INET, SOCK_STREAM);
        HostSocket plain(AF_INET, SOCK_STREAM);

        /* The kernel rounds the size its own way, the same for both */
        plain.set_option(SOL_SOCKET, size.option, 20000);
        ASSERT_NE(plain.option(SOL_SOCKET, size.option),
                  socket.host.option(SOL_SOCKET, size.option));
        EXPECT_EQ(guest.call(size.set, { socket.fd, 20000 }), __WASI_ESUCCESS);
        EXPECT_EQ(socket.host.option(SOL_SOCKET, size.option),
                  plain.option(SOL_SOCKET, size.option));

        EXPECT_EQ(guest.call(size.get, { socket.fd, OPT_OUT }),
                  __WASI_ESUCCESS);
        EXPECT_EQ(*guest.at<int>(OPT_OUT),
                  plain.option(SOL_SOCKET, size.option));
    }
}

TEST_F(SocketsTest, Timeouts)
{
    struct {
        const char *get, *set;
        int option;
    } timeouts[] = {
        { "sock_get_send_timeout", "sock_set_send_timeout", SO_SNDTIMEO },
        { "sock_get_recv_timeout", "sock_set_recv_timeout", SO_RCVTIMEO },
    };
    /* 5000 s and a half, in microseconds: more than 32 bits hold */
    const uint64_t timeout_us = 5000500000;
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    for (const auto &timeout : timeouts) {
        SCOPED_TRACE(timeout.set);
        GuestSocket socket = open_socket(guest, AF_INET, SOCK_STREAM);
        struct timeval value = {};
        socklen_t size = sizeof(value);

        EXPECT_EQ(guest.call(timeout.set, { socket.fd, (uint32_t)timeout_us,
                                            (uint32_t)(timeout_us >> 32) }),
                  __WASI_ESUCCESS);
        ASSERT_EQ(getsockopt(socket.host.fd(), SOL_SOCKET, timeout.option,
                             &value, &size),
                  0);
        EXPECT_EQ(value.tv_sec, 5000);
        EXPECT_EQ(value.tv_usec, 500000);

        EXPECT_EQ(guest.call(timeout.get, { socket.fd, OPT_OUT }),
                  __WASI_ESUCCESS);
        EXPECT_EQ(*guest.at<uint64_t>(OPT_OUT), timeout_us);
    }
}

TEST_F(SocketsTest, Linger)
{
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    GuestSocket socket = open_socket(guest, AF_INET, SOCK_STREAM);
    struct linger value = {};
    socklen_t size = sizeof(value);

    EXPECT_EQ(guest.call("sock_set_linger", { socket.fd, 1, 7 }),
              __WASI_ESUCCESS);
    ASSERT_EQ(
        getsockopt(socket.host.fd(), SOL_SOCKET, SO_LINGER, &value, &size), 0);
    EXPECT_NE(value.l_onoff, 0);
    EXPECT_EQ(value.l_linger, 7);

    EXPECT_EQ(guest.call("sock_get_linger", { socket.fd, OPT_OUT, OPT2_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(*guest.at<uint8_t>(OPT_OUT), 1);
    EXPECT_EQ(*guest.at<uint32_t>(OPT2_OUT), 7u);

    EXPECT_EQ(guest.call("sock_set_linger", { socket.fd, 0, 0 }),
              __WASI_ESUCCESS);
    EXPECT_EQ(guest.call("sock_get_linger", { socket.fd, OPT_OUT, OPT2_OUT }),
              __WASI_ESUCCESS);
    EXPECT_EQ(*guest.at<uint8_t>(OPT_OUT), 0);
}

TEST_F(SocketsTest, MulticastLoop)
{
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    for (bool ipv6 : { false, true }) {
        SCOPED_TRACE(ipv6 ? "IPv6" : "IPv4");
        if (ipv6)
            SKIP_WITHOUT_IPV6();
        GuestSocket socket =
            open_socket(guest, ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM);
        int level = ipv6 ? IPPROTO_IPV6 : IPPROTO_IP;
        int option = ipv6 ? IPV6_MULTICAST_LOOP : IP_MULTICAST_LOOP;

        for (uint32_t value : { 0, 1 }) {
            EXPECT_EQ(guest.call("sock_set_ip_multicast_loop",
                                 { socket.fd, ipv6, value }),
                      __WASI_ESUCCESS);
            EXPECT_EQ(socket.host.option(level, option), (int)value);
            *guest.at<uint8_t>(OPT_OUT) = 0xaa;
            EXPECT_EQ(guest.call("sock_get_ip_multicast_loop",
                                 { socket.fd, ipv6, OPT_OUT }),
                      __WASI_ESUCCESS);
            EXPECT_EQ(*guest.at<uint8_t>(OPT_OUT), value);
        }
    }
}

TEST_F(SocketsTest, MulticastMembership)
{
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    __wasi_addr_ip_t *group = guest.at<__wasi_addr_ip_t>(ADDR);
    auto put_group = [&](const char *ip) {
        guest.put_ip(&group->kind, &group->addr.ip4, &group->addr.ip6, ip);
    };

    {
        SCOPED_TRACE("IPv4");
        GuestSocket socket = open_socket(guest, AF_INET, SOCK_DGRAM);
        struct ip_mreq same = {};
        inet_pton(AF_INET, "239.1.2.3", &same.imr_multiaddr);
        inet_pton(AF_INET, "127.0.0.1", &same.imr_interface);
        std::vector<uint32_t> args = { socket.fd, ADDR,
                                       same.imr_interface.s_addr };

        put_group("239.1.2.3");
        EXPECT_EQ(guest.call("sock_set_ip_add_membership", args),
                  __WASI_ESUCCESS);
        /* The socket is a member, of this group on this interface */
        EXPECT_EQ(setsockopt(socket.host.fd(), IPPROTO_IP, IP_ADD_MEMBERSHIP,
                             &same, sizeof(same)),
                  -1);
        EXPECT_EQ(errno, EADDRINUSE);

        EXPECT_EQ(guest.call("sock_set_ip_drop_membership", args),
                  __WASI_ESUCCESS);
        EXPECT_EQ(setsockopt(socket.host.fd(), IPPROTO_IP, IP_DROP_MEMBERSHIP,
                             &same, sizeof(same)),
                  -1);
        EXPECT_EQ(errno, EADDRNOTAVAIL);
        EXPECT_EQ(guest.call("sock_set_ip_drop_membership", args),
                  __WASI_EADDRNOTAVAIL);

        put_group("127.0.0.1");
        EXPECT_EQ(guest.call("sock_set_ip_add_membership", args),
                  __WASI_EINVAL);
    }

    SKIP_WITHOUT_IPV6();
    SCOPED_TRACE("IPv6");
    GuestSocket socket = open_socket(guest, AF_INET6, SOCK_DGRAM);
    struct ipv6_mreq same = {};
    inet_pton(AF_INET6, "ff01:2:3:4:5:6:7:8", &same.ipv6mr_multiaddr);
    same.ipv6mr_interface = if_nametoindex("lo");
    std::vector<uint32_t> args = { socket.fd, ADDR, same.ipv6mr_interface };

    put_group("ff01:2:3:4:5:6:7:8");
    EXPECT_EQ(guest.call("sock_set_ip_add_membership", args), __WASI_ESUCCESS);
    EXPECT_EQ(setsockopt(socket.host.fd(), IPPROTO_IPV6, IPV6_JOIN_GROUP, &same,
                         sizeof(same)),
              -1);
    EXPECT_EQ(errno, EADDRINUSE);

    EXPECT_EQ(guest.call("sock_set_ip_drop_membership", args), __WASI_ESUCCESS);
    EXPECT_EQ(setsockopt(socket.host.fd(), IPPROTO_IPV6, IPV6_LEAVE_GROUP,
                         &same, sizeof(same)),
              -1);
    EXPECT_EQ(errno, EADDRNOTAVAIL);
    EXPECT_EQ(guest.call("sock_set_ip_drop_membership", args),
              __WASI_EADDRNOTAVAIL);

    put_group("::1");
    EXPECT_EQ(guest.call("sock_set_ip_add_membership", args), __WASI_EINVAL);
}

/* The arguments of every call that takes an fd, but for the fd */
struct {
    const char *name;
    std::vector<uint32_t> args;
} const calls_on_an_fd[] = {
    { "sock_accept", { 0, FD_OUT } },
    { "sock_addr_local", { ADDR_OUT } },
    { "sock_addr_remote", { ADDR_OUT } },
    { "sock_bind", { ADDR } },
    { "sock_connect", { ADDR } },
    { "sock_listen", { 1 } },
    { "sock_recv", { IOVS, 1, 0, LEN_OUT, FLAGS_OUT } },
    { "sock_recv_from", { IOVS, 1, 0, ADDR_OUT, LEN_OUT } },
    { "sock_send", { IOVS, 1, 0, LEN_OUT } },
    { "sock_send_to", { IOVS, 1, 0, ADDR, LEN_OUT } },
    { "sock_shutdown", { __WASI_SHUT_RD | __WASI_SHUT_WR } },
    { "sock_get_broadcast", { OPT_OUT } },
    { "sock_get_keep_alive", { OPT_OUT } },
    { "sock_get_linger", { OPT_OUT, OPT2_OUT } },
    { "sock_get_recv_buf_size", { OPT_OUT } },
    { "sock_get_recv_timeout", { OPT_OUT } },
    { "sock_get_reuse_addr", { OPT_OUT } },
    { "sock_get_reuse_port", { OPT_OUT } },
    { "sock_get_send_buf_size", { OPT_OUT } },
    { "sock_get_send_timeout", { OPT_OUT } },
    { "sock_get_tcp_fastopen_connect", { OPT_OUT } },
    { "sock_get_tcp_keep_idle", { OPT_OUT } },
    { "sock_get_tcp_keep_intvl", { OPT_OUT } },
    { "sock_get_tcp_no_delay", { OPT_OUT } },
    { "sock_get_tcp_quick_ack", { OPT_OUT } },
    { "sock_get_ip_multicast_loop", { 0, OPT_OUT } },
    { "sock_get_ip_multicast_ttl", { OPT_OUT } },
    { "sock_get_ip_ttl", { OPT_OUT } },
    { "sock_get_ipv6_only", { OPT_OUT } },
    { "sock_set_broadcast", { 1 } },
    { "sock_set_keep_alive", { 1 } },
    { "sock_set_linger", { 1, 1 } },
    { "sock_set_recv_buf_size", { 20000 } },
    { "sock_set_recv_timeout", { 1000, 0 } },
    { "sock_set_reuse_addr", { 1 } },
    { "sock_set_reuse_port", { 1 } },
    { "sock_set_send_buf_size", { 20000 } },
    { "sock_set_send_timeout", { 1000, 0 } },
    { "sock_set_tcp_fastopen_connect", { 1 } },
    { "sock_set_tcp_keep_idle", { 1 } },
    { "sock_set_tcp_keep_intvl", { 1 } },
    { "sock_set_tcp_no_delay", { 1 } },
    { "sock_set_tcp_quick_ack", { 1 } },
    { "sock_set_ip_multicast_loop", { 0, 1 } },
    { "sock_set_ip_multicast_ttl", { 1 } },
    { "sock_set_ip_add_membership", { ADDR, 0 } },
    { "sock_set_ip_drop_membership", { ADDR, 0 } },
    { "sock_set_ip_ttl", { 1 } },
    { "sock_set_ipv6_only", { 1 } },
};

TEST_F(SocketsTest, EveryCallRefusesAnFdThatIsNoSocket)
{
    Guest guest({ "127.0.0.1/32" });
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    guest.put_addr(ADDR, "127.0.0.1", 0);
    guest.put_iovs({ 1 });

    for (const auto &call : calls_on_an_fd) {
        std::vector<uint32_t> args = call.args;

        args.insert(args.begin(), BAD_FD);
        EXPECT_EQ(guest.call(call.name, args), __WASI_EBADF) << call.name;

        args[0] = NOT_A_SOCKET;
        EXPECT_EQ(guest.call(call.name, args), __WASI_ENOTSOCK) << call.name;
    }
}

TEST_F(SocketsTest, PointersOutOfTheMemoryTrap)
{
    /* Each call with one argument that points to the last byte of the memory,
     * where what it points to does not fit */
    const uint32_t LAST = MEMORY_END - 1;
    struct {
        const char *name;
        std::vector<uint32_t> args;
    } const calls[] = {
        { "sock_accept", { 0, LAST } },
        { "sock_addr_local", { LAST } },
        { "sock_addr_remote", { LAST } },
        { "sock_bind", { LAST } },
        { "sock_connect", { LAST } },
        { "sock_recv", { LAST, 1, 0, LEN_OUT, FLAGS_OUT } },
        { "sock_recv", { IOVS, 1, 0, LAST, FLAGS_OUT } },
        { "sock_recv", { IOVS, 1, 0, LEN_OUT, LAST } },
        { "sock_recv_from", { IOVS, 1, 0, LAST, LEN_OUT } },
        { "sock_recv_from", { IOVS, 1, 0, ADDR_OUT, LAST } },
        { "sock_send", { LAST, 1, 0, LEN_OUT } },
        { "sock_send", { IOVS, 1, 0, LAST } },
        { "sock_send_to", { LAST, 1, 0, ADDR, LEN_OUT } },
        { "sock_send_to", { IOVS, 1, 0, LAST, LEN_OUT } },
        { "sock_send_to", { IOVS, 1, 0, ADDR, LAST } },
        { "sock_get_linger", { OPT_OUT, LAST } },
        { "sock_get_recv_buf_size", { LAST } },
        { "sock_get_recv_timeout", { LAST } },
        { "sock_get_send_buf_size", { LAST } },
        { "sock_get_send_timeout", { LAST } },
        { "sock_get_tcp_keep_idle", { LAST } },
        { "sock_get_tcp_keep_intvl", { LAST } },
        { "sock_set_ip_add_membership", { LAST, 0 } },
        { "sock_set_ip_drop_membership", { LAST, 0 } },
    };
    const std::string trap = "Exception: out of bounds memory access";
    Guest guest({ "127.0.0.1/32" }, { "*" });
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    GuestSocket socket = open_socket(guest, AF_INET, SOCK_DGRAM);
    be_patient(socket);
    bind_to(socket.host, "127.0.0.1");
    guest.put_addr(ADDR, "127.0.0.1", port_of(socket.host));
    guest.put_iovs({ 1 });

    /* A datagram from the socket to itself, which no call below may take */
    guest.put_text(DATA, "x");
    ASSERT_EQ(
        guest.call("sock_send_to", { socket.fd, IOVS, 1, 0, ADDR, LEN_OUT }),
        __WASI_ESUCCESS);

    for (const auto &call : calls) {
        std::vector<uint32_t> args = call.args;
        args.insert(args.begin(), socket.fd);
        EXPECT_EQ(guest.trap_of(call.name, args), trap) << call.name;
    }
    EXPECT_EQ(receive(socket.host), "x");

    int free_fd = dup(STDERR_FILENO);
    close(free_fd);
    EXPECT_EQ(guest.trap_of("sock_open", { 0, INET4, SOCKET_DGRAM, LAST }),
              trap);
    EXPECT_EQ(fcntl(free_fd, F_GETFD), -1) << "the call left a socket open";

    guest.put_text(HOST_NAME, "127.0.0.1");
    guest.put_text(SERVICE, "");
    for (const std::vector<uint32_t> &args : std::vector<std::vector<uint32_t>>{
             { HOST_NAME, SERVICE, LAST, ADDR_OUT, 1, LEN_OUT },
             { HOST_NAME, SERVICE, HINTS, LAST, 1, LEN_OUT },
             { HOST_NAME, SERVICE, HINTS, ADDR_OUT, MEMORY_END, LEN_OUT },
             { HOST_NAME, SERVICE, HINTS, ADDR_OUT, 1, LAST } })
        EXPECT_EQ(guest.trap_of("sock_addr_resolve", args), trap);

    /* Buffers that end out of the memory, after one that does not */
    guest.put_iovs({ 1, MEMORY_END });
    EXPECT_EQ(guest.trap_of("sock_send", { socket.fd, IOVS, 2, 0, LEN_OUT }),
              trap);
    EXPECT_EQ(guest.trap_of("sock_recv",
                            { socket.fd, IOVS, 2, 0, LEN_OUT, FLAGS_OUT }),
              trap);

    /* More buffers than 32 bits can address */
    EXPECT_EQ(guest.call("sock_send",
                         { socket.fd, IOVS, UINT32_MAX / 8 + 1, 0, LEN_OUT }),
              __WASI_EINVAL);
}

TEST_F(SocketsTest, SockCloseIsNotImplemented)
{
    Guest guest({});
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    GuestSocket socket = open_socket(guest, AF_INET, SOCK_DGRAM);

    EXPECT_EQ(guest.call("sock_close", { socket.fd }), __WASI_ENOSYS);
    EXPECT_EQ(socket.host.option(SOL_SOCKET, SO_TYPE), SOCK_DGRAM);
}

/* Whether the pool of the guest has the address. The pool is asked before the
 * fd, so no traffic is needed to know. */
bool
pool_has(Guest &guest, const std::string &ip)
{
    std::vector<uint32_t> answers;

    guest.put_addr(ADDR, ip, 80);
    guest.put_iovs({ 1 });
    answers.push_back(guest.call("sock_bind", { BAD_FD, ADDR }));
    answers.push_back(guest.call("sock_connect", { BAD_FD, ADDR }));
    answers.push_back(
        guest.call("sock_send_to", { BAD_FD, IOVS, 1, 0, ADDR, LEN_OUT }));
    for (uint32_t answer : answers) {
        EXPECT_EQ(answer, answers[0]) << ip;
        EXPECT_TRUE(answer == __WASI_EACCES || answer == __WASI_EBADF)
            << ip << ": " << answer;
    }
    return answers[0] == __WASI_EBADF;
}

TEST_F(SocketsTest, AddressPool)
{
    struct {
        std::vector<const char *> pool;
        std::vector<const char *> in, out;
    } const cases[] = {
        { {}, {}, { "127.0.0.1", "0.0.0.0", "::1", "::" } },
        { { "10.1.2.3/32" },
          { "10.1.2.3" },
          { "10.1.2.2", "10.1.3.3", "11.1.2.3", "::ffff:10.1.2.3" } },
        { { "10.1.2.3/8" }, { "10.0.0.0", "10.255.255.255" }, { "11.1.2.3" } },
        /* Masks that end inside a byte */
        { { "192.168.4.0/22" },
          { "192.168.4.0", "192.168.7.255" },
          { "192.168.3.255", "192.168.8.0" } },
        { { "10.0.0.6/31" },
          { "10.0.0.6", "10.0.0.7" },
          { "10.0.0.5", "10.0.0.8" } },
        { { "10.1.2.3/0" }, { "10.1.2.3", "200.1.2.3" }, { "::1" } },
        { { "2001:db8:1:2:3:4:5:6/128" },
          { "2001:db8:1:2:3:4:5:6" },
          { "2001:db8:1:2:3:4:5:7", "2001:db9:1:2:3:4:5:6", "10.1.2.3" } },
        { { "2001:db8::/33" },
          { "2001:db8::", "2001:db8:7fff:ffff::1" },
          { "2001:db8:8000::", "2001:db9::" } },
        { { "2001:db8::/0" }, { "2001:db8::", "fe80::1" }, { "10.1.2.3" } },
        /* The first entry that matches is enough, in any place */
        { { "10.0.0.0/8", "::1/128", "172.16.0.0/12" },
          { "10.1.2.3", "::1", "172.31.255.255" },
          { "172.32.0.0", "::2", "127.0.0.1" } },
        /* The address that means any, of one family */
        { { "0.0.0.0/0" }, { "10.1.2.3", "0.0.0.0" }, { "::1" } },
        { { "::/0" }, { "fe80::1", "::" }, { "10.1.2.3" } },
    };

    for (const auto &c : cases) {
        SCOPED_TRACE(c.pool.empty() ? "no pool" : c.pool[0]);
        Guest guest(c.pool);
        ASSERT_TRUE(guest.instantiated()) << guest.error();
        for (const char *ip : c.in)
            EXPECT_TRUE(pool_has(guest, ip)) << ip;
        for (const char *ip : c.out)
            EXPECT_FALSE(pool_has(guest, ip)) << ip;
    }
}

TEST_F(SocketsTest, AnAddressOutOfThePoolIsNotUsed)
{
    Guest guest({ "127.0.0.1/32" });
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    GuestSocket socket = open_socket(guest, AF_INET, SOCK_DGRAM);

    guest.put_addr(ADDR, "127.0.0.2", 0);
    EXPECT_EQ(guest.call("sock_bind", { socket.fd, ADDR }), __WASI_EACCES);
    EXPECT_EQ(port_of(socket.host), 0);

    HostSocket peer(AF_INET, SOCK_DGRAM);
    bind_to(peer, "127.0.0.2");
    guest.put_addr(ADDR, "127.0.0.2", port_of(peer));
    EXPECT_EQ(guest.call("sock_connect", { socket.fd, ADDR }), __WASI_EACCES);
    EXPECT_EQ(
        guest.call("sock_send_to", { socket.fd, IOVS, guest.put_iovs({ 1 }), 0,
                                     ADDR, LEN_OUT }),
        __WASI_EACCES);
    char byte;
    EXPECT_EQ(recv(peer.fd(), &byte, 1, MSG_DONTWAIT), -1);
    EXPECT_EQ(errno, EAGAIN);

    /* An address of neither family */
    guest.put_addr(ADDR, "127.0.0.1", 0);
    guest.at<__wasi_addr_t>(ADDR)->kind = 2;
    EXPECT_NE(guest.call("sock_bind", { socket.fd, ADDR }), __WASI_ESUCCESS);
    EXPECT_NE(guest.call("sock_connect", { socket.fd, ADDR }), __WASI_ESUCCESS);
    EXPECT_NE(
        guest.call("sock_send_to", { socket.fd, IOVS, 1, 0, ADDR, LEN_OUT }),
        __WASI_ESUCCESS);
    EXPECT_EQ(port_of(socket.host), 0);
}

/* Every octet goes through, also the first one over 127. The system refuses
   to send to the broadcast address, as the socket did not ask for it or the
   machine has no route, so nothing leaves the machine. */
TEST_F(SocketsTest, ABroadcastAddressReachesTheHost)
{
    Guest guest({ "255.255.255.255/32" });
    ASSERT_TRUE(guest.instantiated()) << guest.error();
    GuestSocket socket = open_socket(guest, AF_INET, SOCK_DGRAM);

    /* so that the refusal below is not of the pool */
    EXPECT_TRUE(pool_has(guest, "255.255.255.255"));

    guest.put_addr(ADDR, "255.255.255.255", 9);
    uint32_t answer =
        guest.call("sock_send_to", { socket.fd, IOVS, guest.put_iovs({ 1 }), 0,
                                     ADDR, LEN_OUT });
    EXPECT_TRUE(answer == __WASI_EACCES || answer == __WASI_ENETUNREACH)
        << answer;
}

TEST_F(SocketsTest, InvalidPoolEntriesFailTheInstantiation)
{
    struct {
        const char *entry, *error;
    } const cases[] = {
        { "127.0.0.1", "must be in the format of ADDRESS/MASK" },
        { "127.0.0.1/x", "mask must be a number" },
        { "127.0.0.1/8x", "mask must be a number" },
        { "127.0.0.1/-1", "invalid mask number" },
        { "127.0.0.1/99999999999999999999", "invalid mask number" },
        { "127.0.0.1/33", "store address failed" },
        { "::1/129", "store address failed" },
        { "127.0.0/8", "store address failed" },
        { "localhost/8", "store address failed" },
    };

    for (const auto &c : cases) {
        Guest guest({ "10.0.0.0/8", c.entry });
        EXPECT_FALSE(guest.instantiated()) << c.entry;
        EXPECT_NE(guest.error().find(c.error), std::string::npos)
            << c.entry << ": " << guest.error();
    }
}

class ResolveTest : public SocketsTest
{
  protected:
    /* Resolve into `size` places at ADDR_OUT. `type` and `family` are the
     * hints, when `hinted`. */
    uint32_t resolve(Guest &guest, const char *host, const char *service,
                     uint32_t size, bool hinted = false,
                     int32_t type = SOCKET_ANY, int32_t family = INET_UNSPEC)
    {
        *guest.at<__wasi_addr_info_hints_t>(HINTS) = { type, family, hinted };
        guest.put_text(HOST_NAME, host);
        guest.put_text(SERVICE, service);
        memset(guest.at<uint8_t>(ADDR_OUT), 0xaa, 0x100);
        return guest.call("sock_addr_resolve", { HOST_NAME, SERVICE, HINTS,
                                                 ADDR_OUT, size, LEN_OUT });
    }

    int32_t type_at(Guest &guest, uint32_t index)
    {
        return guest.at<__wasi_addr_info_t>(ADDR_OUT)[index].type;
    }
    std::string addr_at(Guest &guest, uint32_t index)
    {
        return guest.addr_at(ADDR_OUT + index * sizeof(__wasi_addr_info_t));
    }
};

/* An address in text resolves to itself, with no network */
TEST_F(ResolveTest, NumericAddresses)
{
    const char *const v6 = "2001:db8:1:2:3:4:5:6";
    Guest guest({}, { "*" });
    ASSERT_TRUE(guest.instantiated()) << guest.error();

    for (int32_t type : { SOCKET_STREAM, SOCKET_DGRAM }) {
        EXPECT_EQ(resolve(guest, "10.1.2.3", "80", 4, true, type, INET4),
                  __WASI_ESUCCESS);
        ASSERT_EQ(guest.len_out(), 1u);
        EXPECT_EQ(type_at(guest, 0), type);
        EXPECT_EQ(addr_at(guest, 0), with_port("10.1.2.3", 80));

        EXPECT_EQ(resolve(guest, v6, "65535", 4, true, type, INET6),
                  __WASI_ESUCCESS);
        ASSERT_EQ(guest.len_out(), 1u);
        EXPECT_EQ(type_at(guest, 0), type);
        EXPECT_EQ(addr_at(guest, 0), with_port(v6, 65535));
    }

    /* With no hint on the type there is one answer for each, and the guest
     * learns how many there are though it has place for only one */
    for (bool hinted : { false, true }) {
        EXPECT_EQ(resolve(guest, "10.1.2.3", "", 4, hinted), __WASI_ESUCCESS);
        ASSERT_EQ(guest.len_out(), 2u);
        EXPECT_NE(type_at(guest, 0), type_at(guest, 1));
        for (uint32_t i = 0; i < 2; i++) {
            EXPECT_TRUE(type_at(guest, i) == SOCKET_STREAM
                        || type_at(guest, i) == SOCKET_DGRAM);
            EXPECT_EQ(addr_at(guest, i), with_port("10.1.2.3", 0));
        }
    }
    EXPECT_EQ(resolve(guest, "10.1.2.3", "", 1), __WASI_ESUCCESS);
    EXPECT_EQ(guest.len_out(), 2u);
    EXPECT_EQ(addr_at(guest, 0), with_port("10.1.2.3", 0));
    EXPECT_EQ((uint32_t)type_at(guest, 1), 0xaaaaaaaau);

    /* An address of one family is none of the other */
    EXPECT_NE(resolve(guest, "10.1.2.3", "80", 4, true, SOCKET_STREAM, INET6),
              __WASI_ESUCCESS);
    EXPECT_NE(resolve(guest, v6, "80", 4, true, SOCKET_STREAM, INET4),
              __WASI_ESUCCESS);
}

/* The names are addresses, so that those the list lets pass resolve with no
 * network, and the others are refused before the resolver sees them */
TEST_F(ResolveTest, LookupList)
{
    struct {
        std::vector<const char *> list;
        std::vector<const char *> in, out;
    } const cases[] = {
        { {}, {}, { "10.1.2.3" } },
        { { "10.1.2.3" },
          { "10.1.2.3" },
          { "10.1.2.33", "10.1.2", "110.1.2.3", "www.example.com" } },
        { { "*.2.3" },
          { "10.1.2.3", "10.2.2.3" },
          { "10.1.12.3", "10.1.2.33", "2.3", "3" } },
        { { "*" }, { "10.1.2.3", "::1" }, {} },
        { { "www.example.com", "*.9.9", "::1" },
          { "10.1.9.9", "::1" },
          { "10.1.2.3", "example.com", "a.www.example.com" } },
    };

    for (const auto &c : cases) {
        SCOPED_TRACE(c.list.empty() ? "no list" : c.list[0]);
        Guest guest({}, c.list);
        ASSERT_TRUE(guest.instantiated()) << guest.error();
        for (const char *name : c.in)
            EXPECT_EQ(resolve(guest, name, "", 4), __WASI_ESUCCESS) << name;
        for (const char *name : c.out)
            EXPECT_EQ(resolve(guest, name, "", 4), __WASI_EACCES) << name;
    }
}

TEST_F(ResolveTest, ListsFromTheInstantiationArgs)
{
    Guest one({ "10.0.0.0/8" }, { "10.1.2.3" }, true);
    Guest other({ "::1/128" }, { "::1" }, true);
    ASSERT_TRUE(one.instantiated()) << one.error();
    ASSERT_TRUE(other.instantiated()) << other.error();

    EXPECT_TRUE(pool_has(one, "10.1.2.3"));
    EXPECT_FALSE(pool_has(one, "::1"));
    EXPECT_TRUE(pool_has(other, "::1"));
    EXPECT_FALSE(pool_has(other, "10.1.2.3"));

    EXPECT_EQ(resolve(one, "10.1.2.3", "", 4), __WASI_ESUCCESS);
    EXPECT_EQ(resolve(one, "::1", "", 4), __WASI_EACCES);
    EXPECT_EQ(resolve(other, "::1", "", 4), __WASI_ESUCCESS);
    EXPECT_EQ(resolve(other, "10.1.2.3", "", 4), __WASI_EACCES);
}

/* The two calls of the platform that only the debugger server uses */
TEST(PlatformSocketTest, ReceiveWithATimeout)
{
    int fds[2];
    char data[8] = { 0 };
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

    EXPECT_EQ(os_socket_settimeout(fds[0], 10000), BHT_OK);
    EXPECT_EQ(os_socket_recv(fds[0], data, sizeof(data)), -1);
    EXPECT_EQ(errno, EAGAIN);

    ASSERT_EQ(send(fds[1], "data", 4, 0), 4);
    EXPECT_EQ(os_socket_recv(fds[0], data, sizeof(data)), 4);
    EXPECT_STREQ(data, "data");

    close(fds[0]);
    close(fds[1]);
    EXPECT_EQ(os_socket_settimeout(fds[0], 10000), BHT_ERROR);
}

} // namespace
