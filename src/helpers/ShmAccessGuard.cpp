#include "ShmAccessGuard.hpp"

#include <csignal>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sys/mman.h>
#include <unistd.h>

namespace {
    struct SAccessState {
        uintptr_t             base    = 0;
        size_t                size    = 0;
        int                   depth   = 0;
        volatile sig_atomic_t faulted = 0;
    };

    // Per-thread: two threads may legitimately be touching different pools.
    // The handler itself is process-wide, which is why it consults this.
    thread_local SAccessState g_state;

    struct sigaction          g_prevAction;
    std::once_flag            g_installOnce;

    void                      sigbusHandler(int signo, siginfo_t* info, void* ctx) {
        const auto& st   = g_state;
        const auto  addr = reinterpret_cast<uintptr_t>(info ? info->si_addr : nullptr);

        // Not a fault we are responsible for. Put back whatever handler was there
        // and return: the faulting instruction re-executes and dies properly,
        // rather than being silently swallowed.
        if (st.depth <= 0 || !addr || addr < st.base || addr >= st.base + st.size) {
            sigaction(SIGBUS, &g_prevAction, nullptr);
            return;
        }

        const auto PAGE = static_cast<size_t>(sysconf(_SC_PAGESIZE));
        auto*      page = reinterpret_cast<void*>(addr & ~static_cast<uintptr_t>(PAGE - 1));

        // Back the faulting page with zeroes so the store can complete. mmap is
        // async-signal-safe; logging and allocation are not, so we do neither here.
        if (mmap(page, PAGE, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) {
            sigaction(SIGBUS, &g_prevAction, nullptr);
            return;
        }

        g_state.faulted = 1;
    }

    void installHandler() {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = sigbusHandler;
        sa.sa_flags     = SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGBUS, &sa, &g_prevAction);
    }
}

CShmAccessGuard::CShmAccessGuard(void* poolBase, size_t poolSize, int fd) : m_base(poolBase), m_size(poolSize), m_fd(fd) {
    if (!poolBase || poolBase == MAP_FAILED || !poolSize)
        return;

    std::call_once(g_installOnce, installHandler);

    // Nested guards keep the outermost range; they are all in the same pool.
    if (g_state.depth == 0) {
        g_state.base    = reinterpret_cast<uintptr_t>(poolBase);
        g_state.size    = poolSize;
        g_state.faulted = 0;
    }

    ++g_state.depth;
    m_active = true;
}

CShmAccessGuard::~CShmAccessGuard() {
    if (!m_active)
        return;

    --g_state.depth;

    if (g_state.depth > 0)
        return;

    // Undo the handler's zero pages: without this the pool would keep the private
    // anonymous pages and the client would quietly read stale data forever.
    if (g_state.faulted && m_fd >= 0)
        mmap(m_base, m_size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, m_fd, 0);

    g_state.base = 0;
    g_state.size = 0;
}

bool CShmAccessGuard::faulted() const {
    return m_active && g_state.faulted != 0;
}
