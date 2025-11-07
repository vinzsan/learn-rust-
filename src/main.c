#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/sched.h>   // struct clone_args
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/futex.h>
#include <sys/time.h>
#include <syscall.h>
#include <stdint.h>

/* Define SYS_clone3 for x86_64 if not provided */
#ifndef SYS_clone3
# if defined(__x86_64__)
#  define SYS_clone3 435
# else
#  error "Please define SYS_clone3 for your arch"
# endif
#endif

/* futex wrappers */
static int futex_wait(int *addr, int val) {
    return syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, val, NULL, NULL, 0);
}
static int futex_wake(int *addr, int count) {
    return syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, count, NULL, NULL, 0);
}

/* thread function (runs in child thread) */
static void thread_func(void *arg) {
    printf("[thread] started. tid=%ld arg=%s\n", syscall(SYS_gettid), (char*)arg);
    for (int i = 0; i < 3; ++i) {
        printf("[thread] tick %d\n", i);
        sleep(1);
    }
    printf("[thread] exiting\n");
    /* Exit this thread only (SYS_exit), not whole process (exit_group) */
    syscall(SYS_exit, 0);
    __builtin_unreachable();
}

int main(void) {
    const size_t stack_size = 1024 * 1024; /* 1 MiB */
    const size_t pagesize = sysconf(_SC_PAGESIZE);

    /* allocate stack + guard page (guard at lowest address) */
    void *m = mmap(NULL, stack_size + pagesize,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (m == MAP_FAILED) {
        perror("mmap");
        return 1;
    }

    /* protect guard page (optional but recommended) */
    if (mprotect(m, pagesize, PROT_NONE) != 0) {
        perror("mprotect");
        munmap(m, stack_size + pagesize);
        return 1;
    }

    void *stack_base = (char*)m + pagesize;         /* usable stack base (low addr) */
    void *stack_top  = (char*)stack_base + stack_size; /* top (high addr) */

    /* allocate a small integer in shared memory to hold tid and for futex */
    /* using mmap so parent and thread (same VM) share it safely */
    int *tid_word = mmap(NULL, sizeof(int), PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tid_word == MAP_FAILED) {
        perror("mmap tid");
        munmap(m, stack_size + pagesize);
        return 1;
    }
    *tid_word = 0; /* kernel will write tid here */

    /* prepare clone_args */
    struct clone_args args;
    memset(&args, 0, sizeof(args));
    args.flags = CLONE_VM | CLONE_FS | CLONE_FILES |
                 CLONE_SIGHAND | CLONE_SYSVSEM | CLONE_THREAD /* thread semantics */;
    /* IMPORTANT: with CLONE_THREAD, exit_signal must be 0 */
    args.exit_signal = 0;

    /* request kernel to write the child's tid into tid_word and to clear it on exit */
    /* CLONE_CHILD_CLEARTID is a flag that causes kernel to clear *child_tid on exit and futex wake */
    args.flags |= CLONE_CHILD_CLEARTID;
    args.child_tid = (uint64_t)tid_word;  /* pointer seen/written by kernel in child's address space */
    args.parent_tid = (uint64_t)tid_word; /* pointer visible to parent (shared VM) */

    /* pass stack base and size */
    args.stack = (uint64_t)stack_base;
    args.stack_size = (uint64_t)stack_size;

    /* clone3 syscall */
    pid_t ret = syscall(SYS_clone3, &args, sizeof(args));
    if (ret == -1) {
        perror("clone3");
        munmap(tid_word, sizeof(int));
        munmap(m, stack_size + pagesize);
        return 1;
    }

    if (ret == 0) {
        /* child context: must set RSP to top-of-stack (aligned) then call thread_func */
        uintptr_t sp = (uintptr_t)stack_top;
        /* align to 16, and leave space so call frame meets System V ABI */
        sp &= ~((uintptr_t)0xF);
        sp -= 8; /* make RSP % 16 == 8 after call */

        /* Set RSP, set argument in RDI, and CALL thread_func */
        asm volatile(
            "mov %0, %%rsp\n"
            "mov %1, %%rdi\n"
            "call *%2\n"
            :
            : "r"(sp), "r"((void*)"hello-thread"), "r"(thread_func)
            : "rsp", "rdi"
        );

        /* should not reach here; exit thread forcibly */
        syscall(SYS_exit, 0);
        __builtin_unreachable();
    } else {
        /* parent path: ret is child's TID (positive). Wait for kernel to set tid_word != 0 */
        printf("[parent] clone3 returned (tid) = %d\n", (int)ret);

        /* wait until kernel writes the child tid into tid_word */
        while (__atomic_load_n(tid_word, __ATOMIC_ACQUIRE) == 0) {
            /* futex waits only if value still 0 */
            futex_wait(tid_word, 0);
        }
        printf("[parent] noticed tid_word=%d\n", *tid_word);

        /* We can 'join' by waiting for tid_word to become 0 (kernel clears it on thread exit) */
        printf("[parent] join waiting for thread to exit (tid_word -> 0)\n");
        while (__atomic_load_n(tid_word, __ATOMIC_ACQUIRE) != 0) {
            /* Sleep on futex: futex_wait returns when value != expected or got wake */
            futex_wait(tid_word, *tid_word);
            /* loop until becomes 0 */
        }
        printf("[parent] thread has exited (tid_word cleared)\n");

        /* cleanup */
        munmap(tid_word, sizeof(int));
        munmap(m, stack_size + pagesize);
    }

    return 0;
}

