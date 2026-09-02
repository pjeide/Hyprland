#pragma once

#include <cstddef>

/*
    Guards a region of client-owned SHM while the compositor -- or a GPU driver
    acting on its behalf -- writes into it.

    A wl_shm pool is a file the CLIENT owns and can resize at will. If it
    truncates the file while we still hold the mapping, our next touch of a page
    that no longer has backing store raises SIGBUS and takes the whole compositor
    down with it. libwayland guards its own shm accessors exactly this way
    (wl_shm_buffer_begin_access); Hyprland implements wl_shm itself and so never
    inherited that protection.

    The handler deliberately does NOT unwind. The fault can land deep inside a GPU
    driver -- glReadPixels on the screenshare path is where this was first hit --
    and siglongjmp'ing out of a driver call would leave the GL context in an
    undefined state. Instead it maps an anonymous zero page over the faulting page
    so the store completes harmlessly, and records that it happened. The caller
    checks faulted() afterwards and throws the frame away.

    On destruction a faulted guard restores the pool's shared mapping, so the
    zero pages the handler dropped in do not silently become the client's buffer.
*/
class CShmAccessGuard {
  public:
    // poolBase/poolSize describe the whole mapping (mmap'd from fd at offset 0),
    // not the sub-buffer, so a fault anywhere in the pool can be restored.
    CShmAccessGuard(void* poolBase, size_t poolSize, int fd);
    ~CShmAccessGuard();

    CShmAccessGuard(const CShmAccessGuard&)            = delete;
    CShmAccessGuard& operator=(const CShmAccessGuard&) = delete;

    bool             faulted() const;

  private:
    void*  m_base   = nullptr;
    size_t m_size   = 0;
    int    m_fd     = -1;
    bool   m_active = false;
};
