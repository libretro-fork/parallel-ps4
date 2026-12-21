// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <limits>
#include <vector>

#include <file/file_path.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <vfs/vfs.h>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/error.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"

#ifdef _WIN32
#include "common/ntapi.h"

#include <io.h>
#include <share.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

// The stream's own structure, for the descriptor or handle under it (Descriptor, below): after
// the platform's headers, whose types it names
#include <vfs/vfs_implementation_file.h>

#ifdef _MSC_VER
#define fileno _fileno
#endif

namespace Common::FS {

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32

std::optional<FileInfo> GetFileInfoFromHandle(HANDLE handle) {
    BY_HANDLE_FILE_INFORMATION stat{};
    FILE_BASIC_INFO basic{};
    if (!GetFileInformationByHandle(handle, &stat) ||
        !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic))) {
        return std::nullopt;
    }
    FileInfo info{};
    FILE_ID_INFO id{};
    if (GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id))) {
        info.identity.device = id.VolumeSerialNumber;
        std::memcpy(&info.identity.file_lo, id.FileId.Identifier, sizeof(u64));
        std::memcpy(&info.identity.file_hi, id.FileId.Identifier + sizeof(u64), sizeof(u64));
    } else {
        info.identity.device = stat.dwVolumeSerialNumber;
        info.identity.file_lo = (u64{stat.nFileIndexHigh} << 32) | stat.nFileIndexLow;
    }
    info.size = (u64{stat.nFileSizeHigh} << 32) | stat.nFileSizeLow;
    info.is_directory = (stat.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const auto set_time = [](const LARGE_INTEGER& time, s64& seconds, s64& nanoseconds) {
        const u64 ticks = static_cast<u64>(time.QuadPart);
        seconds = static_cast<s64>(ticks / 10'000'000) - 11'644'473'600;
        nanoseconds = static_cast<s64>(ticks % 10'000'000) * 100;
    };
    set_time(basic.LastWriteTime, info.mtime_sec, info.mtime_nsec);
    set_time(basic.LastAccessTime, info.atime_sec, info.atime_nsec);
    set_time(basic.ChangeTime, info.ctime_sec, info.ctime_nsec);
    return info;
}

#else

FileInfo GetFileInfoFromStat(const struct stat& stat) {
    FileInfo info{};
    info.identity.device = static_cast<u64>(stat.st_dev);
    info.identity.file_lo = static_cast<u64>(stat.st_ino);
    info.size = static_cast<u64>(stat.st_size);
    info.is_directory = S_ISDIR(stat.st_mode);
#ifdef __APPLE__
    info.mtime_sec = stat.st_mtimespec.tv_sec;
    info.mtime_nsec = stat.st_mtimespec.tv_nsec;
    info.atime_sec = stat.st_atimespec.tv_sec;
    info.atime_nsec = stat.st_atimespec.tv_nsec;
    info.ctime_sec = stat.st_ctimespec.tv_sec;
    info.ctime_nsec = stat.st_ctimespec.tv_nsec;
#else
    info.mtime_sec = stat.st_mtim.tv_sec;
    info.mtime_nsec = stat.st_mtim.tv_nsec;
    info.atime_sec = stat.st_atim.tv_sec;
    info.atime_nsec = stat.st_atim.tv_nsec;
    info.ctime_sec = stat.st_ctim.tv_sec;
    info.ctime_nsec = stat.st_ctim.tv_nsec;
#endif
    return info;
}

#endif

[[nodiscard]] constexpr int ToSeekOrigin(SeekOrigin origin) {
    switch (origin) {
    case SeekOrigin::SetOrigin:
        return RETRO_VFS_SEEK_POSITION_START;
    case SeekOrigin::CurrentPosition:
        return RETRO_VFS_SEEK_POSITION_CURRENT;
    case SeekOrigin::End:
        return RETRO_VFS_SEEK_POSITION_END;
    default:
        UNREACHABLE_MSG("Impossible SeekOrigin %u", static_cast<u32>(origin));
    }
}

[[nodiscard]] constexpr unsigned ToHints(FileHint hint) {
    switch (hint) {
    case FileHint::Mapped:
        return RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
    case FileHint::Sequential:
        return RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK;
    default:
        return RETRO_VFS_FILE_ACCESS_HINT_NONE;
    }
}

/// The OS descriptor under a stream of the VFS's own (the core installs no frontend VFS in the
/// emulator's process), or -1.
int Descriptor(RFILE* file) {
    const libretro_vfs_implementation_file* handle = filestream_get_vfs_handle(file);
    if (!handle) {
        return -1;
    }
    if (handle->fd >= 0) {
        return handle->fd;
    }
    return handle->fp ? fileno(handle->fp) : -1;
}

#ifdef _WIN32
/// The Windows handle under a stream, or INVALID_HANDLE_VALUE. The VFS opens a stream to write
/// on a handle of its own, with no C runtime descriptor under it: _get_osfhandle(-1) is an
/// invalid parameter, and the C runtime ends the process for one.
HANDLE NativeHandle(RFILE* file) {
    const libretro_vfs_implementation_file* handle = filestream_get_vfs_handle(file);
    if (!handle) {
        return INVALID_HANDLE_VALUE;
    }
    if (handle->fh && handle->fh != INVALID_HANDLE_VALUE) {
        return handle->fh;
    }
    const int fd = Descriptor(file);
    return fd >= 0 ? reinterpret_cast<HANDLE>(_get_osfhandle(fd)) : INVALID_HANDLE_VALUE;
}
#endif

} // Anonymous namespace

IOFile::IOFile() = default;

IOFile::IOFile(const char* path, FileAccessMode mode, FileHint hint) {
    Open(path, mode, hint);
}

IOFile::IOFile(const fs::path& path, FileAccessMode mode, FileHint hint) {
    Open(path, mode, hint);
}

IOFile::~IOFile() {
    Close();
    free(file_path);
}

// The two trade what they hold: what this one had is closed with the other
IOFile::IOFile(IOFile&& other) noexcept
    : file{other.file}, file_path{other.file_path}, file_access_mode{other.file_access_mode},
      file_mapping{other.file_mapping} {
    other.file = nullptr;
    other.file_path = nullptr;
    other.file_mapping = 0;
}

IOFile& IOFile::operator=(IOFile&& other) noexcept {
    RFILE* const own_file = file;
    char* const own_path = file_path;
    const FileAccessMode own_mode = file_access_mode;
    const uintptr_t own_mapping = file_mapping;
    file = other.file;
    file_path = other.file_path;
    file_access_mode = other.file_access_mode;
    file_mapping = other.file_mapping;
    other.file = own_file;
    other.file_path = own_path;
    other.file_access_mode = own_mode;
    other.file_mapping = own_mapping;
    return *this;
}

fs::path IOFile::GetPath() const {
    return PathFromUTF8String(GetPathUTF8());
}

int IOFile::Open(const fs::path& path, FileAccessMode mode, FileHint hint) {
    return Open(PathToUTF8String(path).c_str(), mode, hint);
}

int IOFile::Open(const char* path, FileAccessMode mode, FileHint hint) {
    Close();

    free(file_path);
    file_path = strdup(path);
    file_access_mode = mode;

    const char* const utf8 = file_path;
    const unsigned hints = ToHints(hint);
    errno = 0;
    switch (mode) {
    case FileAccessMode::Read:
        file = filestream_open(utf8, RETRO_VFS_FILE_ACCESS_READ, hints);
        break;
    case FileAccessMode::Write:
    case FileAccessMode::ReadWrite:
        file = filestream_open(
            utf8, RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, hints);
        break;
    case FileAccessMode::Append:
    case FileAccessMode::ReadAppend:
        // The VFS has no append mode: the file is opened keeping its contents, created first
        // when missing, and every write goes to its end (WriteBytes).
        file = filestream_open(
            utf8, RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, hints);
        if (!file && !filestream_exists(utf8)) {
            file = filestream_open(utf8, RETRO_VFS_FILE_ACCESS_READ_WRITE, hints);
        }
        break;
    case FileAccessMode::Create:
        file = filestream_open(utf8, RETRO_VFS_FILE_ACCESS_WRITE, hints);
        break;
    default:
        UNREACHABLE_MSG("Impossible FileAccessMode %u", static_cast<u32>(mode));
    }

    if (!IsOpen()) {
        const int result = errno ? errno : ENOENT;
        LOG_ERROR(Common_Filesystem, "Failed to open the file at path=%s, error_message=%s", utf8,
                  strerror(result));
        return result;
    }
    return 0;
}

void IOFile::Close() {
    if (!IsOpen()) {
        return;
    }

#ifdef _WIN64
    if (file_mapping && file_access_mode == FileAccessMode::ReadWrite) {
        CloseHandle(reinterpret_cast<HANDLE>(file_mapping));
    }
#endif
    file_mapping = 0;

    if (filestream_close(file) != 0) {
        LOG_ERROR(Common_Filesystem, "Failed to close the file at path=%s", GetPathUTF8());
    }
    file = nullptr;
}

void IOFile::Unlink() {
    if (!IsOpen()) {
        return;
    }

    // Mark the file for deletion
#ifdef _WIN64
    FILE_DISPOSITION_INFORMATION disposition;
    IO_STATUS_BLOCK iosb;

    const HANDLE hfile = NativeHandle(file);

    disposition.DeleteFile = TRUE;
    if (hfile == INVALID_HANDLE_VALUE ||
        static_cast<s32>(NtSetInformationFile(hfile, &iosb, &disposition, sizeof(disposition),
                                              FileDispositionInformation)) < 0) {
        LOG_ERROR(Common_Filesystem, "Failed to unlink the file at path=%s", GetPathUTF8());
    }
#else
    if (filestream_delete(GetPathUTF8()) != 0) {
        LOG_ERROR(Common_Filesystem, "Failed to unlink the file at path=%s", GetPathUTF8());
    }
#endif
}

uintptr_t IOFile::GetFileMapping() {
    if (file_mapping) {
        return file_mapping;
    }
#ifdef _WIN64
    const HANDLE hfile = NativeHandle(file);
    ASSERT_MSG(hfile != INVALID_HANDLE_VALUE, "No handle under %s", GetPathUTF8());
    HANDLE mapping = nullptr;

    if (file_access_mode == FileAccessMode::ReadWrite) {
        mapping = CreateFileMapping2(hfile, NULL, FILE_MAP_WRITE, PAGE_READWRITE, SEC_COMMIT, 0,
                                     NULL, NULL, 0);
    } else {
        mapping = hfile;
    }

    file_mapping = reinterpret_cast<uintptr_t>(mapping);
    ASSERT_MSG(file_mapping, "%s", Common::GetLastErrorMsg());
    return file_mapping;
#else
    const int fd = Descriptor(file);
    ASSERT_MSG(fd >= 0, "No descriptor under %s", GetPathUTF8());
    file_mapping = static_cast<uintptr_t>(fd);
    return file_mapping;
#endif
}

size_t IOFile::ReadBytes(void* data, size_t size) const {
    if (!IsOpen() || size == 0) {
        return 0;
    }
    const s64 read = filestream_read(file, data, static_cast<s64>(size));
    if (read < 0) {
        LOG_ERROR(Common_Filesystem, "Failed to read the file at path=%s", GetPathUTF8());
        return 0;
    }
    return static_cast<size_t>(read);
}

size_t IOFile::WriteBytes(const void* data, size_t size) const {
    if (!IsOpen() || size == 0) {
        return 0;
    }
    if (True(file_access_mode & FileAccessMode::Append)) {
        filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END);
    }
    const s64 written = filestream_write(file, data, static_cast<s64>(size));
    if (written < 0) {
        LOG_ERROR(Common_Filesystem, "Failed to write to the file at path=%s", GetPathUTF8());
        return 0;
    }
    return static_cast<size_t>(written);
}

std::span<const u8> IOFile::Mapped() const {
    if (!IsOpen()) {
        return {};
    }
    s64 length = 0;
    const u8* base = filestream_get_mapped_ptr(file, &length);
    if (!base) {
        return {};
    }
    return {base, static_cast<size_t>(length)};
}

s64 IOFile::View(u64 len, const u8** ptr) const {
    if (!IsOpen()) {
        return -1;
    }
    return filestream_view(file, static_cast<s64>(len), ptr);
}

void IOFile::Prefetch(u64 offset, u64 len) const {
    if (IsOpen()) {
        filestream_prefetch(file, offset, len);
    }
}

s64 IOFile::Writev(const retro_vfs_span* spans, size_t count) const {
    if (!IsOpen()) {
        return -1;
    }
    if (True(file_access_mode & FileAccessMode::Append)) {
        filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END);
    }
    return filestream_writev(file, spans, count);
}

s64 IOFile::ReadAt(void* data, u64 size, u64 offset) const {
    if (!IsOpen()) {
        return -1;
    }
    // A positional read sees the file as it is on disk: what this stream has written and still
    // holds goes there first (nothing to do for a stream that only reads)
    if (file_access_mode != FileAccessMode::Read) {
        filestream_flush(file);
    }
    return filestream_read_at(file, data, static_cast<s64>(size), static_cast<s64>(offset));
}

bool IOFile::Flush() const {
    if (!IsOpen()) {
        return false;
    }
    const bool flushed = filestream_flush(file) == 0;
    if (!flushed) {
        LOG_ERROR(Common_Filesystem, "Failed to flush the file at path=%s", GetPathUTF8());
    }
    return flushed;
}

bool IOFile::Commit() const {
    if (!IsOpen()) {
        return false;
    }
    bool committed = filestream_flush(file) == 0;
    if (committed) {
#ifdef _WIN32
        const HANDLE hfile = NativeHandle(file);
        committed = hfile != INVALID_HANDLE_VALUE && FlushFileBuffers(hfile) != 0;
#else
        const int fd = Descriptor(file);
        committed = fd >= 0 && fsync(fd) == 0;
#endif
    }
    if (!committed) {
        LOG_ERROR(Common_Filesystem, "Failed to commit the file at path=%s", GetPathUTF8());
    }
    return committed;
}

bool IOFile::SetSize(u64 size) const {
    if (!IsOpen()) {
        return false;
    }
    const bool resized = filestream_truncate(file, static_cast<s64>(size)) == 0;
    if (!resized) {
        LOG_ERROR(Common_Filesystem, "Failed to resize the file at path=%s, size=%" PRIu64,
                  GetPathUTF8(), size);
    }
    return resized;
}

std::optional<FileInfo> GetFileInfo(const std::filesystem::path& path) {
#ifdef _WIN32
    const HANDLE handle =
        CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    const auto info = GetFileInfoFromHandle(handle);
    CloseHandle(handle);
    return info;
#else
    struct stat stat{};
    if (::stat(path.c_str(), &stat) != 0) {
        return std::nullopt;
    }
    return GetFileInfoFromStat(stat);
#endif
}

std::optional<FileInfo> IOFile::GetInfo() const {
    if (!IsOpen()) {
        return std::nullopt;
    }
#ifdef _WIN32
    const HANDLE handle = NativeHandle(file);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    return GetFileInfoFromHandle(handle);
#else
    struct stat stat{};
    const int fd = Descriptor(file);
    if (fd < 0 || ::fstat(fd, &stat) != 0) {
        return std::nullopt;
    }
    return GetFileInfoFromStat(stat);
#endif
}

u64 IOFile::GetSize() const {
    if (!IsOpen()) {
        return 0;
    }
    const s64 size = filestream_get_size(file);
    return size < 0 ? 0 : static_cast<u64>(size);
}

bool IOFile::Seek(s64 offset, SeekOrigin origin) const {
    if (!IsOpen()) {
        return false;
    }
    const bool sought = filestream_seek(file, offset, ToSeekOrigin(origin)) >= 0;
    if (!sought) {
        LOG_ERROR(Common_Filesystem,
                  "Failed to seek the file at path=%s, offset=%" PRId64 ", origin=%u",
                  GetPathUTF8(), offset, static_cast<u32>(origin));
    }
    return sought;
}

s64 IOFile::Tell() const {
    if (!IsOpen()) {
        return 0;
    }
    return filestream_tell(file);
}

FileView::FileView(FileView&& other) noexcept
    : file{std::move(other.file)}, owned{std::move(other.owned)}, bytes{other.bytes} {
    // A moved vector keeps its buffer, so a span into it stays good
    other.bytes = {};
}

FileView& FileView::operator=(FileView&& other) noexcept {
    file = std::move(other.file);
    owned = std::move(other.owned);
    bytes = other.bytes;
    other.bytes = {};
    return *this;
}

std::optional<FileView> FileView::Map(const fs::path& path) {
    // A missing file is an answer, not an error to log
    const std::string utf8 = PathToUTF8String(path);
    if (!path_is_valid(utf8.c_str())) {
        return std::nullopt;
    }
    FileView view;
    if (view.file.Open(utf8.c_str(), FileAccessMode::Read, FileHint::Mapped) != 0) {
        return std::nullopt;
    }
    // An empty file has nothing to map
    if (view.file.GetSize() != 0) {
        view.bytes = view.file.Mapped();
        if (view.bytes.empty()) {
            LOG_ERROR(Common_Filesystem, "Failed to map the file at path=%s",
                      (PathToUTF8String(path)).c_str());
            return std::nullopt;
        }
    }
    return view;
}

bool Exists(const fs::path& path) {
    return path_is_valid(PathToUTF8String(path).c_str());
}

bool IsDirectory(const fs::path& path) {
    return path_is_directory(PathToUTF8String(path).c_str());
}

bool IsFile(const fs::path& path) {
    const int stat = path_stat(PathToUTF8String(path).c_str());
    return (stat & RETRO_VFS_STAT_IS_VALID) && !(stat & RETRO_VFS_STAT_IS_DIRECTORY);
}

int PathKind(const fs::path& path) {
    const int stat = path_stat(PathToUTF8String(path).c_str());
    if (!(stat & RETRO_VFS_STAT_IS_VALID)) {
        return 0;
    }
    return (stat & RETRO_VFS_STAT_IS_DIRECTORY) ? 2 : 1;
}

bool CreateDirectories(const fs::path& path) {
    return path_mkdir(PathToUTF8String(path).c_str());
}

s64 FileSize(const fs::path& path) {
    return path_get_size(PathToUTF8String(path).c_str());
}

bool IsEmptyDirectory(const fs::path& dir) {
    return path_is_empty_directory(PathToUTF8String(dir).c_str());
}

s64 FreeSpace(const fs::path& path) {
    return path_get_free_space(PathToUTF8String(path).c_str());
}

bool Remove(const fs::path& path) {
    return filestream_delete(PathToUTF8String(path).c_str()) == 0;
}

bool RemoveAll(const fs::path& path) {
    return path_remove_tree(PathToUTF8String(path).c_str());
}

bool CopyAll(const fs::path& from, const fs::path& to) {
    return path_copy_tree(PathToUTF8String(from).c_str(), PathToUTF8String(to).c_str());
}

bool Rename(const fs::path& from, const fs::path& to) {
    return filestream_rename(PathToUTF8String(from).c_str(), PathToUTF8String(to).c_str()) == 0;
}

bool ForEachEntry(const fs::path& dir,
                  const std::function<void(std::string_view name, bool is_dir)>& func) {
    RDIR* rdir = retro_opendir_include_hidden(PathToUTF8String(dir).c_str(), true);
    if (!rdir) {
        return false;
    }
    while (retro_readdir(rdir)) {
        const std::string_view name = retro_dirent_get_name(rdir);
        if (name == "." || name == "..") {
            continue;
        }
        func(name, retro_dirent_is_dir(rdir, nullptr));
    }
    retro_closedir(rdir);
    return true;
}

u64 GetDirectorySize(const fs::path& path) {
    u64 total = 0;
    ForEachEntry(path, [&](std::string_view name, bool is_dir) {
        const fs::path entry = path / PathFromUTF8String(name);
        if (is_dir) {
            total += GetDirectorySize(entry);
        } else if (const s64 size = path_get_size(PathToUTF8String(entry).c_str()); size > 0) {
            total += static_cast<u64>(size);
        }
    });
    return total;
}

} // namespace Common::FS
