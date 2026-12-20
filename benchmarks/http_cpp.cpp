#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>

static const char *RESP =
    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Type: text/plain\r\n"
    "Connection: keep-alive\r\n\r\nok";

static void handle(int fd) {
    char buf[8192];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof buf - 1, 0);
        if (n <= 0) break;
        buf[n] = 0;
        if (std::strstr(buf, "Connection: close")) {
            send(fd, RESP, std::strlen(RESP), 0);
            break;
        }
        if (send(fd, RESP, std::strlen(RESP), 0) < 0) break;
    }
    close(fd);
}

int main(int argc, char **argv) {
    int port = argc > 1 ? std::atoi(argv[1]) : 18080;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) || listen(fd, 512))
        return 1;
    for (;;) {
        int c = accept(fd, nullptr, nullptr);
        if (c < 0) continue;
        std::thread(handle, c).detach();
    }
}
