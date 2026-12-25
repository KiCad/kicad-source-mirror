/*
* This program source code file is part of KiCad, a free EDA CAD application.
*
* Copyright The KiCad Developers, see AUTHORS.txt for contributors.
*
* This program is free software: you can redistribute it and/or modify it
* under the terms of the GNU General Public License as published by the
* Free Software Foundation, either version 3 of the License, or (at your
* option) any later version.
*
* This program is distributed in the hope that it will be useful, but
* WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#pragma once

#include <stdio.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class wxString;
class wxFileName;

namespace KIPLATFORM
{
namespace IO
{
    /**
     * RAII wrapper for memory-mapped file I/O.
     *
     * Uses mmap on POSIX and MapViewOfFile on Windows. Falls back to reading
     * the entire file into a heap buffer if memory mapping is unavailable.
     */
    class MAPPED_FILE
    {
    public:
        explicit MAPPED_FILE( const wxString& aFileName );
        ~MAPPED_FILE();

        MAPPED_FILE( const MAPPED_FILE& ) = delete;
        MAPPED_FILE& operator=( const MAPPED_FILE& ) = delete;

        const uint8_t* Data() const { return m_data; }
        size_t         Size() const { return m_size; }

    private:
        void readIntoBuffer( const wxString& aFileName );

        const uint8_t* m_data = nullptr;
        size_t         m_size = 0;

#ifdef _WIN32
        void*          m_fileHandle = nullptr;
        void*          m_mapHandle = nullptr;
#else
        bool           m_isMapped = false;
#endif

        std::vector<uint8_t> m_fallbackBuffer;
    };

    /**
     * An exclusive advisory lock on a file, held for the lifetime of this object.
     *
     * The operating system releases the lock when the holding process dies, however it dies,
     * so a lock that can be taken proves that whoever wrote the file is gone.  That answer
     * costs nothing to obtain and needs no cooperation from the other process, unlike a
     * recorded process id, which is meaningless outside the pid namespace that recorded it.
     *
     * POSIX uses flock(2), which is held by the open file description; Windows locks a byte
     * far past the end of the file so that readers can still see the contents.  The
     * descriptor is opened close-on-exec: a child that inherited it would keep the lock alive
     * past the death of its owner.
     *
     * Windows releases the locks of a process that died in its own time rather than at once,
     * so shortly after a crash a lock can still read as held.  That errs towards leaving a
     * lock alone, which is the safe direction to err in.
     *
     * Content is read and written through the locked descriptor rather than by path, so that
     * a file replaced underneath us cannot be mistaken for the one we hold.
     */
    class FILE_LOCK
    {
    public:
        enum class STATE
        {
            NONE,           ///< No file is open
            HELD,           ///< We hold the lock
            BUSY,           ///< Another process holds the lock
            UNSUPPORTED     ///< The file is open but the filesystem cannot answer
        };

        FILE_LOCK() = default;
        ~FILE_LOCK();

        FILE_LOCK( FILE_LOCK&& aOther ) noexcept;
        FILE_LOCK& operator=( FILE_LOCK&& aOther ) noexcept;

        FILE_LOCK( const FILE_LOCK& ) = delete;
        FILE_LOCK& operator=( const FILE_LOCK& ) = delete;

        /**
         * Open @p aPath, creating it if it does not exist, and try to take the lock without
         * ever blocking on it.
         *
         * The file stays open whatever the outcome, so the caller can read the contents of a
         * lock another process holds.
         *
         * @param aPath      file to open and lock.
         * @param aCreated   set true if this call created the file, false if it existed.
         * @return the resulting lock state.
         */
        STATE Acquire( const wxString& aPath, bool& aCreated );

        /**
         * Open an existing file and report whether another process holds its lock, creating
         * nothing and keeping no lock of our own, so that a caller which only wants to know who
         * holds a lock cannot disturb it.
         *
         * @param aPath          file to look at.
         * @param aHeldByAnother set true only when another process provably holds the lock, so
         *                       that an answer we cannot obtain never reads as in use.
         * @return true if the file was opened, and its contents can therefore be read.
         */
        bool OpenForInspect( const wxString& aPath, bool& aHeldByAnother );

        bool IsOpen() const;

        /**
         * Read the whole file through the descriptor we hold.
         */
        bool ReadAll( std::string& aContents ) const;

        /**
         * Replace the file contents through the descriptor we hold, keeping the same inode.
         */
        bool Rewrite( const std::string& aContents );

        /**
         * Release the lock and close the file.
         */
        void Release();

    private:
#ifdef _WIN32
        void* m_handle = nullptr;
#else
        int   m_fd = -1;
#endif
        STATE m_state = STATE::NONE;
    };

    /**
     * Buffer size for file I/O operations on cloud-synced folders.
     *
     * Cloud sync services like Google Drive, OneDrive, and Dropbox can report stale file sizes
     * during seek operations immediately after writing. Using a 512KB buffer reduces the number
     * of I/O operations and allows the cloud sync driver to flush data more reliably before
     * subsequent reads. This value was determined empirically to eliminate sync issues.
     */
    static constexpr size_t CLOUD_SYNC_BUFFER_SIZE = 512 * 1024;
    /**
     * Opens the file like fopen but sets flags (if available) for sequential read hinting.
     * Only use this variant of fopen if the file is truely going to be read sequentially only
     * otherwise you may encounter performance penalities.
     *
     * Windows in particular is a little ulgy to set the sequential scan flag compared
     * to say linux and it's posix_fadvise
     */
    FILE* SeqFOpen( const wxString& aPath, const wxString& mode );

    /**
     * Duplicates the file security data from one file to another ensuring that they are
     * the same between both.  This assumes that the user has permission to set @p aDest
     * @return true if the process was successful
     */
    bool DuplicatePermissions( const wxString& aSrc, const wxString& aDest );

    /**
     * Ensures that a file has write permissions.
     * This is useful after copying files that may have been read-only.
     * @param aFilePath path to the file to make writeable
     * @return true if the process was successful
     */
    bool MakeWriteable( const wxString& aFilePath );

    /**
     * Deny direct execution of a regular file while preserving read and write access.
     * This does not prevent an interpreter from reading a script as data.
     *
     * @return True if execution is disabled. Refuse symlinks and multiply linked files
     *         to avoid changing permissions on another file through a cache entry.
     */
    bool DisableFileExecution( const wxString& aPath );

    /**
    * Helper function to determine the status of the 'Hidden' file attribute.
    * @return true if the file attribut is set.
    */
    bool IsFileHidden( const wxString& aFileName );

    /**
     * Adjusts a filename to be a long path compatible.
     * This is a no-op on non-Windows platforms.
     */
    void LongPathAdjustment( wxFileName& aFilename );

    /**
     * Computes a hash of modification times and sizes for files matching a pattern.
     * Used for cache invalidation by detecting changes to library directories.
     *
     * @param aDirPath  Directory to search
     * @param aFilespec Wildcard pattern to match (e.g. "*.kicad_mod")
     * @return Hash value that changes when any matching file is modified
     */
    long long TimestampDir( const wxString& aDirPath, const wxString& aFilespec );

    /**
     * Flushes user-space buffers for @p aFp and forces the kernel/filesystem to commit
     * the file's data blocks to stable storage.
     *
     * POSIX uses fflush + fsync. macOS uses fflush + fcntl F_FULLFSYNC, which is stronger
     * than fsync on APFS/HFS+ (the kernel flushes the drive's own write cache). Windows
     * uses fflush + FlushFileBuffers.
     *
     * @param aFp open FILE*; must remain open across the call.
     * @return true if every layer reported success.
     */
    bool FlushToDisk( FILE* aFp );

    /**
     * Forces a directory entry's metadata to stable storage. Without this, a rename()
     * that successfully returns can still be lost on power loss because the directory
     * inode isn't yet committed to the journal.
     *
     * POSIX opens the directory read-only and calls fsync on its fd. Windows returns
     * true without action since NTFS metadata journaling handles this automatically.
     *
     * @param aDirPath directory containing the files just renamed.
     * @return true on success or on platforms where the call is a no-op.
     */
    bool FlushDirectory( const wxString& aDirPath );

    /**
     * Atomically replaces @p aDst with @p aSrc. Both paths must live on the same
     * filesystem; cross-device renames are not atomic.
     *
     * POSIX uses rename(2), which is atomic w.r.t. concurrent opens. Windows uses
     * MoveFileExW with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH and falls
     * back to ReplaceFileW for cases (antivirus, indexer, share-locked) that reject
     * MoveFileEx. A brief retry loop absorbs transient ERROR_SHARING_VIOLATION and
     * ERROR_ACCESS_DENIED on Windows.
     *
     * On success @p aSrc no longer exists; on failure it is left in place so the
     * caller can clean up.
     *
     * @param aSrc     source path, typically a sibling temp file of aDst.
     * @param aDst     destination path.
     * @param aError   optional out-parameter populated with a human-readable message.
     * @return true if the rename committed atomically.
     */
    bool AtomicRename( const wxString& aSrc, const wxString& aDst, wxString* aError = nullptr );

    /**
     * Moves @p aSrc to @p aDst only when nothing exists at @p aDst, in one step, so a file
     * another process creates there meanwhile is never replaced. Both paths must live on the
     * same filesystem.
     *
     * Linux uses renameat2 with RENAME_NOREPLACE, macOS renamex_np with RENAME_EXCL and Windows
     * MoveFileExW without MOVEFILE_REPLACE_EXISTING. A POSIX filesystem that refuses those flags
     * falls back to link(2) then unlink(2), which never replaces either. One without hard links,
     * such as FAT or SSHFS, gets CopyToNewFile() and then unlink(2).
     *
     * On failure @p aSrc is left in place so the caller can clean up.
     *
     * @param aSrc     source path, typically a sibling temp file of aDst.
     * @param aDst     destination path.
     * @param aExists  optional, set true when nothing moved because @p aDst exists.
     * @param aError   optional out-parameter populated with a human-readable message.
     * @return true if @p aSrc now lives at @p aDst.
     */
    bool RenameNoReplace( const wxString& aSrc, const wxString& aDst, bool* aExists = nullptr,
                          wxString* aError = nullptr );

#ifndef _WIN32
    /**
     * Copies @p aSrc to a file created at @p aDst only when nothing exists there. The create is
     * exclusive (O_CREAT|O_EXCL), so a file another process makes at @p aDst is never touched.
     * @p aSrc is left as it was.
     *
     * The copy is flushed to disk before closing. A partial @p aDst is removed on failure while
     * it is still the file this call created.
     *
     * @param aSrc     file to copy.
     * @param aDst     path of the new file.
     * @param aExists  optional, set true when nothing was copied because @p aDst exists.
     * @param aError   optional out-parameter populated with a human-readable message.
     * @return true if @p aDst now holds a full copy of @p aSrc.
     */
    bool CopyToNewFile( const wxString& aSrc, const wxString& aDst, bool* aExists = nullptr,
                        wxString* aError = nullptr );
#endif

    /**
     * Returns a unique sibling path of @p aTargetPath suitable as an atomic-save temp
     * file. The sibling lives in the same directory so rename() stays atomic. Uniqueness
     * is provided by process pid plus a process-wide atomic counter.
     */
    wxString MakeSiblingTempPath( const wxString& aTargetPath );

    /**
     * Opens a fresh sibling temp file next to @p aTargetPath with exclusive-create
     * semantics (POSIX O_CREAT|O_EXCL, Windows CREATE_NEW). A pre-existing file at the
     * chosen temp path is never opened or truncated; if the candidate is taken the
     * helper retries with a new counter value.
     *
     * The returned FILE* is opened with @p aMode ("wb" typically). On success
     * @p aTempPathOut receives the path actually created. On failure the FILE* is
     * nullptr and @p aError (if provided) holds a human-readable message.
     *
     * Callers own the FILE* and must fclose/remove the temp file as appropriate.
     */
    FILE* OpenUniqueSiblingTempFile( const wxString& aTargetPath, const wxString& aMode,
                                     wxString* aTempPathOut, wxString* aError = nullptr );

    /**
     * If @p aPath is a symlink, returns the canonical path of its referent so
     * atomic-save operations replace the underlying file rather than the link itself.
     * When @p aPath is not a symlink (or does not yet exist) the input is returned
     * unchanged. On Windows other reparse points such as junctions and cloud
     * placeholders are left alone.
     */
    wxString ResolveSymlinkTarget( const wxString& aPath );

    /**
     * Opaque snapshot of filesystem attributes that MakeWriteable may alter and that the
     * atomic rename sequence does not preserve by itself. On Windows this holds the
     * FILE_ATTRIBUTE_READONLY / FILE_ATTRIBUTE_HIDDEN bits (which SetFileSecurity does
     * not carry). On POSIX this is an uncaptured placeholder since DuplicatePermissions
     * + rename already preserve mode.
     */
    struct TARGET_ATTRS
    {
        std::uint32_t value    = 0;
        bool          captured = false;
    };

    /**
     * Captures attributes of an existing @p aPath that must survive an atomic rename.
     * Windows reads GetFileAttributesW and stores READONLY/HIDDEN bits. POSIX returns
     * an uncaptured snapshot. Call before any mutation of the target (MakeWriteable).
     */
    TARGET_ATTRS CaptureTargetAttributes( const wxString& aPath );

    /**
     * Re-applies attributes previously captured by @ref CaptureTargetAttributes.
     *
     * Safe to call on either the happy path (restores HIDDEN/READONLY bits to the new
     * file produced by the rename, which DuplicatePermissions would not have carried) or
     * the failure path (rolls back a MakeWriteable mutation on the original target).
     *
     * @return true if the attributes were re-applied or the snapshot is a no-op; false
     *         only if the OS rejected the attribute change.
     */
    bool ApplyTargetAttributes( const wxString& aPath, const TARGET_ATTRS& aAttrs );

    /**
     * Completes an atomic save. Assumes @p aTempPath has been fully written, fsynced,
     * and closed. Clears any read-only/hidden attributes on an existing @p aTargetPath,
     * duplicates its permissions onto the temp file, atomically renames @p aTempPath
     * onto @p aTargetPath, and fsyncs the containing directory so the rename itself is
     * durable across power loss. The permission copy is best effort since some volumes
     * cannot store them; the save proceeds with the temp file's own permissions.
     *
     * On failure @p aTempPath is left in place for the caller to clean up.
     *
     * @param aTempPath   already-closed source temp file.
     * @param aTargetPath final destination path.
     * @param aError      optional human-readable failure message.
     * @return true on durable commit.
     */
    bool CommitTempFile( const wxString& aTempPath, const wxString& aTargetPath,
                         wxString* aError = nullptr );

    /**
     * Writes @p aData to @p aTargetPath via a sibling temp file, fsyncs the data and
     * directory, and atomically replaces the target. A crash or power loss at any
     * point leaves @p aTargetPath either byte-identical to its prior contents or
     * byte-identical to @p aData -- never truncated or partially written.
     *
     * If @p aTargetPath already exists its permissions are duplicated onto the
     * replacement where the volume supports that, and any read-only/hidden attributes
     * are cleared first so cloud sync services don't block the rename.
     *
     * @param aTargetPath final destination path.
     * @param aData       pointer to bytes to write.
     * @param aSize       number of bytes in aData.
     * @param aError      optional out-parameter populated with a human-readable
     *                    message on failure.
     * @return true on durable commit of aData to aTargetPath.
     */
    bool AtomicWriteFile( const wxString& aTargetPath, const void* aData, size_t aSize,
                          wxString* aError = nullptr );

    /**
     * AtomicWriteFile() that asks @p aCommit, once the temp file is durable and just before
     * the rename, whether to go on. Checking the target there leaves only the rename between
     * the check and the replacement. When @p aCommit returns false the temp file is removed,
     * @p aTargetPath is left as it is, and the call returns false with @p aError unset.
     */
    bool AtomicWriteFile( const wxString& aTargetPath, const void* aData, size_t aSize, wxString* aError,
                          const std::function<bool()>& aCommit );

    /**
     * @return true if the extension has a high probability of being dangerous (ie: an 'exe'
     *         or something).
     */
    bool IsExtensionDangerous( const wxString& aExt );

} // namespace IO
} // namespace KIPLATFORM

