#include <errno.h>
#include <netdb.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include "net.h"

int open_listenfd(const char *port)
{
    struct addrinfo hints, *listp, *p;
    int listenfd = -1;
    int optval = 1;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;

    if (getaddrinfo(NULL, port, &hints, &listp)) return -1;

    for (p = listp; p; p = p->ai_next) {
        listenfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (listenfd < 0) continue;
        if (setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval)) < 0) {
            close(listenfd);
            listenfd = -1;
            continue;
        } 
        if (!bind(listenfd, p->ai_addr, p->ai_addrlen)) break;

        close(listenfd);
        listenfd = -1;
    }

    freeaddrinfo(listp);
    if (listenfd < 0) return -1;
    if (listen(listenfd, LISTENQ) < 0) { close(listenfd); return -1; }
    return listenfd;
}

int open_clientfd(const char *host, const char *port)
{
    struct addrinfo hints, *listp, *p;
    int clientfd = -1;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;
    
    if (getaddrinfo(host, port, &hints, &listp)) return -1;

    for (p = listp; p; p = p->ai_next) {
        clientfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (clientfd < 0) continue;
        if (!connect(clientfd, p->ai_addr, p->ai_addrlen)) break;
        close(clientfd);
        clientfd = -1;
    }
    freeaddrinfo(listp);
    return clientfd;
}

void rio_readinitb(rio_t *rp, int fd)
{
    rp->rio_fd = fd;
    rp->rio_cnt = 0;
    rp->rio_bufptr = rp->rio_buf;
}

static ssize_t rio_read(rio_t *rp, char *usrbuf, size_t n) {
    while (rp->rio_cnt <= 0) {
        rp->rio_cnt = read(rp->rio_fd, rp->rio_buf, sizeof(rp->rio_buf));
        if (rp->rio_cnt < 0) { if (errno != EINTR) return -1;}
        else if (!rp->rio_cnt) return 0;
        else rp->rio_bufptr = rp->rio_buf;
    }
    size_t cnt = n;
    if ((size_t)rp->rio_cnt < cnt) cnt = (size_t)rp->rio_cnt;

    memcpy(usrbuf, rp->rio_bufptr, cnt);

    rp->rio_bufptr += cnt;
    rp->rio_cnt -= cnt;

    return (ssize_t)cnt;
}

ssize_t rio_readlineb(rio_t *rp, void *usrbuf, size_t maxlen)
{
    char *buf = usrbuf; 
    size_t n = 0;
    char c;
    ssize_t rc;

    if (!maxlen) { errno = EINVAL; return -1; }

    while (n < maxlen - 1) {
        rc = rio_read(rp, &c, 1);
        switch (rc) {
            case 1: buf[n++] = c; if (c == '\n') goto sw_rio_rlb_break; break;
            case 0: goto sw_rio_rlb_break;
            default: buf[n] = '\0'; return -1;
        }
    }
sw_rio_rlb_break: 
    buf[n] = '\0';
    return (ssize_t)n;
}

ssize_t rio_writen(int fd, const void *usrbuf, size_t n)
{
    size_t nleft = n;
    const char* buf = usrbuf;
    ssize_t nwritten;

    while (nleft > 0) { 
        nwritten = write(fd, buf, nleft); 

        if (nwritten < 0) { if (errno == EINTR) continue; return -1; }
        if (!nwritten) { errno = EIO; return -1; }

        nleft -= (size_t)nwritten;
        buf += nwritten;
    }
    return (ssize_t)n;
}
