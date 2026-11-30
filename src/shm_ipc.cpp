#include "logpulse.hpp"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>

SharedMemoryBlock* create_shared_memory(int num_workers, int& shm_fd) {
    shm_unlink(SHM_NAME); // Limpia cualquier residuo previo
    shm_fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, 0666);
    if (shm_fd < 0) {
        std::perror("shm_open create");
        return nullptr;
    }

    if (ftruncate(shm_fd, sizeof(SharedMemoryBlock)) < 0) {
        std::perror("ftruncate");
        close(shm_fd);
        shm_unlink(SHM_NAME);
        return nullptr;
    }

    void* ptr = mmap(nullptr, sizeof(SharedMemoryBlock), PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (ptr == MAP_FAILED) {
        std::perror("mmap shm");
        close(shm_fd);
        shm_unlink(SHM_NAME);
        return nullptr;
    }

    auto* shm = static_cast<SharedMemoryBlock*>(ptr);
    std::memset(shm, 0, sizeof(SharedMemoryBlock));
    shm->num_workers = num_workers;

    // Semáforo compartido entre procesos (pshared = 1)
    if (sem_init(&shm->sem, 1, 1) < 0) {
        std::perror("sem_init");
        munmap(shm, sizeof(SharedMemoryBlock));
        close(shm_fd);
        shm_unlink(SHM_NAME);
        return nullptr;
    }

    return shm;
}

SharedMemoryBlock* open_shared_memory(int& shm_fd) {
    shm_fd = shm_open(SHM_NAME, O_RDWR, 0666);
    if (shm_fd < 0) {
        std::perror("shm_open child");
        return nullptr;
    }

    void* ptr = mmap(nullptr, sizeof(SharedMemoryBlock), PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (ptr == MAP_FAILED) {
        std::perror("mmap child");
        close(shm_fd);
        return nullptr;
    }

    return static_cast<SharedMemoryBlock*>(ptr);
}

void destroy_shared_memory(SharedMemoryBlock* shm, int shm_fd, bool is_owner) {
    if (shm) {
        if (is_owner) {
            sem_destroy(&shm->sem);
        }
        munmap(shm, sizeof(SharedMemoryBlock));
    }
    if (shm_fd >= 0) {
        close(shm_fd);
    }
    if (is_owner) {
        shm_unlink(SHM_NAME);
    }
}
