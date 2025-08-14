#include "somnia/disruptor/disruptor_ring_buffer.h"
#include "somnia/lib/mmap_buffer.h"
#include <fcntl.h>
#include <linux/memfd.h>
#include <linux/mman.h>
#include <sys/mman.h>

namespace somnia::disruptor {

void* AllocateRingBufferMemory(std::size_t capacity_bytes, int& output_fd) {
  // Allocate a mmap buffer for 2 * capacity, to reserve the virtual address space.
  bool used_huge_pages;
  std::uint8_t* data_pointer = static_cast<std::uint8_t*>(
      AllocateMMAPBuffer(std::nullopt, capacity_bytes * 2, MMAPProtection::kNoAccess,
                         MMAPFlags::kNone, std::nullopt, used_huge_pages));

  // Create a memfd file.
  output_fd = CreateNamedMemfdFile("disruptor_ring_buffer", capacity_bytes, used_huge_pages);

  // Then mmap the first region of address space to our backing memory.
  std::uint8_t* first_buffer = static_cast<std::uint8_t*>(
      AllocateMMAPBuffer(data_pointer, capacity_bytes, MMAPProtection::kWritable,
                         MMAPFlags::kShared | MMAPFlags::kFixed, output_fd, used_huge_pages));
  RELEASE_ASSERT(first_buffer == data_pointer);

  // Then mmap the second region of address space to our backing memory.
  std::uint8_t* second_buffer = static_cast<std::uint8_t*>(
      AllocateMMAPBuffer(data_pointer + capacity_bytes, capacity_bytes, MMAPProtection::kWritable,
                         MMAPFlags::kShared | MMAPFlags::kFixed, output_fd, used_huge_pages));
  RELEASE_ASSERT(second_buffer == data_pointer + capacity_bytes);

  // Write a one into every allocated page, to force it to use up RAM immediately. Run the page
  // faults over many threads.
  std::vector<std::thread> workers;
  std::size_t num_pages = capacity_bytes / 4096;
  std::size_t num_workers = std::thread::hardware_concurrency();
  std::size_t num_pages_per_worker = IntCeilDiv(num_pages, num_workers);
  for (std::size_t worker = 0; worker < num_workers; worker++) {
    workers.emplace_back([=]() {
      for (std::size_t page_index = worker * num_pages_per_worker;
           page_index < num_pages && page_index < (worker + 1) * num_pages_per_worker;
           page_index++) {
        *(reinterpret_cast<std::uint8_t*>(data_pointer) + page_index * 4096) = 1;
      }
    });
  }
  for (auto& worker : workers) {
    worker.join();
  }

  return data_pointer;
}

void FreeRingBufferMemory(void* pointer, std::size_t capacity_bytes, int fd) {
  // Free the mmap regions.
  FreeMMAPBuffer(pointer, capacity_bytes * 2);

  // And close the backing file.
  FreeNamedMemfdFile(fd);
}

}  // namespace somnia::disruptor