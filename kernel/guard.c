/* guard.c: survive a crash inside the surface.
 *
 * GUARD (kernel.h) marks a return point before each call into the surface.
 * The signal handler, on its own stack so that a stack overflow is caught too,
 * records where the crash happened and jumps back. A small thread watches for
 * calls that never return.
 *
 * Limit: if the surface dies while it holds a system lock (inside malloc, say)
 * the lock stays held and the next use of it can hang the app. Chisel accepts
 * that: without the guard the same crash would have ended the app anyway. */
#include "kernel.h"
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>

Guard guard;

static uintptr_t stack_lo, stack_hi;
static pthread_t main_thread;
static int hang_limit;

/* Walk frame pointers from the crash. Reads only inside the main stack. */
static void record_stack(const ucontext_t *uc) {
    int n = 0;
    uintptr_t pc = (uintptr_t)__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    uintptr_t lr = (uintptr_t)__darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss);
    uintptr_t fp = (uintptr_t)__darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss);
    guard.pcs[n++] = (void *)pc;
    guard.pcs[n++] = (void *)lr;
    while (n < 24 && fp >= stack_lo && fp + 16 <= stack_hi && !(fp & 7)) {
        uintptr_t next = ((uintptr_t *)fp)[0];
        guard.pcs[n++] = (void *)((uintptr_t *)fp)[1];
        if (next <= fp) break;
        fp = next;
    }
    guard.npcs = n;
}

static void on_signal(int sig, siginfo_t *info, void *context) {
    if (!pthread_main_np() || !guard.depth) {
        if (sig == SIGUSR1) return; /* the slow call returned just in time */
        /* The kernel's own bug: let macOS end us and write its crash report. */
        signal(sig, SIG_DFL);
        if (sig == SIGABRT) raise(sig);
        return;
    }
    guard.sig = sig;
    guard.addr = info->si_addr;
    record_stack(context);
    siglongjmp(guard.env, 1);
}

/* Counts seconds that one guarded call has been running, in ticks rather than
 * clock time so that a paused process is not mistaken for a hung one. */
static void *watchdog(void *unused) {
    (void)unused;
    pthread_setname_np("chisel.watchdog");
    unsigned seen = 0;
    int ticks = 0;
    for (;;) {
        sleep(1);
        if (guard.depth && guard.serial == seen) {
            if (++ticks >= hang_limit) { ticks = 0; pthread_kill(main_thread, SIGUSR1); }
        } else {
            ticks = 0;
            seen = guard.serial;
        }
    }
    return NULL;
}

void guard_install(int hang_seconds) {
    static char alt[128 * 1024];
    main_thread = pthread_self();
    hang_limit = hang_seconds;
    stack_hi = (uintptr_t)pthread_get_stackaddr_np(main_thread);
    stack_lo = stack_hi - pthread_get_stacksize_np(main_thread);
    sigaltstack(&(stack_t){.ss_sp = alt, .ss_size = sizeof alt}, NULL);
    struct sigaction sa = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigemptyset(&sa.sa_mask);
    static const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGUSR1};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, NULL);
    pthread_t t;
    pthread_create(&t, NULL, watchdog, NULL);
    pthread_detach(t);
}

void guard_describe(Buf *out) {
    const char *what = guard.sig == SIGUSR1 ? "hung (never returned)" : strsignal(guard.sig);
    buf_printf(out, "%s in surface->%s", what, guard.where);
    if (guard.sig == SIGSEGV || guard.sig == SIGBUS) buf_printf(out, ", address %p", guard.addr);
    buf_printf(out, "\n");
    for (int i = 0; i < guard.npcs; i++) {
        /* Mask pointer-authentication bits so that dladdr can match. */
        void *pc = (void *)((uintptr_t)guard.pcs[i] & 0x7fffffffffffULL);
        Dl_info d;
        if (!pc || (i == 1 && guard.npcs > 2 && guard.pcs[1] == guard.pcs[2])) continue;
        if (dladdr(pc, &d) && d.dli_sname)
            buf_printf(out, "  %s + %ld  (%s)\n", d.dli_sname,
                       (long)((char *)pc - (char *)d.dli_saddr), strrchr(d.dli_fname, '/') + 1);
        else buf_printf(out, "  %p\n", pc);
    }
}
