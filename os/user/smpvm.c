#include "ulib.h"

/* Gate G runs this x86-64 probe only after at least two CPUs are online. */
static unsigned apic_id(void) {
    unsigned a = 1, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d) :: "memory");
    return b >> 24;
}

enum step { START, READY, MAPPED, UPDATED, REMOVE, ABORT };
static int phase;
static unsigned writer_cpu, peer_cpu;
static volatile unsigned *page;

static void publish(enum step next) {
    __atomic_store_n(&phase, next, __ATOMIC_RELEASE);
}

static int wait_for(enum step wanted) {
    unsigned long start = uuptime();
    do {
        int seen = __atomic_load_n(&phase, __ATOMIC_ACQUIRE);
        if (seen == (int)wanted) return 1;
        if (seen == ABORT) break;
        __asm__ volatile("pause");
    } while (uuptime() - start < 5000);
    return 0;
}

static void *peer(void *unused) {
    (void)unused;
    publish(READY);
    if (!wait_for(MAPPED)) return (void *)1L;
    unsigned long start = uuptime();
    do {
        peer_cpu = apic_id();
        if (peer_cpu != writer_cpu) break;
        usleep(10);
    } while (uuptime() - start < 5000);
    if (peer_cpu == writer_cpu || *page != 17) return (void *)2L;
    *page = 29;
    publish(UPDATED);
    if (!wait_for(REMOVE) || *page != 41) return (void *)3L;
    return (void *)(long)umunmap((void *)page, 4096);
}

/* The pipe orders the two writes. Each process checks its own view
 * only after the other has had the opportunity to change the page. */
static int check_cow(void) {
    int pipefd[2];
    if (upipe(pipefd) < 0) return 0;
    int pid = ufork();
    if (pid == 0) {
        char token;
        uclose(pipefd[1]);
        if (uread(pipefd[0], &token, 1) != 1 || *page != 29) uexit(1);
        *page = 53;
        uexit(*page == 53 ? 0 : 2);
    }
    uclose(pipefd[0]);
    *page = 41;
    int sent = pid > 0 && uwrite_fd(pipefd[1], "x", 1) == 1;
    uclose(pipefd[1]);
    return pid > 0 && uwaitpid(pid) == 0 && sent && *page == 41;
}

int main(void) {
    pthread_t tid;
    if (pthread_create(&tid, peer, 0) != 0) return 1;
    int result = 2;
    if (!wait_for(READY)) goto done;
    page = ummap(4096);
    if (!page) goto done;
    writer_cpu = apic_id();
    *page = 17;
    publish(MAPPED);
    result = 3;
    if (!wait_for(UPDATED) || *page != 29) goto done;
    uprintf("smpvm: writer APIC %d, peer APIC %d\n", (int)writer_cpu, (int)peer_cpu);
    result = 4;
    if (!check_cow()) goto done;
    result = 0;
done:
    publish(result ? ABORT : REMOVE);
    int status = -1;
    if (pthread_join(tid, &status) != 0 || status != 0) {
        uprintf("smpvm: peer status %d, main stage %d\n", status, result);
        return result ? result : 5;
    }
    if (result) return result;
    /* The peer removed the shared VMA. Novix rejects a second unmap. */
    return umunmap((void *)page, 4096) < 0 ? 0 : 6;
}
