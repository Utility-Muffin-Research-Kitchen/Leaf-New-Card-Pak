/* One question to Leaf's daemon: a length, then JSON, both ways. */
#include "nc.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static bool whole(int fd, void *data, size_t len, bool out) {
    for (size_t done = 0; done < len;) {
        ssize_t n = out ? send(fd, (char *)data + done, len - done, MSG_NOSIGNAL) : recv(fd, (char *)data + done, len - done, 0);
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

bool nc_ask_leaf(const char *json, char *reply, size_t size) {
    const char *path = getenv("UMRK_DAEMON_SOCKET");
    if (!path || !path[0]) path = getenv("JAWAKA_SOCKET_PATH");
    if (!path || !path[0]) path = "/tmp/jawaka-runtime/jawakad.sock";
    struct sockaddr_un to = {.sun_family = AF_UNIX};
    snprintf(reply, size, "no answer");
    if (strlen(path) >= sizeof to.sun_path) return false;
    strcpy(to.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval wait = {.tv_sec = 30}; /* a safe unmount flushes the card */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    uint32_t len = htonl((uint32_t)strlen(json));
    bool ok = fd >= 0 && connect(fd, (struct sockaddr *)&to, sizeof to) == 0 && whole(fd, &len, 4, true) &&
              whole(fd, (char *)json, strlen(json), true) && whole(fd, &len, 4, false);
    len = ntohl(len);
    if (ok && len < size && whole(fd, reply, len, false)) reply[len] = '\0';
    else ok = false;
    if (fd >= 0) close(fd);
    return ok && !strstr(reply, "\"type\":\"error\"");
}
