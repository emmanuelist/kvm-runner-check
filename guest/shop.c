/* A shop with one item left and two sellers, and no lock between "is there one?" and "take it": the planted race.
 * usage: shop ROUNDS. Seller 0 is on processor 0; seller 1, on processor 1, comes up to 50 us later. */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static volatile int stock;
static volatile int sold[2];
static atomic_long opened, closed[2];
static long rounds;

__attribute__((noinline, noclone)) static void sell(int who) {
    if (stock > 0) {
        __asm__ volatile(".globl after_check\nafter_check:\n\tnop");
        stock = stock - 1;
        sold[who] = 1;
    }
}

static void on(int processor) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(processor, &set);
    if (sched_setaffinity(0, sizeof set, &set)) { perror("sched_setaffinity"); exit(1); }
}

static uint64_t now(void) {
    struct timespec at;
    clock_gettime(CLOCK_MONOTONIC, &at);
    return at.tv_sec * 1000000000ull + at.tv_nsec;
}

static void *second(void *unused) {
    uint64_t random = 88172645463325252ull;
    on(1);
    for (long round = 1; round <= rounds; round++) {
        while (atomic_load(&opened) < round) __builtin_ia32_pause();
        random ^= random << 13; random ^= random >> 7; random ^= random << 17;
        uint64_t until = now() + 200 + random % 50000;
        while (now() < until) __builtin_ia32_pause();
        sell(1);
        atomic_store(&closed[1], round);
    }
    return unused;
}

int main(int count, char **words) {
    rounds = count > 1 ? atol(words[1]) : 1000;
    pthread_t thread;
    long twice = 0;
    pthread_create(&thread, 0, second, 0);
    on(0);
    for (long round = 1; round <= rounds; round++) {
        stock = 1; sold[0] = sold[1] = 0;
        atomic_store(&opened, round);
        sell(0);
        while (atomic_load(&closed[1]) < round) __builtin_ia32_pause();
        twice += sold[0] + sold[1] > 1;
    }
    pthread_join(thread, 0);
    printf("rounds=%ld sold_twice=%ld\n", rounds, twice);
    return 0;
}
