//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "base/files/file_path_watcher.h"

#include "base/logging.h"
#include "base/task_runner.h"
#include "base/strings/unicode.h"
#include "base/win/object_watcher.h"
#include "base/win/scoped_object.h"

#include <optional>

namespace base {

namespace {

class FilePathWatcherImpl final
    : public FilePathWatcher::PlatformDelegate,
      public win::ObjectWatcher::Delegate
{
public:
    FilePathWatcherImpl(std::shared_ptr<TaskRunner> task_runner);
    ~FilePathWatcherImpl() final;

    // FilePathWatcher::PlatformDelegate implementation.
    bool watch(const std::filesystem::path& path,
               bool recursive,
               const FilePathWatcher::Callback& callback) final;
    void cancel() final;

    // win::ObjectWatcher::Delegate implementation.
    void onObjectSignaled(HANDLE object) final;

private:
    struct Revision
    {
        LONGLONG write;
        LONGLONG change;
        DWORD index_high, index_low;
        DWORD size_high, size_low;

        bool operator==(const Revision&) const = default;
    };

    std::optional<Revision> revision() const;
    std::optional<Revision> last_revision_;
    bool is_directory_ = false;

    // Setup a watch handle for directory |dir|. Set |recursive| to true to watch the directory sub
    // trees. Returns true if no fatal error occurs. |handle| will receive the handle value if
    // |dir| is watchable, otherwise INVALID_HANDLE_VALUE.
    static bool setupWatchHandle(const std::filesystem::path& dir,
                                 bool recursive,
                                 HANDLE* handle);

    // (Re-)Initialize the watch handle.
    bool updateWatch();

    // Destroy the watch handle.
    void destroyWatch();

    // Callback to notify upon changes.
    FilePathWatcher::Callback callback_;

    // Path we're supposed to watch (passed to callback).
    std::filesystem::path target_;

    // Set to true in the destructor.
    bool* was_deleted_ptr_ = nullptr;

    // Handle for FindFirstChangeNotification.
    HANDLE handle_ = INVALID_HANDLE_VALUE;

    // ObjectWatcher to watch handle_ for events.
    win::ObjectWatcher watcher_;

    // Set to true to watch the sub trees of the specified directory file path.
    bool recursive_watch_ = false;

    DISALLOW_COPY_AND_ASSIGN(FilePathWatcherImpl);
};

//--------------------------------------------------------------------------------------------------
FilePathWatcherImpl::FilePathWatcherImpl(std::shared_ptr<TaskRunner> task_runner)
    : FilePathWatcher::PlatformDelegate(task_runner),
      watcher_(task_runner)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
FilePathWatcherImpl::~FilePathWatcherImpl()
{
    DCHECK(!taskRunner() || taskRunner()->belongsToCurrentThread());

    if (was_deleted_ptr_)
        *was_deleted_ptr_ = true;
}

//--------------------------------------------------------------------------------------------------
std::optional<FilePathWatcherImpl::Revision> FilePathWatcherImpl::revision() const
{
    // Directory notifications do not identify the file. Compare the target itself:
    // a sibling SQLite WAL can change many times between two configuration saves.
    // Include change time and file ID for in-place saves and replace-by-rename.
    win::ScopedHandle file(CreateFileW(target_.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!file.isValid() || !GetFileInformationByHandle(file.get(), &info))
        return std::nullopt;

    FILE_BASIC_INFO basic = {};
    if (!GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)))
    {
        // Some file systems do not expose ChangeTime.
        basic.LastWriteTime.HighPart = static_cast<LONG>(info.ftLastWriteTime.dwHighDateTime);
        basic.LastWriteTime.LowPart = info.ftLastWriteTime.dwLowDateTime;
    }
    return Revision{basic.LastWriteTime.QuadPart, basic.ChangeTime.QuadPart,
                    info.nFileIndexHigh, info.nFileIndexLow, info.nFileSizeHigh, info.nFileSizeLow};
}

//--------------------------------------------------------------------------------------------------
bool FilePathWatcherImpl::watch(const std::filesystem::path& path,
                                bool recursive,
                                const FilePathWatcher::Callback& callback)
{
    DCHECK(target_.empty()); // Can only watch one path.

    callback_ = callback;
    target_ = path;
    recursive_watch_ = recursive;

    std::error_code error_code;
    is_directory_ = std::filesystem::is_directory(target_, error_code);
    last_revision_ = revision();

    if (!updateWatch())
        return false;

    watcher_.startWatchingOnce(handle_, this);
    return true;
}

//--------------------------------------------------------------------------------------------------
void FilePathWatcherImpl::cancel()
{
    if (!callback_)
    {
        // Watch was never called, or the |task_runner_| has already quit.
        setCancelled();
        return;
    }

    DCHECK(taskRunner()->belongsToCurrentThread());
    setCancelled();

    if (handle_ != INVALID_HANDLE_VALUE)
        destroyWatch();

    callback_ = nullptr;
}

//--------------------------------------------------------------------------------------------------
void FilePathWatcherImpl::onObjectSignaled(HANDLE object)
{
    DCHECK(taskRunner()->belongsToCurrentThread());
    DCHECK_EQ(object, handle_);
    DCHECK(!was_deleted_ptr_);

    bool was_deleted = false;
    was_deleted_ptr_ = &was_deleted;

    // Re-arm the parent before sampling the file to avoid losing a concurrent save.
    // Keep the existing handle for ordinary file notifications instead of reopening
    // both the file and its parent on every unrelated write.
    const bool reuse_parent = !recursive_watch_ && !is_directory_ && last_revision_ &&
                              FindNextChangeNotification(handle_);
    if (!reuse_parent && !updateWatch())
    {
        was_deleted_ptr_ = nullptr;
        callback_(target_, true /* error */);
        return;
    }

    auto current = revision();
    if (recursive_watch_ || is_directory_ || current != last_revision_)
    {
        last_revision_ = current;
        callback_(target_, false);
    }

    // The watch may have been cancelled by the callback.
    if (!was_deleted)
    {
        was_deleted_ptr_ = nullptr;
        if (callback_ && handle_ != INVALID_HANDLE_VALUE)
            watcher_.startWatchingOnce(handle_, this);
    }
}

//--------------------------------------------------------------------------------------------------
// static
bool FilePathWatcherImpl::setupWatchHandle(const std::filesystem::path& dir,
                                           bool recursive,
                                           HANDLE* handle)
{
    static const DWORD flags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE |
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_DIR_NAME |
        FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SECURITY;

    *handle = FindFirstChangeNotificationW(dir.c_str(), recursive, flags);
    if (*handle != INVALID_HANDLE_VALUE)
    {
        // Make sure the handle we got points to an existing directory. It seems that windows
        // sometimes hands out watches to directories that are about to go away, but doesn't sent
        // notifications if that happens.
        DWORD attr = GetFileAttributesW(dir.c_str());

        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        {
            FindCloseChangeNotification(*handle);
            *handle = INVALID_HANDLE_VALUE;
        }

        return true;
    }

    // If FindFirstChangeNotification failed because the target directory doesn't exist, access is
    // denied (happens if the file is already gone but there are still handles open), or the target
    // is not a directory, try the immediate parent directory instead.
    DWORD error_code = GetLastError();
    if (error_code != ERROR_FILE_NOT_FOUND &&
        error_code != ERROR_PATH_NOT_FOUND &&
        error_code != ERROR_ACCESS_DENIED &&
        error_code != ERROR_SHARING_VIOLATION &&
        error_code != ERROR_DIRECTORY)
    {
        DPLOG(LS_ERROR) << "FindFirstChangeNotification failed for " << dir;
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool FilePathWatcherImpl::updateWatch()
{
    if (handle_ != INVALID_HANDLE_VALUE)
        destroyWatch();

    // Start at the target and walk up the directory chain until we succesfully create a watch
    // handle in |handle_|. |child_dirs| keeps a stack of child directories stripped from target,
    // in reverse order.
    std::vector<std::filesystem::path> child_dirs;
    std::filesystem::path watched_path(target_);

    while (true)
    {
        if (!setupWatchHandle(watched_path, recursive_watch_, &handle_))
            return false;

        // Break if a valid handle is returned. Try the parent directory otherwise.
        if (handle_ != INVALID_HANDLE_VALUE)
            break;

        // Abort if we hit the root directory.
        child_dirs.emplace_back(watched_path.parent_path());

        std::filesystem::path parent(watched_path);
        parent.remove_filename();

        if (parent == watched_path)
        {
            LOG(LS_ERROR) << "Reached the root directory";
            return false;
        }

        watched_path = parent;
    }

    // At this point, handle_ is valid. However, the bottom-up search that the above code performs
    // races against directory creation. So try to walk back down and see whether any children
    // appeared in the mean time.
    while (!child_dirs.empty())
    {
        watched_path = watched_path.append(child_dirs.back().c_str());
        child_dirs.pop_back();

        HANDLE temp_handle = INVALID_HANDLE_VALUE;

        if (!setupWatchHandle(watched_path, recursive_watch_, &temp_handle))
            return false;

        if (temp_handle == INVALID_HANDLE_VALUE)
            break;

        if (!FindCloseChangeNotification(handle_))
        {
            PLOG(LS_ERROR) << "FindCloseChangeNotification failed";
        }
        handle_ = temp_handle;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void FilePathWatcherImpl::destroyWatch()
{
    watcher_.stopWatching();

    if (!FindCloseChangeNotification(handle_))
    {
        PLOG(LS_ERROR) << "FindCloseChangeNotification failed";
    }
    handle_ = INVALID_HANDLE_VALUE;
}

}  // namespace

//--------------------------------------------------------------------------------------------------
FilePathWatcher::FilePathWatcher(std::shared_ptr<TaskRunner> task_runner)
{
    impl_ = std::make_shared<FilePathWatcherImpl>(std::move(task_runner));
}

} // namespace base
