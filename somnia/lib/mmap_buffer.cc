#include "somnia/lib/mmap_buffer.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/metrics.h"
#include <fcntl.h>
#include <linux/memfd.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/resource.h>

namespace somnia {

inline ThreadSafeCounterMetric<std::uint64_t> kNumBytesAllocatedToMMAPBufferHugePages{
    "num_bytes_mmap_buffer_huge_pages"};
inline ThreadSafeCounterMetric<std::uint64_t> kNumBytesAllocatedToMMAPBufferNormalPages{
    "num_bytes_mmap_buffer_normal_pages"};
inline ThreadSafeCounterMetric<std::uint64_t> kNumBytesFreedFromMMAPBuffer{
    "num_bytes_mmap_buffer_freed"};
inline ThreadSafeCounterMetric<std::uint64_t> kNumBytesAllocatedToNonNormalTCMalloc{
    "num_bytes_non_normal_tcmalloc"};

// We use environment variables to change which huge-page sizes we will try and use, if any.
bool Use2MBHugePages() {
  static const bool kUse2MBHugePages = EnvironmentVariableIsDefined("SOMNIA_USE_2MB_HUGE_PAGES");
  return kUse2MBHugePages;
}

bool Use1GBHugePages() {
  static const bool kUse1GBHugePages = EnvironmentVariableIsDefined("SOMNIA_USE_1GB_HUGE_PAGES");
  return kUse1GBHugePages;
}

int ResolveProtectionFlag(MMAPProtection protection) {
  switch (protection) {
  case MMAPProtection::kNoAccess: {
    return PROT_NONE;
  }
  case MMAPProtection::kWritable: {
    return PROT_WRITE | PROT_READ;
  }
  case MMAPProtection::kExecutable: {
    return PROT_EXEC | PROT_READ;
  }
  default: {
    return PROT_NONE;
  }
  }
}

// Use Somnia's MMAP wrapper to allocate TCMalloc regions. TCMalloc has been patched to call
// `SomniaTCMallocMMAPWrapper` instead of `mmap` when allocating system memory.
extern "C" {
void* SomniaTCMallocMMAPWrapper(void* address, size_t length, int prot, int flags, int fd,
                                off_t offset, bool is_normal_allocation) {
  if (is_normal_allocation) {
    // Use our MMAP wrapper for normal allocations.
    RELEASE_ASSERT_NO_ALLOC((flags & MAP_FIXED_NOREPLACE) != 0);
    RELEASE_ASSERT_NO_ALLOC(fd == -1);
    RELEASE_ASSERT_NO_ALLOC(offset == 0);
    bool used_huge_pages;
    return AllocateMMAPBuffer(address != nullptr ? Optional<void*>(address) : std::nullopt, length,
                              MMAPProtection::kWritable, MMAPFlags::kFixedNoReplace, std::nullopt,
                              used_huge_pages);
  } else {
    // Just use mmap for non normal allocations.
    kNumBytesAllocatedToNonNormalTCMalloc.Increment(length);
    return mmap(address, length, prot, flags, fd, offset);
  }
}
}

std::uint64_t GetLockedMemoryLimit() {
  struct rlimit limit;

  // Get the current RLIMIT_MEMLOCK
  if (getrlimit(RLIMIT_MEMLOCK, &limit) == 0) {
    return limit.rlim_cur;
  } else {
    spdlog::error("Failed to get RLIMIT_MEMLOCK limit.");
    RELEASE_ASSERT(false);
  }
}

std::size_t GetMMAPBufferPageSize() {
  if (Use1GBHugePages()) {
    return 1ull * 1024 * 1024 * 1024;
  } else if (Use2MBHugePages()) {
    return 2ull * 1024 * 1024;
  } else {
    return 4096;
  }
}

MemfdFileDescriptor CreateNamedMemfdFile(const std::string& name, std::size_t size_bytes,
                                         bool use_huge_pages) {
  // Try create a memfd file using huge pages.
  int flags = 0;
  RELEASE_ASSERT(size_bytes % GetMMAPBufferPageSize() == 0);

  if (Use2MBHugePages() && use_huge_pages) {
    flags |= MFD_HUGETLB;
    flags |= MFD_HUGE_2MB;
  }
  if (Use1GBHugePages() && use_huge_pages) {
    flags |= MFD_HUGETLB;
    flags |= MFD_HUGE_1GB;
  }
  int fd = memfd_create(name.c_str(), flags);
  RELEASE_ASSERT(fd >= 0);

  // And resize for our capacity.
  int result = ftruncate(fd, size_bytes);
  if (result == 0) {
    spdlog::debug("CreateNamedMemfdFile with size {} succeeded.", size_bytes);
    return fd;
  }

  // If that failed, try without huge pages.
  close(fd);
  fd = memfd_create(name.c_str(), 0);
  RELEASE_ASSERT(fd >= 0);

  // And resize for our capacity.
  result = ftruncate(fd, size_bytes);
  if (result == 0) {
    spdlog::debug("CreateNamedMemfdFile with size {} succeeded without huge pages.", size_bytes);
    return fd;
  }

  spdlog::error("CreateNamedMemfdFile failed with size {}: {}", size_bytes, strerror(errno));
  RELEASE_ASSERT(false);
  return -1;
}

void FreeNamedMemfdFile(MemfdFileDescriptor file) {
  close(file);
}

void* AllocateMMAPBuffer(Optional<void*> hint, std::size_t size_bytes, MMAPProtection protection,
                         MMAPFlags flags, Optional<MemfdFileDescriptor> named_file,
                         bool& used_huge_pages) {
  if (size_bytes == 0) {
    return nullptr;
  }

  // The size has to be a multiple of the page size.
  if (size_bytes % GetMMAPBufferPageSize() != 0) {
    spdlog::critical("Attempting to allocate memory of size {}, not divisible by MMAP page size {}",
                     size_bytes, GetMMAPBufferPageSize());
    RELEASE_ASSERT(false);
  }

  int protection_flags = ResolveProtectionFlag(protection);

  int base_mmap_flags = 0;
  if ((flags & MMAPFlags::kShared) != 0) {
    base_mmap_flags |= MAP_SHARED;
  } else {
    base_mmap_flags |= MAP_PRIVATE;
    base_mmap_flags |= MAP_ANONYMOUS;
  }
  if ((flags & MMAPFlags::kPopulatePageTable) != 0) {
    // Creating mmap with MAP_POPULATE forces all pages into RAM.
    base_mmap_flags |= MAP_POPULATE;
  }
  if ((flags & MMAPFlags::kFixed) != 0) {
    base_mmap_flags |= MAP_FIXED;
  }
  if ((flags & MMAPFlags::kFixedNoReplace) != 0) {
    base_mmap_flags |= MAP_FIXED_NOREPLACE;
  }

  // Then try with huge pages first.
  int mmap_flags = base_mmap_flags;
  used_huge_pages = false;
  if (Use2MBHugePages()) {
    mmap_flags |= MAP_HUGETLB;
    mmap_flags |= MAP_HUGE_2MB;
    used_huge_pages = true;
  }
  if (Use1GBHugePages()) {
    mmap_flags |= MAP_HUGETLB;
    mmap_flags |= MAP_HUGE_1GB;
    used_huge_pages = true;
  }
  void* pointer = mmap(hint ? *hint : nullptr, size_bytes, protection_flags, mmap_flags,
                       named_file ? *named_file : -1, 0);
  if (pointer == MAP_FAILED) {
    LOG_STDERR_NO_ALLOC(
        "mmap of size %lu using huge pages (with page size %lu) failed: %s. Falling back to "
        "without huge pages.\n",
        size_bytes, GetMMAPBufferPageSize(), strerror(errno));

    // Try and allocate without hugepages instead.
    used_huge_pages = false;
    mmap_flags = base_mmap_flags;
    pointer = mmap(hint ? *hint : nullptr, size_bytes, protection_flags, mmap_flags,
                   named_file ? *named_file : -1, 0);
    if (pointer == MAP_FAILED) {
      LOG_STDERR_NO_ALLOC("Allocating mmap still failed with: %s. Exiting.\n", strerror(errno));
      RELEASE_ASSERT_NO_ALLOC(false);
    } else {
      // The normal allocation succeeded.
      kNumBytesAllocatedToMMAPBufferNormalPages.Increment(size_bytes);
    }
  } else if (used_huge_pages) {
    // The huge pages allocation succeeded.
    kNumBytesAllocatedToMMAPBufferHugePages.Increment(size_bytes);
  } else {
    // The normal allocation succeeded.
    kNumBytesAllocatedToMMAPBufferNormalPages.Increment(size_bytes);
  }
  RELEASE_ASSERT_NO_ALLOC(pointer != MAP_FAILED);

  if (protection == MMAPProtection::kWritable) {
    // Write a value to the buffer, to make sure it has actually been created. mmap will sometimes
    // succeed but throw a SIGBUS when you actually try and write to it.
    *static_cast<std::uint8_t*>(pointer) = 1;
  }

  return pointer;
}

void FreeMMAPBuffer(void* pointer, std::size_t size_bytes) {
  if (size_bytes == 0) {
    return;
  }

  int result = munmap(pointer, size_bytes);
  if (result != 0) {
    LOG_STDERR_NO_ALLOC("Failed to free mmap of size %lu: %s\n", size_bytes, strerror(errno));
  }
  RELEASE_ASSERT_NO_ALLOC(result == 0);

  kNumBytesFreedFromMMAPBuffer.Increment(size_bytes);
}

bool SetMMAPBufferProtection(void* pointer, std::size_t size_bytes, MMAPProtection protection) {
  if (size_bytes == 0) {
    return false;
  }

  int result = mprotect(pointer, size_bytes, ResolveProtectionFlag(protection));
  if (result != 0) {
    LOG_STDERR_NO_ALLOC("Failed to set access protection on memory map of size %lu: %s\n",
                        size_bytes, strerror(errno));
    return false;
  }

  return true;
}
}  // namespace somnia