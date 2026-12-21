// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <climits>
#include <cstdint>
#include <map>
#include <mutex>
#include <unordered_map>
#include <retro_atomic.h>

#ifdef _WIN32
#include <sys/utime.h>
#else
#include <sys/time.h>
#endif
#include <ranges>
#include <vector>
#include <file/file_path.h>
#include <vfs/vfs_implementation.h>
#include "common/enum_names.h"

#include "common/assert.h"
#include "common/combiner.h"
#include "common/error.h"
#include "common/event_count.h"
#include "common/io_stats.h"
#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "common/singleton.h"
#include "core/file_sys/devices/console_device.h"
#include "core/file_sys/devices/deci_tty_device.h"
#include "core/file_sys/devices/logger.h"
#include "core/file_sys/devices/nop_device.h"
#include "core/file_sys/devices/random_device.h"
#include "core/file_sys/devices/rng_device.h"
#include "core/file_sys/devices/srandom_device.h"
#include "core/file_sys/devices/urandom_device.h"
#include "core/file_sys/devices/zero_device.h"
#include "core/file_sys/directories/normal_directory.h"
#include "core/file_sys/directories/pfs_directory.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel_c.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/net/net_kernel.h"
#include "core/memory.h"
#include "kernel.h"

#ifdef _WIN32
#include <io.h>
#include <winsock2.h>
#else
#include <sys/select.h>
#include <sys/stat.h>
#endif

namespace D = Core::Devices;
namespace fs = std::filesystem;
using FactoryDevice = std::function<std::shared_ptr<D::BaseDevice>(u32, const char*, int, u16)>;

#define GET_DEVICE_FD(fd)                                                                          \
    [](u32, const char*, int, u16) {                                                               \
        return Common::Singleton<Core::FileSys::HandleTable>::Instance()->GetFile(fd)->device;     \
    }

// prefix path, only dev devices
static std::map<std::string, FactoryDevice> available_device = {
    // clang-format off
    {"/dev/stdin", GET_DEVICE_FD(0)},
    {"/dev/stdout", GET_DEVICE_FD(1)},
    {"/dev/stderr", GET_DEVICE_FD(2)},

    {"/dev/fd/0", GET_DEVICE_FD(0)},
    {"/dev/fd/1", GET_DEVICE_FD(1)},
    {"/dev/fd/2", GET_DEVICE_FD(2)},

    {"/dev/deci_stdin", GET_DEVICE_FD(0)},
    {"/dev/deci_stdout", GET_DEVICE_FD(1)},
    {"/dev/deci_stderr", GET_DEVICE_FD(2)},

    {"/dev/null", &D::NopDevice::Create},

    {"/dev/urandom",  &D::URandomDevice::Create },
    {"/dev/random",   &D::RandomDevice::Create },
    {"/dev/srandom",  &D::SRandomDevice::Create },
    {"/dev/console",  &D::ConsoleDevice::Create },
    {"/dev/deci_tty6",&D::DeciTtyDevice::Create },
    {"/dev/deci_tty7",&D::DeciTtyDevice::Create },
    {"/dev/rng",      &D::RngDevice::Create },
    {"/dev/zero",  &D::ZeroDevice::Create },
    // clang-format on
};

namespace Libraries::Kernel {

namespace {

struct FlockState {
    Common::Combiner mtx;
    Common::EventCount changed;
    bool is_exclusive = false;
    Core::FileSys::File* exclusive_owner = nullptr;
    std::unordered_map<Core::FileSys::File*, u32> shared_holders;
    u32 total_waiters = 0;
};

Common::Combiner g_flock_map_mtx;
std::unordered_map<std::string, std::shared_ptr<FlockState>> g_flock_states;

std::string GetFileLockKey(Core::FileSys::File* file) {
    if (!file->m_host_name.empty()) {
        return file->m_host_name.string();
    }
    return file->m_guest_name;
}

void ReleaseFlockState(Core::FileSys::File* file) {
    const std::string key = GetFileLockKey(file);
    std::shared_ptr<FlockState> state;
    g_flock_map_mtx.Run([&] {
        auto it = g_flock_states.find(key);
        if (it != g_flock_states.end()) {
            state = it->second;
        }
    });
    if (state) {
        state->mtx.Run([&] {
            bool changed = false;
            if (state->is_exclusive && state->exclusive_owner == file) {
                state->is_exclusive = false;
                state->exclusive_owner = nullptr;
                changed = true;
            }
            if (state->shared_holders.erase(file) > 0) {
                changed = true;
            }
            if (changed) {
                state->changed.Notify();
            }
            if (!state->is_exclusive && state->shared_holders.empty() &&
                state->total_waiters == 0) {
                g_flock_map_mtx.Run([&] {
                    if (!state->is_exclusive && state->shared_holders.empty() &&
                        state->total_waiters == 0) {
                        g_flock_states.erase(key);
                    }
                });
            }
        });
    }
}

} // anonymous namespace

s32 PS4_SYSV_ABI open(const char* raw_path, s32 flags, u16 mode) {
    LOG_INFO(Kernel_Fs, "path = %s flags = 0x%x mode = %#o", raw_path, flags, mode);

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();

    bool read = (flags & 0x3) == ORBIS_KERNEL_O_RDONLY;
    bool write = (flags & 0x3) == ORBIS_KERNEL_O_WRONLY;
    bool rdwr = (flags & 0x3) == ORBIS_KERNEL_O_RDWR;

    if (!read && !write && !rdwr) {
        // Start by checking for invalid flags.
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path %s failed, invalid flags 0x%x", raw_path, flags);
        return -1;
    }

    if (strlen(raw_path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        LOG_ERROR(Kernel_Fs, "Opening path %s failed, path is too long", raw_path);
        return -1;
    }

    bool nonblock = (flags & ORBIS_KERNEL_O_NONBLOCK) != 0;
    bool append = (flags & ORBIS_KERNEL_O_APPEND) != 0;
    // Flags fsync and sync behave the same
    bool sync = (flags & ORBIS_KERNEL_O_SYNC) != 0 || (flags & ORBIS_KERNEL_O_FSYNC) != 0;
    bool create = (flags & ORBIS_KERNEL_O_CREAT) != 0;
    bool truncate = (flags & ORBIS_KERNEL_O_TRUNC) != 0;
    bool excl = (flags & ORBIS_KERNEL_O_EXCL) != 0;
    bool dsync = (flags & ORBIS_KERNEL_O_DSYNC) != 0;
    bool direct = (flags & ORBIS_KERNEL_O_DIRECT) != 0;
    bool directory = (flags & ORBIS_KERNEL_O_DIRECTORY) != 0;

    if (sync || direct || dsync || nonblock) {
        LOG_WARNING(Kernel_Fs, "flags 0x%x not fully handled", flags);
    }

    const auto sanitized_path = Core::FileSys::MntPoints::SanitizeGuestPath(raw_path);
    if (!sanitized_path) {
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path %s failed, invalid path", raw_path);
        return -1;
    }
    const std::string& path = *sanitized_path;
    u32 handle = h->CreateHandle();
    auto* file = h->GetFile(handle);
    retro_atomic_store_release_int(&file->open_flags, flags);

    if (path.starts_with("/dev/")) {
        for (const auto& [prefix, factory] : available_device) {
            if (path == prefix) {
                (void)retro_atomic_exchange_int(&file->is_opened, 1);
                (void)retro_atomic_exchange_int(&file->type,
                                                static_cast<int>(Core::FileSys::FileType::Device));
                file->m_guest_name = path;
                file->device = factory(handle, path.data(), flags, mode);
                return handle;
            }
        }
    }

    bool read_only = false;
    file->m_guest_name = path;
    file->m_host_name = mnt->GetHostPath(file->m_guest_name, &read_only);
    // What is there, from one look: whether it exists and whether it is a directory together
    auto kind = mnt->Kind(file->m_guest_name);
    const bool exists = kind != Core::FileSys::PathKind::None;

    if (create) {
        if (excl && exists) {
            // Error if file exists
            h->DeleteHandle(handle);
            *__Error() = POSIX_EEXIST;
            LOG_ERROR(Kernel_Fs, "Creating %s failed, file already exists", raw_path);
            return -1;
        }

        if (!exists) {
            if (read_only) {
                // Can't create files in a read only directory
                h->DeleteHandle(handle);
                *__Error() = POSIX_EROFS;
                LOG_ERROR(Kernel_Fs, "Creating %s failed, path is read-only", raw_path);
                return -1;
            }
            // Create a file if it doesn't exist
            Common::FS::IOFile out(file->m_host_name, Common::FS::FileAccessMode::Create);
            kind = Core::FileSys::PathKind::File;
        }
    } else if (!exists) {
        // If we're not creating a file, and it doesn't exist, return ENOENT
        h->DeleteHandle(handle);
        *__Error() = POSIX_ENOENT;
        LOG_ERROR(Kernel_Fs, "Opening path %s failed, file does not exist", raw_path);
        return -1;
    }

    if (kind == Core::FileSys::PathKind::Directory || directory) {
        // Directories can be opened even if the directory flag isn't set.
        // In these cases, error behavior is identical to the directory code path.
        directory = true;
    }

    if (directory) {
        if (kind != Core::FileSys::PathKind::Directory) {
            // If the opened file is not a directory, return ENOTDIR.
            // This will trigger when create & directory is specified, this is expected.
            h->DeleteHandle(handle);
            *__Error() = POSIX_ENOTDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory %s failed, file is not a directory", raw_path);
            return -1;
        }

        if (write || rdwr) {
            // Cannot open directories with any type of write access
            h->DeleteHandle(handle);
            *__Error() = POSIX_EISDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory %s failed, cannot open directories for writing",
                      raw_path);
            return -1;
        }

        if (truncate) {
            // Cannot open directories with truncate
            h->DeleteHandle(handle);
            *__Error() = POSIX_EISDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory %s failed, cannot truncate directories",
                      raw_path);
            return -1;
        }

        (void)retro_atomic_exchange_int(&file->type,
                                        static_cast<int>(Core::FileSys::FileType::Directory));
        (void)retro_atomic_exchange_int(&file->is_opened, 1);
        if (file->m_guest_name.starts_with("/app0") || file->m_guest_name.starts_with("/addcont")) {
            // TODO: Properly identify type for paths like "/app0/.."
            file->directory = Core::Directories::PfsDirectory::Create(file->m_guest_name);
        } else {
            file->directory = Core::Directories::NormalDirectory::Create(file->m_guest_name);
        }
    } else {
        (void)retro_atomic_exchange_int(&file->type,
                                        static_cast<int>(Core::FileSys::FileType::Regular));

        // Reject writes to read-only mounts up front, so we can report
        // the right errno instead of a generic open failure.
        if ((write || rdwr || truncate) && read_only) {
            h->DeleteHandle(handle);
            *__Error() = POSIX_EROFS;
            LOG_ERROR(Kernel_Fs, "Opening %s for writing failed, path is read-only", raw_path);
            return -1;
        }

        // Map the guest open flags onto a single host access mode.
        Common::FS::FileAccessMode access_mode;
        if (truncate) {
            access_mode = Common::FS::FileAccessMode::ReadWrite;
        } else if (read) {
            access_mode = Common::FS::FileAccessMode::Read;
        } else if (write) {
            access_mode =
                append ? Common::FS::FileAccessMode::Append : Common::FS::FileAccessMode::Write;
        } else if (rdwr) {
            access_mode = append ? Common::FS::FileAccessMode::ReadAppend
                                 : Common::FS::FileAccessMode::ReadWrite;
        } else {
            access_mode = Common::FS::FileAccessMode::Read;
        }

        file->handle = mnt->Open(file->m_guest_name, access_mode);
        if (!file->handle || !file->handle->IsOpen()) {
            h->DeleteHandle(handle);
            auto mount = mnt->GetMount(raw_path);
            *__Error() =
                mount ? (write || rdwr || truncate) && mount->read_only ? POSIX_EROFS : POSIX_EIO
                      : POSIX_EINVAL;
            LOG_ERROR(Kernel_Fs, "Opening %s failed, backend did not serve the file", raw_path);
            return -1;
        }

        if (truncate) {
            if (auto* host = file->handle->GetHostFile()) {
                host->SetSize(0);
            }
        }
    }

    (void)retro_atomic_exchange_int(&file->is_opened, 1);
    return handle;
}

// fcntl, the commands a C library and a socket user make (the numbers are the console's
// kernel's, FreeBSD's). It was a stub returning 0 for a module that imports it (Code Vein's
// do): F_GETFL said every file was opened read-only with no flags, and F_SETFL with
// O_NONBLOCK left a socket blocking.
s32 PS4_SYSV_ABI posix_fcntl(s32 fd, s32 cmd, u64 arg) {
    static constexpr s32 F_GETFD_ = 1, F_SETFD_ = 2, F_GETFL_ = 3, F_SETFL_ = 4, F_GETOWN_ = 5,
                         F_SETOWN_ = 6, F_GETLK_ = 11, F_SETLK_ = 12, F_SETLKW_ = 13;
    static constexpr s32 O_NONBLOCK_ = 0x4, O_APPEND_ = 0x8;
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }
    switch (cmd) {
    case F_GETFD_:
        // Close-on-exec: there is no exec
        return 0;
    case F_SETFD_:
    case F_GETOWN_:
    case F_SETOWN_:
        return 0;
    case F_GETFL_: {
        s32 flags = retro_atomic_load_acquire_int(&file->open_flags);
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Socket) {
            flags |= 2; // a socket is read and written
        }
        return flags;
    }
    case F_SETFL_: {
        // Only these two can be changed after the open
        const s32 changeable = O_NONBLOCK_ | O_APPEND_;
        const s32 before = retro_atomic_load_acquire_int(&file->open_flags);
        const s32 flags = (before & ~changeable) | (static_cast<s32>(arg) & changeable);
        retro_atomic_store_release_int(&file->open_flags, flags);
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Socket) {
            const s32 on = (flags & O_NONBLOCK_) != 0;
            return Libraries::Net::sys_setsockopt(fd, 0xffff /* the socket's own options */,
                                                  0x1200 /* non-blocking */, &on, sizeof(on));
        }
        return 0;
    }
    case F_GETLK_:
    case F_SETLK_:
    case F_SETLKW_:
        // One process: no other holds a lock on a part of a file
        return 0;
    default: {
        static retro_atomic_int_t said{};
        if (retro_atomic_exchange_int(&said, 1) == 0) {
            LOG_ERROR(Kernel_Fs, "fcntl(%d, %d): a command that is not there (said once)", fd,
                      cmd);
        }
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    }
}

s32 PS4_SYSV_ABI posix_open(const char* filename, s32 flags, u16 mode) {
    return open(filename, flags, mode);
}

s32 PS4_SYSV_ABI sceKernelOpen(const char* path, s32 flags, /* SceKernelMode*/ u16 mode) {
    s32 result = open(path, flags, mode);
    if (result < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI close(s32 fd) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }
    if (fd < 3) {
        *__Error() = POSIX_EPERM;
        return -1;
    }
    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
        Core::FileSys::FileType::Socket) {
        return Libraries::Net::KernelClose(fd);
    }
    ReleaseFlockState(file);
    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
        Core::FileSys::FileType::Regular) {
        file->handle.reset();
    }
    (void)retro_atomic_exchange_int(&file->is_opened, 0);
    LOG_INFO(Kernel_Fs, "Closing %s", (file->m_guest_name).c_str());
    // FIXME: Lock file mutex before deleting it?
    h->DeleteHandle(fd);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_close(s32 fd) {
    return close(fd);
}

s32 PS4_SYSV_ABI sceKernelClose(s32 fd) {
    s32 result = close(fd);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI write(s32 fd, const void* buf, u64 nbytes) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
        Core::FileSys::FileType::Socket) {
        return Libraries::Net::KernelWrite(fd, buf, nbytes);
    }
    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->write(buf, nbytes);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        if (file->IsReadOnly()) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        return file->Write(buf, nbytes);
    });
}

s64 PS4_SYSV_ABI posix_write(s32 fd, const void* buf, u64 nbytes) {
    return write(fd, buf, nbytes);
}

s64 PS4_SYSV_ABI sceKernelWrite(s32 fd, const void* buf, u64 nbytes) {
    s64 result = write(fd, buf, nbytes);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

// For a file read with read(): the guest's buffer may be a page the memory tracker protects,
// which read() fails on with EFAULT, so such a read goes through here and is copied in, a chunk
// at a time through a buffer of fixed size: a read never allocates, however large.
static constexpr u64 FileBounceSize = 256_KB;
static thread_local std::unique_ptr<u8[]> file_buf{};

// @at: the offset of a positional read (pread), or -1 for a read at the file position
static s64 ReadFileBody(Core::FileSys::File* file, void* buf, u64 nbytes, s64 at) {
    const auto* memory = Core::Memory::Instance();
    // Invalidate up to the actual number of bytes that could be read.
    const u64 size = file->GetSize();
    const u64 from = at >= 0 ? static_cast<u64>(at) : static_cast<u64>(file->Tell());
    const u64 remaining = from < size ? size - from : 0;
    memory->InvalidateMemory(reinterpret_cast<VAddr>(buf), std::min<u64>(nbytes, remaining));
    // The whole buffer, not only what the file has now: it may have grown since it was asked
    const bool tracked = memory->TouchesGpuMemory(reinterpret_cast<VAddr>(buf), nbytes);
    const auto read = [&](void* dst, u64 n, u64 offset) -> s64 {
        return at >= 0 ? file->ReadAt(dst, n, offset) : file->Read(dst, n);
    };
    if (file->ReadsInPlace()) {
        // A mapped file or a decoder writes with the emulator's own code, whose writes to a
        // protected page the tracker's fault handler serves
        return read(buf, nbytes, from);
    }
    s64 total = 0;
    if (!tracked) {
        // Straight into the guest's buffer: memory that is not the GPU's has no protection a
        // read() could fail on
        const s64 bytes = read(buf, nbytes, from);
        if (bytes >= 0 && (static_cast<u64>(bytes) == nbytes || from + bytes >= size)) {
            return bytes; // all of it, or to the end of the file
        }
        // Short of the end, or failed: a page the tracker protects though it is not GPU
        // memory (it tracks such a region now and then). The rest goes through the copy.
        total = bytes > 0 ? bytes : 0;
        if (at < 0 && !file->Seek(static_cast<s64>(from) + total)) {
            return total > 0 ? total : -1;
        }
    }
    if (!file_buf) {
        // Once per thread, on its first read of such a file
        file_buf = std::make_unique_for_overwrite<u8[]>(FileBounceSize);
    }
    u8* dst = static_cast<u8*>(buf);
    while (static_cast<u64>(total) < nbytes) {
        const u64 chunk = std::min<u64>(nbytes - total, FileBounceSize);
        const s64 bytes = read(file_buf.get(), chunk, from + total);
        if (bytes < 0) {
            return total > 0 ? total : bytes;
        }
        std::memcpy(dst + total, file_buf.get(), bytes);
        total += bytes;
        if (static_cast<u64>(bytes) < chunk) {
            break; // end of file
        }
    }
    return total;
}

// Counted for the frame notes (common/io_stats.h)
static s64 ReadFileImpl(Core::FileSys::File* file, void* buf, u64 nbytes, s64 at) {
    const s64 bytes = ReadFileBody(file, buf, nbytes, at);
    if (bytes > 0) {
        io_stats_read(static_cast<u64>(bytes));
    }
    return bytes;
}

s64 ReadFile(Core::FileSys::File* file, void* buf, u64 nbytes) {
    return ReadFileImpl(file, buf, nbytes, -1);
}

s64 PS4_SYSV_ABI readv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->readv(iov, iovcnt);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            s64 result = file->directory->readv(iov, iovcnt);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        }

        if (file->IsWriteOnly()) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        s64 total_read = 0;
        for (s32 i = 0; i < iovcnt; i++) {
            total_read += ReadFile(file, iov[i].iov_base, iov[i].iov_len);
        }
        return total_read;
    });
}

s64 PS4_SYSV_ABI posix_readv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    return readv(fd, iov, iovcnt);
}

s64 PS4_SYSV_ABI sceKernelReadv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    s64 result = readv(fd, iov, iovcnt);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

// The guest's iovecs are libretro-common's spans, field for field: handed over as they are,
// not gathered into a buffer and not taken one call a piece
static_assert(sizeof(OrbisKernelIovec) == sizeof(retro_vfs_span) &&
              offsetof(OrbisKernelIovec, iov_base) == offsetof(retro_vfs_span, data) &&
              offsetof(OrbisKernelIovec, iov_len) == offsetof(retro_vfs_span, len));

// Writes the pieces at the file's position: as one gathered write where the file's backend has
// one, else a piece at a time
static s64 WriteIovecs(Core::FileSys::File* file, const OrbisKernelIovec* iov, s32 iovcnt) {
    if (iovcnt > 0) {
        const s64 written = file->Writev(reinterpret_cast<const retro_vfs_span*>(iov),
                                         static_cast<size_t>(iovcnt));
        if (written >= 0) {
            return written;
        }
    }
    s64 total_written = 0;
    for (s32 i = 0; i < iovcnt; i++) {
        total_written += file->Write(iov[i].iov_base, iov[i].iov_len);
    }
    return total_written;
}

s64 PS4_SYSV_ABI writev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->writev(iov, iovcnt);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        if (file->IsReadOnly()) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        return WriteIovecs(file, iov, iovcnt);
    });
}

s64 PS4_SYSV_ABI posix_writev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    return writev(fd, iov, iovcnt);
}

s64 PS4_SYSV_ABI sceKernelWritev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    s64 result = writev(fd, iov, iovcnt);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_lseek(s32 fd, s64 offset, s32 whence) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->lseek(offset, whence);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            s64 result = file->directory->lseek(offset, whence);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        }

        Common::FS::SeekOrigin origin{};
        if (whence == 0) {
            origin = Common::FS::SeekOrigin::SetOrigin;
        } else if (whence == 1) {
            origin = Common::FS::SeekOrigin::CurrentPosition;
        } else if (whence == 2) {
            origin = Common::FS::SeekOrigin::End;
        } else if (whence == 3 || whence == 4) {
            // whence parameter belongs to an unsupported POSIX extension
            *__Error() = POSIX_ENOTTY;
            return -1;
        } else {
            // whence parameter is invalid
            *__Error() = POSIX_EINVAL;
            return -1;
        }

        if (!file->Seek(offset, origin)) {
            if (errno != 0) {
                // Seek failed in platform-specific code, errno needs to be converted.
                SetPosixErrno(errno);
                return -1;
            }
            // Shouldn't be possible, but just in case.
            return -1;
        }

        s64 result = file->Tell();
        if (result < 0) {
            // Tell failed in platform-specific code, errno needs to be converted.
            SetPosixErrno(errno);
            return -1;
        }
        return result;
    });
}

s64 PS4_SYSV_ABI sceKernelLseek(s32 fd, s64 offset, s32 whence) {
    s64 result = posix_lseek(fd, offset, whence);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI read(s32 fd, void* buf, u64 nbytes) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
        Core::FileSys::FileType::Socket) {
        return Libraries::Net::KernelRead(fd, buf, nbytes);
    }
    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->read(buf, nbytes);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            s64 result = file->directory->read(buf, nbytes);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        }

        if (file->IsWriteOnly()) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        return ReadFile(file, buf, nbytes);
    });
}

s64 PS4_SYSV_ABI posix_read(s32 fd, void* buf, u64 nbytes) {
    return read(fd, buf, nbytes);
}

s64 PS4_SYSV_ABI sceKernelRead(s32 fd, void* buf, u64 nbytes) {
    s64 result = read(fd, buf, nbytes);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_mkdir(const char* path, u16 mode) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    LOG_INFO(Kernel_Fs, "path = %s mode = %#o", path, mode);
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    std::string sanitized_path(path);
    while (sanitized_path.length() > 1 && sanitized_path.back() == '/') {
        sanitized_path.pop_back();
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool ro = false;
    const auto dir_name = mnt->GetHostPath(sanitized_path, &ro);
    LOG_INFO(Kernel_Fs, "path = %s -> host = %s", path, (dir_name.string()).c_str());

    if (mnt->Exists(sanitized_path)) {
        *__Error() = POSIX_EEXIST;
        return -1;
    }

    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (dir_name.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    errno = 0;
    const int made = retro_vfs_mkdir_impl(Common::FS::PathToUTF8String(dir_name).c_str());
    if (made != 0) {
        const int error = errno;
        if (made == -2) {
            *__Error() = POSIX_EEXIST;
        } else if (!Common::FS::IsDirectory(dir_name.parent_path())) {
            *__Error() = POSIX_ENOENT;
        } else {
            *__Error() = (error == EACCES || error == EPERM) ? POSIX_EACCES : POSIX_EIO;
        }
        return -1;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelMkdir(const char* path, u16 mode) {
    s32 result = posix_mkdir(path, mode);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_rmdir(const char* path) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool ro = false;

    std::string sanitized_path(path);
    while (sanitized_path.length() > 1 && sanitized_path.back() == '/') {
        sanitized_path.pop_back();
    }

    const auto* mount = mnt->GetMount(sanitized_path);
    if (sanitized_path == "/" || (mount && sanitized_path == mount->mount)) {
        LOG_WARNING(Kernel_Fs, "Cannot remove mount point '%s'", (sanitized_path).c_str());
        *__Error() = POSIX_EBUSY;
        return -1;
    }

    const fs::path dir_name = mnt->GetHostPath(sanitized_path, &ro);
    LOG_INFO(Kernel_Fs, "path = %s -> host = %s", path, (dir_name.string()).c_str());

    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (dir_name.empty() || !Common::FS::Exists(dir_name)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    if (!Common::FS::IsDirectory(dir_name)) {
        *__Error() = POSIX_ENOTDIR;
        return -1;
    }

    errno = 0;
    if (!path_rmdir(Common::FS::PathToUTF8String(dir_name).c_str())) {
        const int error = errno;
        bool empty = true;
        Common::FS::ForEachEntry(dir_name, [&](std::string_view, bool) { empty = false; });
        if (!empty) {
            *__Error() = POSIX_ENOTEMPTY;
            return -1;
        }
        LOG_ERROR(Kernel_Fs, "rmdir failed: errno %d", error);
        *__Error() = (error == EACCES || error == EPERM) ? POSIX_EACCES : POSIX_EIO;
        return -1;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelRmdir(const char* path) {
    s32 result = posix_rmdir(path);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_access(const char* path, s32 mode) {
    LOG_INFO(Kernel_Fs, "(PARTIAL) path = %s, mode = %d", path, mode);
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const bool is_dir = mnt->IsDirectory(path);
    const bool is_file = !is_dir && mnt->Exists(path);
    const bool is_root = strncmp(path, "/", 2) == 0;
    if (!is_dir && !is_file && !is_root) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (is_root) {
        LOG_WARNING(Kernel_Fs, "Checking accessibility of filesystem root");
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_chdir(const char* path) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) path = %s", path ? path : "null");
    return 0;
}

s32 PS4_SYSV_ABI posix_stat(const char* path, OrbisKernelStat* sb) {
    LOG_DEBUG(Kernel_Fs, "(PARTIAL) path = %s", path);
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto path_name = mnt->GetHostPath(path);
    std::memset(sb, 0, sizeof(OrbisKernelStat));

    const bool is_dir = mnt->IsDirectory(path);
    const bool is_file = !is_dir && mnt->Exists(path);
    const bool is_root = strncmp(path, "/", 2) == 0;
    if (!is_dir && !is_file && !is_root) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (is_root) {
        LOG_WARNING(Kernel_Fs, "Attempting to access filesystem root");
        sb->st_mode = 0000777u | 0040000u;
        sb->st_size = 65536;
        sb->st_blksize = 65536;
        sb->st_blocks = 128;
        return ORBIS_OK;
    }

    if (is_dir) {
        sb->st_mode = 0000777u | 0040000u;
        sb->st_size = 65536;
        sb->st_blksize = 65536;
        sb->st_blocks = 128;
        if (const auto info = Common::FS::GetFileInfo(path_name)) {
            sb->st_mtim.tv_sec = info->mtime_sec;
        }
        // TODO incomplete
    } else {
        sb->st_mode = 0000777u | 0100000u;
        Core::FileSys::FileStat fst{};
        if (!mnt->Stat(path, fst)) {
            LOG_ERROR(Kernel_Fs, "Could not get metadata for %s", path);
            *__Error() = POSIX_EIO;
            return -1;
        }
        if (fst.inode == 0) {
            *__Error() = POSIX_EIO;
            return -1;
        }
        sb->st_ino = fst.inode;
        sb->st_size = static_cast<s64>(fst.size);
        if (fst.mtime_sec != 0 || fst.mtime_nsec != 0) {
            sb->st_mtim.tv_sec = fst.mtime_sec;
            sb->st_mtim.tv_nsec = fst.mtime_nsec;
            sb->st_atim.tv_sec = fst.atime_sec;
            sb->st_atim.tv_nsec = fst.atime_nsec;
            sb->st_ctim.tv_sec = fst.ctime_sec;
            sb->st_ctim.tv_nsec = fst.ctime_nsec;
        } else if (const auto info = Common::FS::GetFileInfo(path_name)) {
            sb->st_mtim.tv_sec = info->mtime_sec;
        }
        sb->st_blksize = 512;
        sb->st_blocks = (sb->st_size + 511) / 512;
        // TODO incomplete
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_lstat(const char* path, OrbisKernelStat* sb) {
    return posix_stat(path, sb);
}

s32 PS4_SYSV_ABI sceKernelStat(const char* path, OrbisKernelStat* sb) {
    s32 result = posix_stat(path, sb);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d, path = %s", *__Error(), path ? path : "null");
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI sceKernelCheckReachability(const char* path) {
    if (strlen(path) > 255) {
        return ORBIS_KERNEL_ERROR_ENAMETOOLONG;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    std::string_view guest_path{path};
    if (guest_path == "/") {
        return ORBIS_OK;
    }
    for (const auto& prefix : available_device | std::views::keys) {
        if (guest_path.starts_with(prefix)) {
            return ORBIS_OK;
        }
    }
    const auto path_name = mnt->GetHostPath(guest_path);
    if (!mnt->Exists(guest_path)) {
        return ORBIS_KERNEL_ERROR_ENOENT;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI fstat(s32 fd, OrbisKernelStat* sb) {
    LOG_DEBUG(Kernel_Fs, "(PARTIAL) fd = %d", fd);
    if (sb == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }
    std::memset(sb, 0, sizeof(OrbisKernelStat));

    switch (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type))) {
    case Core::FileSys::FileType::Device: {
        s32 result = file->device->fstat(sb);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    case Core::FileSys::FileType::Regular: {
        sb->st_mode = 0000777u | 0100000u;
        sb->st_blksize = 512;
        Core::FileSys::FileStat fst{};
        if (file->handle) {
            file->handle->Stat(fst);
        }
        if (fst.inode == 0) {
            *__Error() = POSIX_EIO;
            return -1;
        }
        sb->st_ino = fst.inode;
        sb->st_size = static_cast<s64>(fst.size);
        sb->st_blocks = (sb->st_size + 511) / 512;
        sb->st_mtim.tv_sec = fst.mtime_sec;
        sb->st_mtim.tv_nsec = fst.mtime_nsec;
        sb->st_atim.tv_sec = fst.atime_sec;
        sb->st_atim.tv_nsec = fst.atime_nsec;
        sb->st_ctim.tv_sec = fst.ctime_sec;
        sb->st_ctim.tv_nsec = fst.ctime_nsec;
        // TODO incomplete
        break;
    }
    case Core::FileSys::FileType::Directory: {
        s32 result = file->directory->fstat(sb);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    case Core::FileSys::FileType::Socket: {
        return Libraries::Net::KernelFstat(fd, sb);
    }
    case Core::FileSys::FileType::Equeue: {
        LOG_ERROR(Kernel_Fs, "(STUBBED) file type %s",
                  enum_name(&enum_names_Core_FileSys_FileType,
                            static_cast<s64>(static_cast<Core::FileSys::FileType>(
                                retro_atomic_load_seq_cst_int(&file->type)))));
        break;
    }
    default:
        UNREACHABLE_MSG("%u", u32(static_cast<Core::FileSys::FileType>(
                                  retro_atomic_load_seq_cst_int(&file->type))));
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_fstat(s32 fd, OrbisKernelStat* sb) {
    return fstat(fd, sb);
}

s32 PS4_SYSV_ABI sceKernelFstat(s32 fd, OrbisKernelStat* sb) {
    s32 result = fstat(fd, sb);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_ftruncate(s32 fd, s64 length) {
    if (length < 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);

    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
        Core::FileSys::FileType::Device) {
        s32 result = file->device->ftruncate(length);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Directory ||
        (file->handle && file->handle->IsReadOnly())) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    if (file->m_host_name.empty()) {
        *__Error() = POSIX_EACCES;
        return -1;
    }
    auto* host = file->GetHostFile();
    if (host == nullptr) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (!host->SetSize(length)) {
        *__Error() = POSIX_EIO;
        return -1;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelFtruncate(s32 fd, s64 length) {
    s32 result = posix_ftruncate(fd, length);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_truncate(const char* path, s64 length) {
    if (!path) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    if (length < 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (mnt->IsDirectory(path)) {
        *__Error() = POSIX_EISDIR;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    Common::FS::IOFile file;
    if (const int error = file.Open(host_path, Common::FS::FileAccessMode::ReadWrite); error != 0) {
        *__Error() = NativeToPosixErrno(error);
        return -1;
    }
    if (!file.SetSize(static_cast<u64>(length))) {
        *__Error() = POSIX_EIO;
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelTruncate(const char* path, s64 length) {
    s32 result = posix_truncate(path, length);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "path = %s, length = %" PRId64 ", error = %d", path ? path : "(null)",
                  length, *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_chmod(const char* path, u32 mode) {
    if (!path) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    // What a host keeps of a mode: whether the file can be written
    if (!path_set_readonly(Common::FS::PathToUTF8String(host_path).c_str(), (mode & 0222) == 0)) {
        *__Error() = Common::FS::Exists(host_path) ? POSIX_EIO : POSIX_ENOENT;
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelChmod(const char* path, u32 mode) {
    s32 result = posix_chmod(path, mode);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "path = %s, mode = %o, error = %d", path ? path : "(null)", mode,
                  *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_fchmod(s32 fd, u32 mode) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) !=
            Core::FileSys::FileType::Regular &&
        static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) !=
            Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto* mount = mnt->GetMount(file->m_guest_name);
    if ((file->handle && file->handle->IsReadOnly()) || (mount && mount->read_only)) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (file->m_host_name.empty()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (!path_set_readonly(Common::FS::PathToUTF8String(file->m_host_name).c_str(),
                           (mode & 0222) == 0)) {
        *__Error() = POSIX_EIO;
        return -1;
    }

    return 0;
}

s32 PS4_SYSV_ABI sceKernelFchmod(s32 fd, u32 mode) {
    s32 result = posix_fchmod(fd, mode);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "fd = %d, mode = %o, error = %d", fd, mode, *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_utimes(const char* path, const OrbisKernelTimeval* times) {
    if (!path) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    if (times) {
        if (times[0].tv_usec < 0 || times[0].tv_usec >= 1'000'000 || times[1].tv_usec < 0 ||
            times[1].tv_usec >= 1'000'000) {
            *__Error() = POSIX_EINVAL;
            return -1;
        }
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

#ifdef _WIN32
    if (times) {
        struct __utimbuf64 ubuf;
        ubuf.actime = times[0].tv_sec;
        ubuf.modtime = times[1].tv_sec;
        if (_wutime64(host_path.c_str(), &ubuf) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (_wutime64(host_path.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#else
    if (times) {
        struct timeval tv[2];
        tv[0].tv_sec = static_cast<time_t>(times[0].tv_sec);
        tv[0].tv_usec = static_cast<suseconds_t>(times[0].tv_usec);
        tv[1].tv_sec = static_cast<time_t>(times[1].tv_sec);
        tv[1].tv_usec = static_cast<suseconds_t>(times[1].tv_usec);
        if (::utimes(host_path.c_str(), tv) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (::utimes(host_path.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#endif

    return 0;
}

s32 PS4_SYSV_ABI sceKernelUtimes(const char* path, const OrbisKernelTimeval* times) {
    s32 result = posix_utimes(path, times);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "path = %s, error = %d", path ? path : "(null)", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_futimes(s32 fd, const OrbisKernelTimeval* times) {
    if (times) {
        if (times[0].tv_usec < 0 || times[0].tv_usec >= 1'000'000 || times[1].tv_usec < 0 ||
            times[1].tv_usec >= 1'000'000) {
            *__Error() = POSIX_EINVAL;
            return -1;
        }
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) !=
            Core::FileSys::FileType::Regular &&
        static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) !=
            Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto* mount = mnt->GetMount(file->m_guest_name);
    if ((file->handle && file->handle->IsReadOnly()) || (mount && mount->read_only)) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (file->m_host_name.empty()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

#ifdef _WIN32
    if (times) {
        struct __utimbuf64 ubuf;
        ubuf.actime = times[0].tv_sec;
        ubuf.modtime = times[1].tv_sec;
        if (_wutime64(file->m_host_name.c_str(), &ubuf) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (_wutime64(file->m_host_name.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#else
    if (times) {
        struct timeval tv[2];
        tv[0].tv_sec = static_cast<time_t>(times[0].tv_sec);
        tv[0].tv_usec = static_cast<suseconds_t>(times[0].tv_usec);
        tv[1].tv_sec = static_cast<time_t>(times[1].tv_sec);
        tv[1].tv_usec = static_cast<suseconds_t>(times[1].tv_usec);
        if (::utimes(file->m_host_name.c_str(), tv) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (::utimes(file->m_host_name.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#endif

    return 0;
}

s32 PS4_SYSV_ABI sceKernelFutimes(s32 fd, const OrbisKernelTimeval* times) {
    s32 result = posix_futimes(fd, times);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "fd = %d, error = %d", fd, *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_rename(const char* from, const char* to) {
    if (from == nullptr || to == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (from[0] == '\0' || to[0] == '\0') {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (strlen(from) > 255 || strlen(to) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool ro = false;
    const auto src_path = mnt->GetHostPath(from, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (!Common::FS::Exists(src_path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    const auto dst_path = mnt->GetHostPath(to, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (src_path == dst_path) {
        return ORBIS_OK;
    }
    const auto src_info = Common::FS::GetFileInfo(src_path);
    const auto dst_info = Common::FS::GetFileInfo(dst_path);
    if (src_info && dst_info && src_info->identity == dst_info->identity) {
        // Two names of one file
        return ORBIS_OK;
    }
    const bool src_is_dir = src_info && src_info->is_directory;
    if (dst_info) {
        const bool dst_is_dir = dst_info->is_directory;
        if (src_is_dir && !dst_is_dir) {
            *__Error() = POSIX_ENOTDIR;
            return -1;
        }
        if (!src_is_dir && dst_is_dir) {
            *__Error() = POSIX_EISDIR;
            return -1;
        }
        if (dst_is_dir) {
            bool empty = true;
            Common::FS::ForEachEntry(dst_path, [&](std::string_view, bool) { empty = false; });
            if (!empty) {
                *__Error() = POSIX_ENOTEMPTY;
                return -1;
            }
            // An empty directory is replaced; not every host's rename replaces one
            Common::FS::RemoveAll(dst_path);
        }
    }

    // Moved, not copied. A file the game has open is closed for the move (Windows will not
    // move an open file) and opened again at its new name.
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto file = h->GetFile(src_path);
    Common::FS::FileAccessMode access_mode = Common::FS::FileAccessMode::ReadWrite;
    if (file) {
        if (auto* host = file->GetHostFile()) {
            access_mode = host->GetAccessMode();
        }
        file->handle.reset();
    }
    bool moved = Common::FS::Rename(src_path, dst_path);
    if (!moved) {
        // Across file systems: copied, then the source removed
        moved = Common::FS::CopyAll(src_path, dst_path) && Common::FS::RemoveAll(src_path);
    }
    if (file) {
        // Through the mount stack, at whichever name the file now has
        file->handle = mnt->Open(std::string_view(moved ? to : from), access_mode);
        if (moved) {
            file->m_host_name = dst_path;
            file->m_guest_name = to;
        }
    }
    if (!moved) {
        *__Error() = POSIX_EIO;
        return -1;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelRename(const char* from, const char* to) {
    s32 result = posix_rename(from, to);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_preadv(s32 fd, OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    if (offset < 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->preadv(iov, iovcnt, offset);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            s64 result = file->directory->preadv(iov, iovcnt, offset);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        }

        if (file->IsWriteOnly()) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        // A mapped file is read where it lies, at the offset: no seek away and back
        if (const auto* host = file->GetHostFile()) {
            if (const auto bytes = host->Mapped(); !bytes.empty()) {
                const auto* memory = Core::Memory::Instance();
                u64 at = static_cast<u64>(offset);
                s64 total_read = 0;
                for (s32 i = 0; i < iovcnt && at < bytes.size(); i++) {
                    const u64 n = std::min<u64>(iov[i].iov_len, bytes.size() - at);
                    memory->InvalidateMemory(reinterpret_cast<VAddr>(iov[i].iov_base), n);
                    std::memcpy(iov[i].iov_base, bytes.data() + at, n);
                    at += n;
                    total_read += static_cast<s64>(n);
                }
                io_stats_read(static_cast<u64>(total_read));
                return total_read;
            }
        }

        // A positional read, where the file can take one: no seek away and back, so the file
        // position another thread reads at is left alone
        {
            s64 total_read = 0;
            s32 i = 0;
            for (; i < iovcnt; i++) {
                const s64 bytes =
                    ReadFileImpl(file, iov[i].iov_base, iov[i].iov_len, offset + total_read);
                if (bytes < 0) {
                    break;
                }
                total_read += bytes;
                if (static_cast<u64>(bytes) < iov[i].iov_len) {
                    return total_read; // end of file
                }
            }
            if (i > 0) {
                return total_read;
            }
            // -1 at the first: a file that has no positional read, read at a seek instead
        }

        const s64 pos = file->Tell();
        SCOPE_EXIT {
            file->Seek(pos);
        };
        if (!file->Seek(offset)) {
            *__Error() = POSIX_EIO;
            return -1;
        }
        s64 total_read = 0;
        for (s32 i = 0; i < iovcnt; i++) {
            total_read += ReadFile(file, iov[i].iov_base, iov[i].iov_len);
        }
        return total_read;
    });
}

s64 PS4_SYSV_ABI sceKernelPreadv(s32 fd, OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    s64 result = posix_preadv(fd, iov, iovcnt, offset);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_pread(s32 fd, void* buf, u64 nbytes, s64 offset) {
    OrbisKernelIovec iovec{buf, nbytes};
    return posix_preadv(fd, &iovec, 1, offset);
}

s64 PS4_SYSV_ABI sceKernelPread(s32 fd, void* buf, u64 nbytes, s64 offset) {
    OrbisKernelIovec iovec{buf, nbytes};
    return sceKernelPreadv(fd, &iovec, 1, offset);
}

s32 PS4_SYSV_ABI posix_fsync(s32 fd) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->m_mutex.Run([&]() -> s32 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s32 result = file->device->fsync();
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        }
        file->Flush();
        return ORBIS_OK;
    });
}

s32 PS4_SYSV_ABI sceKernelFsync(s32 fd) {
    s32 result = posix_fsync(fd);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_fdatasync(s32 fd) {
    return posix_fsync(fd);
}

s32 PS4_SYSV_ABI sceKernelFdatasync(s32 fd) {
    s32 result = posix_fdatasync(fd);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

void PS4_SYSV_ABI posix_sync() {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    h->FlushAll();
}

void PS4_SYSV_ABI sceKernelSync() {
    posix_sync();
}

s32 PS4_SYSV_ABI posix_flock(s32 fd, s32 operation) {
    LOG_TRACE(Kernel_Fs, "fd = %d, operation = 0x%x", fd, operation);

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
        Core::FileSys::FileType::Socket) {
        *__Error() = POSIX_EOPNOTSUPP;
        return -1;
    }

    constexpr s32 valid_mask =
        ORBIS_KERNEL_LOCK_SH | ORBIS_KERNEL_LOCK_EX | ORBIS_KERNEL_LOCK_NB | ORBIS_KERNEL_LOCK_UN;
    if ((operation & ~valid_mask) != 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    const s32 lock_op =
        operation & (ORBIS_KERNEL_LOCK_SH | ORBIS_KERNEL_LOCK_EX | ORBIS_KERNEL_LOCK_UN);
    if (lock_op != ORBIS_KERNEL_LOCK_SH && lock_op != ORBIS_KERNEL_LOCK_EX &&
        lock_op != ORBIS_KERNEL_LOCK_UN) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    const bool non_blocking = (operation & ORBIS_KERNEL_LOCK_NB) != 0;
    const std::string key = GetFileLockKey(file);

    std::shared_ptr<FlockState> state;
    const bool nothing_to_unlock = g_flock_map_mtx.Run([&] {
        auto it = g_flock_states.find(key);
        if (it == g_flock_states.end()) {
            if (lock_op == ORBIS_KERNEL_LOCK_UN) {
                return true;
            }
            state = std::make_shared<FlockState>();
            g_flock_states.emplace(key, state);
        } else {
            state = it->second;
        }
        return false;
    });
    if (nothing_to_unlock) {
        return ORBIS_OK;
    }

    // The state changes in its combiner; a holder that has to wait parks on state->changed and
    // tries again
    bool waiting = false;
    for (;;) {
        bool must_wait = false;
        const int wait_key = retro_eventcount_prepare_wait(state->changed.get());
        const s32 result = state->mtx.Run([&]() -> s32 {
            if (waiting) {
                state->total_waiters--;
                waiting = false;
            }
            if (retro_atomic_load_seq_cst_int(&file->is_opened) == 0) {
                *__Error() = POSIX_EBADF;
                return -1;
            }

            switch (lock_op) {
            case ORBIS_KERNEL_LOCK_EX: {
                // If this descriptor already holds exclusive lock, idempotent success.
                if (state->is_exclusive && state->exclusive_owner == file) {
                    return ORBIS_OK;
                }

                auto can_acquire = [&]() {
                    if (retro_atomic_load_seq_cst_int(&file->is_opened) == 0) {
                        return true;
                    }
                    if (state->is_exclusive) {
                        return false;
                    }
                    if (state->shared_holders.empty()) {
                        return true;
                    }
                    // Allow atomic upgrade if this descriptor is the sole shared lock holder.
                    if (state->shared_holders.size() == 1 && state->shared_holders.contains(file)) {
                        return true;
                    }
                    return false;
                };

                if (!can_acquire()) {
                    if (non_blocking) {
                        *__Error() = POSIX_EWOULDBLOCK;
                        LOG_TRACE(Kernel_Fs, "flock: fd = %d LOCK_EX would block", fd);
                        return -1;
                    }
                    // Counted while it waits, so the state stays in the map
                    state->total_waiters++;
                    waiting = true;
                    must_wait = true;
                    return 0;
                }

                if (retro_atomic_load_seq_cst_int(&file->is_opened) == 0) {
                    *__Error() = POSIX_EBADF;
                    return -1;
                }

                state->shared_holders.erase(file);
                state->is_exclusive = true;
                state->exclusive_owner = file;
                return ORBIS_OK;
            }

            case ORBIS_KERNEL_LOCK_SH: {
                // If this descriptor holds exclusive lock, downgrade to shared.
                if (state->is_exclusive && state->exclusive_owner == file) {
                    state->is_exclusive = false;
                    state->exclusive_owner = nullptr;
                    state->shared_holders[file] = 1;
                    state->changed.Notify();
                    return ORBIS_OK;
                }

                auto can_acquire = [&]() {
                    return retro_atomic_load_seq_cst_int(&file->is_opened) == 0 ||
                           !state->is_exclusive;
                };

                if (!can_acquire()) {
                    if (non_blocking) {
                        *__Error() = POSIX_EWOULDBLOCK;
                        LOG_TRACE(Kernel_Fs, "flock: fd = %d LOCK_SH would block", fd);
                        return -1;
                    }
                    // Counted while it waits, so the state stays in the map
                    state->total_waiters++;
                    waiting = true;
                    must_wait = true;
                    return 0;
                }

                if (retro_atomic_load_seq_cst_int(&file->is_opened) == 0) {
                    *__Error() = POSIX_EBADF;
                    return -1;
                }

                state->shared_holders[file]++;
                return ORBIS_OK;
            }

            case ORBIS_KERNEL_LOCK_UN: {
                bool changed = false;
                if (state->is_exclusive && state->exclusive_owner == file) {
                    state->is_exclusive = false;
                    state->exclusive_owner = nullptr;
                    changed = true;
                }
                if (state->shared_holders.erase(file) > 0) {
                    changed = true;
                }
                if (changed) {
                    state->changed.Notify();
                }
                if (!state->is_exclusive && state->shared_holders.empty() &&
                    state->total_waiters == 0) {
                    g_flock_map_mtx.Run([&] {
                        if (!state->is_exclusive && state->shared_holders.empty() &&
                            state->total_waiters == 0) {
                            g_flock_states.erase(key);
                        }
                    });
                }
                return ORBIS_OK;
            }

            default:
                *__Error() = POSIX_EINVAL;
                return -1;
            }
        });
        if (!must_wait) {
            retro_eventcount_cancel_wait(state->changed.get());
            return result;
        }
        retro_eventcount_commit_wait(state->changed.get(), wait_key);
    }
}

s32 PS4_SYSV_ABI sceKernelFlock(s32 fd, s32 operation) {
    s32 result = posix_flock(fd, operation);
    if (result < 0) {
        if (*__Error() != POSIX_EWOULDBLOCK) {
            LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        }
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

static s64 GetDents(s32 fd, char* buf, u64 nbytes, s64* basep) {
    if (buf == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (nbytes < 512) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    switch (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type))) {
    case Core::FileSys::FileType::Directory: {
        s64 result = file->directory->getdents(buf, nbytes, basep);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    case Core::FileSys::FileType::Device: {
        s64 result = file->device->getdents(buf, nbytes, basep);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    default: {
        // Not directory or device
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    }

    return ORBIS_OK;
}

s64 PS4_SYSV_ABI posix_getdents(s32 fd, char* buf, u64 nbytes) {
    return GetDents(fd, buf, nbytes, nullptr);
}

s64 PS4_SYSV_ABI sceKernelGetdents(s32 fd, char* buf, u64 nbytes) {
    s64 result = posix_getdents(fd, buf, nbytes);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI getdirentries(s32 fd, char* buf, u64 nbytes, s64* basep) {
    return GetDents(fd, buf, nbytes, basep);
}

s64 PS4_SYSV_ABI posix_getdirentries(s32 fd, char* buf, u64 nbytes, s64* basep) {
    return GetDents(fd, buf, nbytes, basep);
}

s64 PS4_SYSV_ABI sceKernelGetdirentries(s32 fd, char* buf, u64 nbytes, s64* basep) {
    s64 result = GetDents(fd, buf, nbytes, basep);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_pwritev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    if (offset < 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->m_mutex.Run([&]() -> s64 {
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Device) {
            s64 result = file->device->pwritev(iov, iovcnt, offset);
            if (result < 0) {
                ErrSceToPosix(result);
                return -1;
            }
            return result;
        } else if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(
                       &file->type)) == Core::FileSys::FileType::Directory) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        if (file->IsReadOnly()) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        const s64 pos = file->Tell();
        SCOPE_EXIT {
            file->Seek(pos);
        };
        if (!file->Seek(offset)) {
            *__Error() = POSIX_EIO;
            return -1;
        }
        return WriteIovecs(file, iov, iovcnt);
    });
}

s64 PS4_SYSV_ABI posix_pwrite(s32 fd, void* buf, u64 nbytes, s64 offset) {
    OrbisKernelIovec iovec{buf, nbytes};
    return posix_pwritev(fd, &iovec, 1, offset);
}

s64 PS4_SYSV_ABI sceKernelPwrite(s32 fd, void* buf, u64 nbytes, s64 offset) {
    s64 result = posix_pwrite(fd, buf, nbytes, offset);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI sceKernelPwritev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    s64 result = posix_pwritev(fd, iov, iovcnt, offset);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_unlink(const char* path) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) > 255) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();

    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (Common::FS::IsDirectory(host_path)) {
        *__Error() = POSIX_EPERM;
        return -1;
    }

    auto* file = h->GetFile(host_path);
    if (file == nullptr) {
        // Not open: removed by its path
        if (!Common::FS::Remove(host_path)) {
            *__Error() = POSIX_EACCES;
            return -1;
        }
    } else if (auto* host = file->GetHostFile()) {
        host->Unlink();
    }

    LOG_INFO(Kernel_Fs, "Unlinked %s", path);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelUnlink(const char* path) {
    s32 result = posix_unlink(path);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = %d", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

namespace {

struct GuestFdSet {
    u64 bits[1024 / 64];
};
constexpr s32 kGuestFdSetSize = 1024;

bool GuestFdIsSet(const GuestFdSet* set, s32 fd) {
    return set != nullptr && (set->bits[fd / 64] >> (fd % 64) & 1) != 0;
}

void GuestFdSetBit(GuestFdSet* set, s32 fd) {
    set->bits[fd / 64] |= 1ull << (fd % 64);
}

} // namespace

s32 PS4_SYSV_ABI posix_select(s32 nfds, GuestFdSet* readfds, GuestFdSet* writefds,
                              GuestFdSet* exceptfds, OrbisKernelTimeval* timeout) {
    LOG_DEBUG(
        Kernel_Fs,
        "nfds = %d, readfds = 0x%llx, writefds = 0x%llx, exceptfds = 0x%llx, timeout = 0x%llx",
        nfds, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(readfds)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(writefds)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(exceptfds)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(timeout)));
    if (nfds < 0 || nfds > kGuestFdSetSize) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    s64 timeout_us = -1; // no limit
    if (timeout != nullptr) {
        if (timeout->tv_sec < 0 || timeout->tv_usec < 0 || timeout->tv_usec >= 1'000'000) {
            *__Error() = POSIX_EINVAL;
            return -1;
        }
        timeout_us = timeout->tv_sec > (INT64_MAX / 1'000'000 - 1)
                         ? INT64_MAX
                         : timeout->tv_sec * 1'000'000 + timeout->tv_usec;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    GuestFdSet read_ready{}, write_ready{};
    s32 ready = 0;
    // The thread's own, with room for every descriptor a set can hold from its first select:
    // a select allocates nothing after that
    static thread_local std::vector<Core::Net::SelectEntry> sockets;
    if (sockets.capacity() == 0) {
        sockets.reserve(kGuestFdSetSize);
    }
    sockets.clear();
    for (s32 i = 0; i < nfds; ++i) {
        const bool want_read = GuestFdIsSet(readfds, i);
        const bool want_write = GuestFdIsSet(writefds, i);
        if (!want_read && !want_write && !GuestFdIsSet(exceptfds, i)) {
            continue;
        }
        auto* file = h->GetFile(i);
        if (!file ||
            ((static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
                  Core::FileSys::FileType::Regular &&
              !file->IsBackendOpen()) ||
             (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
                  Core::FileSys::FileType::Socket &&
              retro_atomic_load_seq_cst_int(&file->is_opened) == 0))) {
            LOG_ERROR(Kernel_Fs, "fd %d is null or not opened", i);
            *__Error() = POSIX_EBADF;
            return -1;
        }
        if (static_cast<Core::FileSys::FileType>(retro_atomic_load_seq_cst_int(&file->type)) ==
            Core::FileSys::FileType::Socket) {
            const u32 interest = (want_read ? Core::Net::Host::EvIn : 0u) |
                                 (want_write ? Core::Net::Host::EvOut : 0u);
            if (interest != 0) {
                sockets.push_back({i, interest, 0});
            }
            continue;
        }
        if (want_read && i != 0) {
            GuestFdSetBit(&read_ready, i);
            ++ready;
        }
        if (want_write) {
            GuestFdSetBit(&write_ready, i);
            ++ready;
        }
    }

    if (ready > 0) {
        timeout_us = 0;
    }
    if (!sockets.empty()) {
        const s64 n = Libraries::Net::KernelSelect(sockets, timeout_us);
        if (n < 0) {
            return -1; // errno set
        }
        ready += static_cast<s32>(n);
    } else if (ready == 0 && timeout_us != 0) {
        // Nothing that can become ready: select() is a sleep on the game's time (forever
        // without a timeout).
        GameSleepUntil(timeout_us < 0 ? 0 : GameDeadlineIn(static_cast<u64>(timeout_us) * 1000));
    }

    for (const auto& e : sockets) {
        if (e.ready & Core::Net::Host::EvIn) {
            GuestFdSetBit(&read_ready, e.id);
        }
        if (e.ready & Core::Net::Host::EvOut) {
            GuestFdSetBit(&write_ready, e.id);
        }
    }
    if (readfds) {
        *readfds = read_ready;
    }
    if (writefds) {
        *writefds = write_ready;
    }
    if (exceptfds) {
        *exceptfds = {};
    }
    return ready;
}

void RegisterFileSystem(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("6c3rCVE-fTU", "libkernel", 1, "libkernel", open);
    LIB_FUNCTION("wuCroIGjt2g", "libScePosix", 1, "libkernel", posix_open);
    LIB_FUNCTION("8nY19bKoiZk", "libScePosix", 1, "libkernel", posix_fcntl);
    LIB_FUNCTION("8nY19bKoiZk", "libkernel", 1, "libkernel", posix_fcntl);
    LIB_FUNCTION("wuCroIGjt2g", "libkernel", 1, "libkernel", posix_open);
    LIB_FUNCTION("1G3lF1Gg1k8", "libkernel", 1, "libkernel", sceKernelOpen);
    LIB_FUNCTION("NNtFaKJbPt0", "libkernel", 1, "libkernel", close);
    LIB_FUNCTION("bY-PO6JhzhQ", "libScePosix", 1, "libkernel", posix_close);
    LIB_FUNCTION("bY-PO6JhzhQ", "libkernel", 1, "libkernel", posix_close);
    LIB_FUNCTION("UK2Tl2DWUns", "libkernel", 1, "libkernel", sceKernelClose);
    LIB_FUNCTION("FxVZqBAA7ks", "libkernel", 1, "libkernel", write);
    LIB_FUNCTION("FN4gaPmuFV8", "libScePosix", 1, "libkernel", posix_write);
    LIB_FUNCTION("FN4gaPmuFV8", "libkernel", 1, "libkernel", posix_write);
    LIB_FUNCTION("4wSze92BhLI", "libkernel", 1, "libkernel", sceKernelWrite);
    LIB_FUNCTION("+WRlkKjZvag", "libkernel", 1, "libkernel", readv);
    LIB_FUNCTION("I7ImcLds-uU", "libkernel", 1, "libkernel", readv);
    LIB_FUNCTION("QqxBetgJH+g", "libkernel", 1, "libkernel", sceKernelReadv);
    LIB_FUNCTION("YSHRBRLn2pI", "libkernel", 1, "libkernel", writev);
    LIB_FUNCTION("Z2aKdxzS4KE", "libkernel", 1, "libkernel", writev);
    LIB_FUNCTION("kAt6VDbHmro", "libkernel", 1, "libkernel", sceKernelWritev);
    LIB_FUNCTION("Oy6IpwgtYOk", "libScePosix", 1, "libkernel", posix_lseek);
    LIB_FUNCTION("Oy6IpwgtYOk", "libkernel", 1, "libkernel", posix_lseek);
    LIB_FUNCTION("oib76F-12fk", "libkernel", 1, "libkernel", sceKernelLseek);
    LIB_FUNCTION("DRuBt2pvICk", "libkernel", 1, "libkernel", read);
    LIB_FUNCTION("AqBioC2vF3I", "libScePosix", 1, "libkernel", posix_read);
    LIB_FUNCTION("AqBioC2vF3I", "libkernel", 1, "libkernel", posix_read);
    LIB_FUNCTION("Cg4srZ6TKbU", "libkernel", 1, "libkernel", sceKernelRead);
    LIB_FUNCTION("JGMio+21L4c", "libScePosix", 1, "libkernel", posix_mkdir);
    LIB_FUNCTION("JGMio+21L4c", "libkernel", 1, "libkernel", posix_mkdir);
    LIB_FUNCTION("1-LFLmRFxxM", "libkernel", 1, "libkernel", sceKernelMkdir);
    LIB_FUNCTION("c7ZnT7V1B98", "libScePosix", 1, "libkernel", posix_rmdir);
    LIB_FUNCTION("c7ZnT7V1B98", "libkernel", 1, "libkernel", posix_rmdir);
    LIB_FUNCTION("naInUjYt3so", "libkernel", 1, "libkernel", sceKernelRmdir);
    LIB_FUNCTION("8vE6Z6VEYyk", "libkernel_psmkit", 1, "libkernel", posix_access);
    LIB_FUNCTION("6mMQ1MSPW-Q", "libkernel", 1, "libkernel", posix_chdir);
    LIB_FUNCTION("6mMQ1MSPW-Q", "libkernel_psmkit", 1, "libkernel", posix_chdir);
    LIB_FUNCTION("DRGXpDDh8Ng", "libkernel", 1, "libkernel", posix_lstat);
    LIB_FUNCTION("DRGXpDDh8Ng", "libkernel_psmkit", 1, "libkernel", posix_lstat);
    LIB_FUNCTION("E6ao34wPw+U", "libScePosix", 1, "libkernel", posix_stat);
    LIB_FUNCTION("E6ao34wPw+U", "libkernel", 1, "libkernel", posix_stat);
    LIB_FUNCTION("eV9wAD2riIA", "libkernel", 1, "libkernel", sceKernelStat);
    LIB_FUNCTION("uWyW3v98sU4", "libkernel", 1, "libkernel", sceKernelCheckReachability);
    LIB_FUNCTION("mqQMh1zPPT8", "libScePosix", 1, "libkernel", posix_fstat);
    LIB_FUNCTION("mqQMh1zPPT8", "libkernel", 1, "libkernel", posix_fstat);
    LIB_FUNCTION("A0O5kF5x4LQ", "libkernel", 1, "libkernel", posix_fstat);
    LIB_FUNCTION("kBwCPsYX-m4", "libkernel", 1, "libkernel", sceKernelFstat);
    LIB_FUNCTION("ih4CD9-gghM", "libkernel", 1, "libkernel", posix_ftruncate);
    LIB_FUNCTION("ih4CD9-gghM", "libScePosix", 1, "libkernel", posix_ftruncate);
    LIB_FUNCTION("VW3TVZiM4-E", "libkernel", 1, "libkernel", sceKernelFtruncate);
    LIB_FUNCTION("ayrtszI7GBg", "libkernel", 1, "libkernel", posix_truncate);
    LIB_FUNCTION("ayrtszI7GBg", "libScePosix", 1, "libkernel", posix_truncate);
    LIB_FUNCTION("WlyEA-sLDf0", "libkernel", 1, "libkernel", sceKernelTruncate);
    LIB_FUNCTION("z0dtnPxYgtg", "libkernel", 1, "libkernel", posix_chmod);
    LIB_FUNCTION("z0dtnPxYgtg", "libScePosix", 1, "libkernel", posix_chmod);
    LIB_FUNCTION("fgIsQ10xYVA", "libkernel", 1, "libkernel", sceKernelChmod);
    LIB_FUNCTION("n01yNbQO5W4", "libkernel", 1, "libkernel", posix_fchmod);
    LIB_FUNCTION("n01yNbQO5W4", "libScePosix", 1, "libkernel", posix_fchmod);
    LIB_FUNCTION("UtszJWHrDcA", "libkernel", 1, "libkernel", sceKernelFchmod);
    LIB_FUNCTION("GDuV00CHrUg", "libkernel", 1, "libkernel", posix_utimes);
    LIB_FUNCTION("GDuV00CHrUg", "libScePosix", 1, "libkernel", posix_utimes);
    LIB_FUNCTION("0Cq8ipKr9n0", "libkernel", 1, "libkernel", sceKernelUtimes);
    LIB_FUNCTION("+0EDo7YzcoU", "libkernel", 1, "libkernel", posix_futimes);
    LIB_FUNCTION("+0EDo7YzcoU", "libScePosix", 1, "libkernel", posix_futimes);
    LIB_FUNCTION("NLq2b1jOaN0", "libkernel", 1, "libkernel", sceKernelFutimes);
    LIB_FUNCTION("NN01qLRhiqU", "libScePosix", 1, "libkernel", posix_rename);
    LIB_FUNCTION("NN01qLRhiqU", "libkernel", 1, "libkernel", posix_rename);
    LIB_FUNCTION("52NcYU9+lEo", "libkernel", 1, "libkernel", sceKernelRename);
    LIB_FUNCTION("ZaRzaapAZwM", "libkernel", 1, "libkernel", posix_preadv);
    LIB_FUNCTION("yTj62I7kw4s", "libkernel", 1, "libkernel", sceKernelPreadv);
    LIB_FUNCTION("ezv-RSBNKqI", "libScePosix", 1, "libkernel", posix_pread);
    LIB_FUNCTION("ezv-RSBNKqI", "libkernel", 1, "libkernel", posix_pread);
    LIB_FUNCTION("+r3rMFwItV4", "libkernel", 1, "libkernel", sceKernelPread);
    LIB_FUNCTION("juWbTNM+8hw", "libScePosix", 1, "libkernel", posix_fsync);
    LIB_FUNCTION("juWbTNM+8hw", "libkernel", 1, "libkernel", posix_fsync);
    LIB_FUNCTION("fTx66l5iWIA", "libkernel", 1, "libkernel", sceKernelFsync);
    LIB_FUNCTION("KIbJFQ0I1Cg", "libkernel", 1, "libkernel", posix_fdatasync);
    LIB_FUNCTION("KIbJFQ0I1Cg", "libScePosix", 1, "libkernel", posix_fdatasync);
    LIB_FUNCTION("30Rh4ixbKy4", "libkernel", 1, "libkernel", sceKernelFdatasync);
    LIB_FUNCTION("Y2OqwJQ3lr8", "libkernel", 1, "libkernel", posix_sync);
    LIB_FUNCTION("Y2OqwJQ3lr8", "libScePosix", 1, "libkernel", posix_sync);
    LIB_FUNCTION("uvT2iYBBnkY", "libkernel", 1, "libkernel", sceKernelSync);
    LIB_FUNCTION("j2AIqSqJP0w", "libkernel", 1, "libkernel", sceKernelGetdents);
    LIB_FUNCTION("sfKygSjIbI8", "libkernel", 1, "libkernel", getdirentries);
    LIB_FUNCTION("f09KvIPy-QY", "libkernel", 1, "libkernel", getdirentries);
    LIB_FUNCTION("2G6i6hMIUUY", "libkernel", 1, "libkernel", posix_getdents);
    LIB_FUNCTION("taRWhTJFTgE", "libkernel", 1, "libkernel", sceKernelGetdirentries);
    LIB_FUNCTION("C2kJ-byS5rM", "libkernel", 1, "libkernel", posix_pwrite);
    LIB_FUNCTION("C2kJ-byS5rM", "libScePosix", 1, "libkernel", posix_pwrite);
    LIB_FUNCTION("FCcmRZhWtOk", "libScePosix", 1, "libkernel", posix_pwritev);
    LIB_FUNCTION("FCcmRZhWtOk", "libkernel", 1, "libkernel", posix_pwritev);
    LIB_FUNCTION("nKWi-N2HBV4", "libkernel", 1, "libkernel", sceKernelPwrite);
    LIB_FUNCTION("mBd4AfLP+u8", "libkernel", 1, "libkernel", sceKernelPwritev);
    LIB_FUNCTION("VAzswvTOCzI", "libkernel", 1, "libkernel", posix_unlink);
    LIB_FUNCTION("VAzswvTOCzI", "libScePosix", 1, "libkernel", posix_unlink);
    LIB_FUNCTION("9eMlfusH4sU", "libkernel", 1, "libkernel", posix_flock);
    LIB_FUNCTION("9eMlfusH4sU", "libScePosix", 1, "libkernel", posix_flock);
    LIB_FUNCTION("YDg-SQj66AQ", "libkernel", 1, "libkernel", sceKernelFlock);
    LIB_FUNCTION("AUXVxWeJU-A", "libkernel", 1, "libkernel", sceKernelUnlink);
    LIB_FUNCTION("T8fER+tIGgk", "libScePosix", 1, "libkernel", posix_select);
    LIB_FUNCTION("T8fER+tIGgk", "libkernel", 1, "libkernel", posix_select);
}

} // namespace Libraries::Kernel

extern "C" s32 kernel_posix_open(const char* path, s32 flags, u16 mode) {
    return Libraries::Kernel::posix_open(path, flags, mode);
}

extern "C" s32 kernel_posix_close(s32 fd) {
    return Libraries::Kernel::posix_close(fd);
}

extern "C" s64 kernel_posix_lseek(s32 fd, s64 offset, s32 whence) {
    return Libraries::Kernel::posix_lseek(fd, offset, whence);
}

extern "C" s64 kernel_write(s32 fd, const void* buf, u64 nbytes) {
    return Libraries::Kernel::sceKernelWrite(fd, buf, nbytes);
}

extern "C" s64 kernel_read(s32 fd, void* buf, u64 nbytes) {
    return Libraries::Kernel::sceKernelRead(fd, buf, nbytes);
}
