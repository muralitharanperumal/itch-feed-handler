#pragma once

#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>

#include <fcntl.h>      // open
#include <sys/mman.h>   // mmap, madvise, munmap
#include <sys/stat.h>   // fstat
#include <unistd.h>     // close

namespace common {

// A whole file, read-only, as one span of bytes, without reading it into memory first.
//
// mmap maps the file into our address space: touching a page the first time faults it
// in from the kernel's page cache, and the pages ARE the page cache (no copy into a
// buffer of ours). MADV_SEQUENTIAL tells the kernel we read front to back, so it reads
// ahead aggressively and can drop pages behind us. Memory use doesn't grow with the file.
//
// Owns the mapping: unmapped in the destructor. Not copyable or movable, so exactly one
// object owns it (a copy would unmap twice).
class MappedFile {
public:
    // Throws std::system_error (with the errno reason) if the file can't be opened or mapped.
    explicit MappedFile(const std::filesystem::path& path) {
        const int fd = ::open(path.c_str(), O_RDONLY);   // POSIX: c_str() is the native const char*
        if (fd < 0) throw std::system_error(errno, std::generic_category(), "open " + path.string());

        struct stat st {};
        if (::fstat(fd, &st) != 0) fail(fd, "fstat " + path.string());
        size_ = static_cast<std::size_t>(st.st_size);

        if (size_ > 0) {   // mmap of length 0 is an error (EINVAL): an empty file maps to nothing
            void* p = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
            if (p == MAP_FAILED) fail(fd, "mmap " + path.string());
            data_ = static_cast<const std::byte*>(p);
            ::madvise(p, size_, MADV_SEQUENTIAL);   // a hint: failing is harmless, so unchecked
        }
        ::close(fd);   // the mapping keeps the file alive; the descriptor isn't needed
    }

    ~MappedFile() {
        if (data_ != nullptr) ::munmap(const_cast<std::byte*>(data_), size_);
    }

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    std::span<const std::byte> bytes() const { return {data_, size_}; }
    std::size_t size() const { return size_; }

    // Replace the access-pattern hint given at construction (MADV_SEQUENTIAL), e.g. with
    // MADV_NORMAL when the file will be read more than once: SEQUENTIAL lets the kernel
    // drop pages soon after they're read, so a second pass would fault them back in.
    // A hint only: returns false (errno set) if the kernel rejects it.
    bool advise(int advice) const {
        if (data_ == nullptr) return true;   // empty file: nothing mapped
        return ::madvise(const_cast<std::byte*>(data_), size_, advice) == 0;
    }

private:
    // Close the descriptor and throw, keeping the errno of the call that failed.
    [[noreturn]] static void fail(int fd, const std::string& what) {
        const int err = errno;   // close() could overwrite errno
        ::close(fd);
        throw std::system_error(err, std::generic_category(), what);
    }

    const std::byte* data_ = nullptr;
    std::size_t size_ = 0;
};

} // namespace common
