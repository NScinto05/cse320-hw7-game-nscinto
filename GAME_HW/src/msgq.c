#include <stdlib.h>
#include "msgq.h"

void msgq_init(msgq_t *q, int n)
{
    q->buf = Calloc(n, sizeof(char *));
    q->n = n;
    q->front = 0;
    q->rear = 0;

    Sem_init(&q->mutex, 0, 1);
    Sem_init(&q->slots, 0, n);
    Sem_init(&q->items, 0, 0);
}

void msgq_deinit(msgq_t *q)
{
    for (int i = 0; i < q->n; ++i) free(q->buf[i]);

    Sem_destroy(&q->mutex);
    Sem_destroy(&q->slots);
    Sem_destroy(&q->items);

    free(q->buf);
}

void msgq_insert(msgq_t *q, char *msg)
{
    P(&q->slots);
    P(&q->mutex);

    q->rear = (q->rear + 1) % q->n;
    q->buf[q->rear] = msg;

    V(&q->mutex);
    V(&q->items);
}

int msgq_try_insert(msgq_t *q, char *msg)
{
    if (P_try(&q->slots) == -1) return -1;

    P(&q->mutex);

    q->rear = (q->rear + 1) % q->n;
    q->buf[q->rear] = msg;

    V(&q->mutex);
    V(&q->items);

    return 0;
}

char *msgq_remove(msgq_t *q)
{
    char *msg;
    P(&q->items);
    P(&q->mutex);

    q->front = (q->front + 1) % q->n;
    msg = q->buf[q->front];
    q->buf[q->front] = NULL;

    V(&q->mutex);
    V(&q->slots);
    return msg;
}
