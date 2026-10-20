#include "store.hpp"
#include <arpa/inet.h>
#include <cstdlib>
#include <iostream>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>

struct Client
{
    string input, output;
    size_t sent = 0;
    bool closing = false;
};

void commands(Client& client, Store& store)
{
    size_t pos = 0;
    Args a;
    try
    {
        while (client.output.size() < 65536)
        {
            size_t used = parse(std::string_view(client.input).substr(pos), a);
            if (!used) break;
            client.output += store.run(a);
            pos += used;
        }
    }
    catch (const BadFrame&)
    {
        client.output += "-ERR protocol error\r\n";
        client.closing = true;
    }
    client.input.erase(0, pos);
}

bool serve(int fd, uint32_t events, Client& c, Store& store)
{
    if (events & (EPOLLERR | EPOLLHUP)) return false;
    if (c.output.empty() && !c.closing && (events & EPOLLIN))
    {
        char buf[16384];
        auto n = recv(fd, buf, sizeof buf, 0);
        if (n == 0) return false;
        if (n < 0) return errno == EAGAIN || errno == EINTR;
        c.input.append(buf, n);
    }
    if (c.output.empty() && !c.closing) commands(c, store);
    if (!c.output.empty())
    {
        auto n = send(fd, c.output.data() + c.sent, c.output.size() - c.sent, MSG_NOSIGNAL);
        if (n < 0) return errno == EAGAIN || errno == EINTR;
        c.sent += n;
        if (c.sent == c.output.size())
        {
            c.output.clear();
            c.sent = 0;
            if (c.closing) return false;
            if (!c.input.empty()) commands(c, store);
        }
    }
    return true;
}

void watch(int poller, int op, int fd, uint32_t events)
{
    epoll_event event{};
    event.data.fd = fd;
    event.events = events;
    if (epoll_ctl(poller, op, fd, &event) < 0) systemError("epoll_ctl");
}

int main(int argc, char** argv)
try
{
    long long port = 6379;
    if (argc > 3 || (argc > 1 && (!number(argv[1], port) || port < 1 || port > 65535)))
    {
        std::cerr << "usage: ./kv [port [logfile|-]]\n";
        return 1;
    }
    const char* path = argc > 2 ? argv[2] : "appendonly.aof";
    Store store(string(path) == "-" ? nullptr : path);
    int listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (listener < 0) systemError("socket");
    int one = 1;
    if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0)
        systemError("SO_REUSEADDR");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) systemError("bind");
    if (listen(listener, SOMAXCONN) < 0) systemError("listen");
    int poller = epoll_create1(0);
    if (poller < 0) systemError("epoll_create1");
    watch(poller, EPOLL_CTL_ADD, listener, EPOLLIN);
    std::unordered_map<int, Client> clients;
    std::cout << "Listening on 127.0.0.1:" << port << std::endl;

    epoll_event events[256];
    for (;;)
    {
        int count = epoll_wait(poller, events, 256, 100);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) systemError("epoll_wait");
        store.expire();
        for (int i = 0; i < count; ++i)
        {
            int fd = events[i].data.fd;
            if (fd == listener)
            {
                for (int j = 0; j < 128; ++j)
                {
                    int peer = accept4(fd, nullptr, nullptr, SOCK_NONBLOCK);
                    if (peer < 0)
                    {
                        if (errno == EAGAIN) break;
                        if (errno == EINTR || errno == ECONNABORTED) continue;
                        systemError("accept");
                    }
                    setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                    clients.try_emplace(peer);
                    watch(poller, EPOLL_CTL_ADD, peer, EPOLLIN);
                }
                continue;
            }
            Client& c = clients.at(fd);
            if (!serve(fd, events[i].events, c, store))
            {
                clients.erase(fd);
                close(fd);
                continue;
            }
            watch(poller, EPOLL_CTL_MOD, fd, c.output.empty() ? EPOLLIN : EPOLLOUT);
        }
    }
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
}
