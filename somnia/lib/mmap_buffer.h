#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"

namespace somnia {

enum class MMAPFlags : int {
  kNone = 0,
  kShared = 1,
  kFixed = 2,
  kFixedNoReplace = 4,
  kPopulatePageTable = 8,
};

inline MMAPFlags operator|(MMAPFlags a, MMAPFlags b) {
  return static_cast<MMAPFlags>(static_cast<int>(a) | static_cast<int>(b));
}

inline int operator&(MMAPFlags a, MMAPFlags b) {
  return static_cast<int>(a) & static_cast<int>(b);
}

std::size_t GetMMAPBufferPageSize();

// We are intentionally strict in limiting access protections around MMAP allocations, to prevent
// memory pages from being writable and executable.
enum class MMAPProtection : int {
  kNoAccess = 0,
  kWritable = 1,
  kExecutable = 2,
};

using MemfdFileDescriptor = int;
MemfdFileDescriptor CreateNamedMemfdFile(const std::string& name, std::size_t size_bytes,
                                         bool use_huge_pages);
void FreeNamedMemfdFile(MemfdFileDescriptor file);

// These methods are guaranteed not to allocate.
void* AllocateMMAPBuffer(Optional<void*> hint, std::size_t size_bytes, MMAPProtection protection,
                         MMAPFlags flags, Optional<MemfdFileDescriptor> named_file,
                         bool& used_huge_pages);
void FreeMMAPBuffer(void* pointer, std::size_t size_bytes);
bool SetMMAPBufferProtection(void* pointer, std::size_t size_bytes, MMAPProtection protection);

template <typename T, std::size_t Alignment, MMAPFlags Flags = MMAPFlags::kNone>
class MMAPAllocator {
public:
  // The following will be the same for virtually all allocators.
  typedef T* pointer;
  typedef const T* const_pointer;
  typedef T& reference;
  typedef const T& const_reference;
  typedef T value_type;
  typedef std::size_t size_type;
  typedef ptrdiff_t difference_type;

  T* address(T& r) const {
    return &r;
  }

  const T* address(const T& s) const {
    return &s;
  }

  std::size_t max_size() const {
    // The following has been carefully written to be independent of
    // the definition of size_t and to avoid signed/unsigned warnings.
    return (static_cast<std::size_t>(0) - static_cast<std::size_t>(1)) / sizeof(T);
  }

  template <typename U>
  struct rebind {
    typedef MMAPAllocator<U, Alignment, Flags> other;
  };

  bool operator!=(const MMAPAllocator& other) const {
    return !(*this == other);
  }

  void construct(T* const p, const T& t) const {
    void* const pv = static_cast<void*>(p);

    new (pv) T(t);
  }

  void destroy(T* const p) const {
    p->~T();
  }

  bool operator==(const MMAPAllocator& other) const {
    return true;
  }

  MMAPAllocator() {}
  MMAPAllocator(const MMAPAllocator&) {}
  template <typename U>
  MMAPAllocator(const MMAPAllocator<U, Alignment, Flags>&) {}
  ~MMAPAllocator() {}

  T* allocate(const std::size_t n, MMAPProtection protection = MMAPProtection::kWritable) const {
    if (n == 0) {
      return NULL;
    }

    // Allocate using MMAP. This will be page aligned.
    bool used_huge_pages;
    return static_cast<T*>(AllocateMMAPBuffer(std::nullopt, n * sizeof(T), protection, Flags,
                                              std::nullopt, used_huge_pages));
  }

  void deallocate(T* const p, const std::size_t n) const {
    FreeMMAPBuffer(p, n * sizeof(T));
  }

  bool set_protection(T* const p, const std::size_t n, MMAPProtection protection) {
    return SetMMAPBufferProtection(p, n * sizeof(T), protection);
  }

private:
  MMAPAllocator& operator=(const MMAPAllocator&);
};

}  // namespace somnia