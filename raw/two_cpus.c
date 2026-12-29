/* Two processors of a bare KVM guest each add to a counter of their own. A hardware breakpoint set from outside stops
 * processor 0 at its add; it is held there, and processor 1 must run on. Every stop is checked against the counter. */
#include <fcntl.h>
#include <linux/kvm.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { STOPS = 500, HOLD_US = 2000 };
static int cpu[2];
static struct kvm_run *run[2];
static uint8_t *memory;

static void must(int ok, const char *what) { if (!ok) { perror(what); exit(1); } }
static uint32_t counter(int id) { return __atomic_load_n((uint32_t *)(memory + 0x3000 + 4 * id), __ATOMIC_SEQ_CST); }

static void *other(void *unused) {
    for (;;) {
        if (ioctl(cpu[1], KVM_RUN, 0) < 0) continue;
        if (run[1]->exit_reason == KVM_EXIT_INTR) continue;
        printf("FAIL processor 1 left for reason %u\n", run[1]->exit_reason);
        exit(1);
    }
    return unused;
}

int main(void) {
    int kvm = open("/dev/kvm", O_RDWR); must(kvm >= 0, "/dev/kvm");
    int vm = ioctl(kvm, KVM_CREATE_VM, 0); must(vm >= 0, "KVM_CREATE_VM");
    ioctl(vm, KVM_SET_TSS_ADDR, 0xfffbd000);
    memory = mmap(0, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    must(memory != MAP_FAILED, "mmap");
    /* inc dword [0x3000 + 4 * id]; jmp back */
    for (int id = 0; id < 2; id++) {
        uint8_t code[] = {0x66, 0xff, 0x06, (uint8_t)(4 * id), 0x30, 0xeb, 0xf9};
        memcpy(memory + 0x1000 * (id + 1), code, sizeof code);
    }
    struct kvm_userspace_memory_region slot = {.memory_size = 0x10000, .userspace_addr = (uintptr_t)memory};
    must(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot) == 0, "memory");
    int size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
    for (int id = 0; id < 2; id++) {
        struct kvm_sregs special;
        struct kvm_regs plain = {.rip = 0x1000 * (id + 1), .rflags = 2};
        struct kvm_mp_state runnable = {.mp_state = KVM_MP_STATE_RUNNABLE};
        cpu[id] = ioctl(vm, KVM_CREATE_VCPU, id); must(cpu[id] >= 0, "KVM_CREATE_VCPU");
        run[id] = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, cpu[id], 0); must(run[id] != MAP_FAILED, "kvm_run");
        ioctl(cpu[id], KVM_SET_MP_STATE, &runnable);
        must(ioctl(cpu[id], KVM_GET_SREGS, &special) == 0, "KVM_GET_SREGS");
        special.cs.base = 0; special.cs.selector = 0;
        must(ioctl(cpu[id], KVM_SET_SREGS, &special) == 0, "KVM_SET_SREGS");
        must(ioctl(cpu[id], KVM_SET_REGS, &plain) == 0, "KVM_SET_REGS");
    }
    struct kvm_guest_debug debug = {.control = KVM_GUESTDBG_ENABLE | KVM_GUESTDBG_USE_HW_BP};
    debug.arch.debugreg[0] = 0x1000;
    debug.arch.debugreg[7] = 0x402;
    must(ioctl(cpu[0], KVM_SET_GUEST_DEBUG, &debug) == 0, "KVM_SET_GUEST_DEBUG");

    pthread_t thread;
    pthread_create(&thread, 0, other, 0);
    int wrong = 0, moved = 0, stalled = 0;
    for (int stop = 0; stop < STOPS; stop++) {
        while (ioctl(cpu[0], KVM_RUN, 0) < 0) {}
        if (run[0]->exit_reason != KVM_EXIT_DEBUG) { printf("FAIL processor 0 left for reason %u\n", run[0]->exit_reason); return 1; }
        wrong += run[0]->debug.arch.pc != 0x1000 || counter(0) != (uint32_t)stop;
        uint32_t before = counter(1);
        usleep(HOLD_US);
        stalled += counter(1) == before;
        moved += counter(0) != (uint32_t)stop;
        struct kvm_regs plain;
        must(ioctl(cpu[0], KVM_GET_REGS, &plain) == 0, "KVM_GET_REGS");
        plain.rflags |= 1 << 16; /* resume flag: go past the breakpoint once */
        must(ioctl(cpu[0], KVM_SET_REGS, &plain) == 0, "KVM_SET_REGS");
    }
    int pass = !wrong && !moved && !stalled;
    printf("%s stops=%d wrong_count=%d moved_while_held=%d other_stood_still=%d other_added=%u\n",
           pass ? "PASS" : "FAIL", STOPS, wrong, moved, stalled, counter(1));
    fflush(stdout);
    _exit(!pass);
}
