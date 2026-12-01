#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sync.h"

void unix_error(const char *msg)
{
    fprintf(stderr, "%s: %s\n", msg, strerror(errno));
    exit(EXIT_FAILURE);
}

void posix_error(int code, const char *msg)
{
    fprintf(stderr, "%s: %s\n", msg, strerror(code));
    exit(EXIT_FAILURE);
}

/*
 * Semaphore wrappers
 */

void Sem_init(sem_t *s, int pshared, unsigned int value)
{
    if (sem_init(s, pshared, value) == -1) unix_error("sem_init");
}

void Sem_destroy(sem_t *s)
{
    if (sem_destroy(s) == -1) unix_error("sem_destroy");
}

void P(sem_t *s)
{
    while (sem_wait(s) == -1) if (errno != EINTR) unix_error("sem_wait");
}

void V(sem_t *s)
{
    if (sem_post(s) == -1) unix_error("sem_post");
}

int P_try(sem_t *s)
{
    while (sem_trywait(s) == -1) { 
        if (errno == EAGAIN) return -1;
        if (errno != EINTR) unix_error("sem_trywait");
    }
    return 0;
}

/*
 * Pthreads wrappers
 */

void Pthread_create(pthread_t *tid, const pthread_attr_t *attr,
                    void *(*routine)(void *), void *argp)
{
    int rc = pthread_create(tid, attr, routine, argp);
    if (rc) posix_error(rc, "pthread_create");
}

void Pthread_join(pthread_t tid, void **thread_return)
{
    int rc = pthread_join(tid, thread_return);
    if (rc) posix_error(rc, "pthread_join");
}

void Pthread_detach(pthread_t tid)
{
    int rc = pthread_detach(tid);
    if (rc) posix_error(rc, "pthread_detach");
}

/*
 * Memory wrappers
 */

void *Malloc(size_t size)
{
    void *ptr = malloc(size);
    if (!ptr) unix_error("malloc");
    return ptr;
}

void *Calloc(size_t nmemb, size_t size)
{
    void *ptr = calloc(nmemb, size);
    if (!ptr) unix_error("calloc");
    return ptr;
}

char *Strdup(const char *s)
{
    char *ptr = strdup(s);
    if (!ptr) unix_error("strdup");
    return ptr;
}
