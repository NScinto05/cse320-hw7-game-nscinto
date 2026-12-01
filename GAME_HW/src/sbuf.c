#include <stdlib.h>
#include "sbuf.h"

void sbuf_init(sbuf_t *sp, int n)
{
    sp->buf = Calloc(n, sizeof(int));
    sp->n = n;
    sp->front = 0;
    sp->rear = 0;

    Sem_init(&sp->mutex, 0, 1);
    Sem_init(&sp->slots, 0, n);
    Sem_init(&sp->items, 0, 0);
}

void sbuf_deinit(sbuf_t *sp)
{
    Sem_destroy(&sp->mutex);
    Sem_destroy(&sp->slots);
    Sem_destroy(&sp->items);

    free(sp->buf);
}

void sbuf_insert(sbuf_t *sp, int item)
{
    P(&sp->slots);
    P(&sp->mutex);

    sp->rear = (sp->rear + 1) % sp->n;
    sp->buf[sp->rear] = item;

    V(&sp->mutex);
    V(&sp->items);
}

int sbuf_remove(sbuf_t *sp)
{
    int item;

    P(&sp->items);
    P(&sp->mutex);

    sp->front = (sp->front + 1) % sp->n;
    item = sp->buf[sp->front];

    V(&sp->mutex);
    V(&sp->slots);

    return item;
}
