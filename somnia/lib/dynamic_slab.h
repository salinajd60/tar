#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/result.h"
#include <algorithm>
#include <functional>

namespace somnia {

struct MallocDynamicSlabAllocator {
  template <typename T>
  Result<T*> TryAllocateUninitialised(std::size_t num_elements) {
    // Should always succeed.
    return std::allocator<T>{}.allocate(num_elements);
  }

  template <typename T>
  std::function<void(T*, std::size_t)> GetFreeFunction() {
    return [](T* data, std::size_t num_elements) {
      std::allocator<T>{}.deallocate(data, num_elements);
    };
  }
};

// A `DynamicSlab` is a container which is able to be "resized" to a dynamic size, or have a dynamic
// number of elements "assigned" to it. You cannot incrementally push to this container, you can
// only assign full spans.
//
// Crucially, it supports allocating the dynamic data on an arbitrary allocator passed into the add
// methods themselves, and will handle the free-ing of that data automatically, having type-erased
// the used allocator.
//
// This allows the same type to be assigned using standard malloc, but also be assigned using
// something like a slab allocator (this is used by the dynamic disruptors).
template <typename T>
struct DynamicSlab : Span<T> {
  DynamicSlab() = default;

  template <typename Allocator>
  DynamicSlab(Allocator&& allocator, Span<const T> data) {
    assign(std::forward<Allocator>(allocator), data);
  }

  // Copying a dynamic slab will use the malloc allocator and copy over the data.
  DynamicSlab(const DynamicSlab& other) {
    assign(MallocDynamicSlabAllocator(), other);
  }

  DynamicSlab& operator=(const DynamicSlab& other) {
    this->assign(MallocDynamicSlabAllocator(), other);
    return *this;
  }

  // Moving a dynamic slab will use the same allocation.
  DynamicSlab(DynamicSlab&& other) noexcept {
    *this = std::move(other);
  }

  DynamicSlab& operator=(DynamicSlab&& other) noexcept {
    // Destroy the existing array.
    DestroyArray();

    // Copy over the span.
    SetSpan(other);

    // Then move the allocated data.
    num_allocated_elements = other.num_allocated_elements;
    free_allocated_data = std::move(other.free_allocated_data);

    // And stop the other element destroying its data.
    other.num_allocated_elements = 0;
    other.free_allocated_data = nullptr;

    // And clear the other span.
    other.SetSpan(Span<T>());

    return *this;
  }

  ~DynamicSlab() {
    DestroyArray();
  }

  template <typename Allocator>
  void resize(Allocator&& allocator, std::size_t new_size) {
    if (new_size <= this->size()) {
      // We are shrinking. Destroy the elements we are removing, and resize the array we have
      // locally.
      for (std::size_t i = new_size; i < this->size(); i++) {
        this->operator[](i).~T();
      }

      SetSpan(Span<T>(this->data(), new_size));
      return;
    }

    // We are growing the size. Ensure we have enough allocated elements.
    EnsureAllocatedSpace(allocator, new_size);

    // And default construct the new elements.
    for (std::size_t i = this->size(); i < new_size; i++) {
      new (this->data() + i) T();
    }

    // And reset our base span.
    SetSpan(Span<T>(this->data(), new_size));
  }

  template <typename Allocator>
  void resize(Allocator&& allocator, std::size_t new_size, const T& fill_value) {
    if (new_size <= this->size()) {
      // We are shrinking. Destroy the elements we are removing, and resize the array we have
      // locally.
      for (std::size_t i = new_size; i < this->size(); i++) {
        this->operator[](i).~T();
      }

      SetSpan(Span<T>(this->data(), new_size));
      return;
    }

    // We are growing the size. Ensure we have enough allocated elements.
    EnsureAllocatedSpace(allocator, new_size);

    // And copy construct the new elements from the fill value.
    for (std::size_t i = this->size(); i < new_size; i++) {
      new (this->data() + i) T(fill_value);
    }

    // And reset our base span.
    SetSpan(Span<T>(this->data(), new_size));
  }

  template <typename Allocator, typename InputIterator>
  void assign(Allocator&& allocator, InputIterator begin, InputIterator end) {
    // Find the number of elements we are assigning.
    std::size_t new_size = std::distance(begin, end);

    if (new_size <= this->size()) {
      // We are shrinking. Destroy the elements we are removing.
      for (std::size_t i = new_size; i < this->size(); i++) {
        this->operator[](i).~T();
      }

      // And copy over what we are assigning.
      std::copy(begin, end, this->begin());

      // Then reset the span.
      SetSpan(Span<T>(this->data(), new_size));
      return;
    }

    // We are growing the size. Ensure we have enough allocated elements.
    EnsureAllocatedSpace(allocator, new_size);

    // And destruct what we have already.
    for (std::size_t i = 0; i < this->size(); i++) {
      this->operator[](i).~T();
    }

    // And then copy the new elements into the new unitialised array.
    std::uninitialized_copy(begin, end, this->data());

    // And reset our base span.
    SetSpan(Span<T>(this->data(), new_size));
  }

  template <typename Allocator, typename U>
  void assign(Allocator&& allocator, const U& other) {
    assign(allocator, other.begin(), other.end());
  }

  template <typename Allocator, typename U>
  void assign_move(Allocator&& allocator, U&& other) {
    assign(allocator, std::make_move_iterator(other.begin()), std::make_move_iterator(other.end()));
  }

  operator Span<T>() {
    return static_cast<Span<T>&>(*this);
  }

  Span<T> span() {
    return static_cast<Span<T>&>(*this);
  }

  Span<const T> span() const {
    return static_cast<const Span<const T>&>(*this);
  }

  bool operator==(const DynamicSlab& other) const {
    return this->size() == other.size() && std::equal(this->begin(), this->end(), other.begin());
  }

private:
  std::size_t num_allocated_elements = 0;
  std::function<void(T*, std::size_t)> free_allocated_data = nullptr;

  void SetSpan(Span<T> span) {
    static_cast<Span<T>&>(*this) = span;
  }

  template <typename Allocator>
  void EnsureAllocatedSpace(Allocator&& allocator, std::size_t required_elements) {
    if (required_elements <= num_allocated_elements) {
      // We already have enough allocated space.
      return;
    }

    // We need to allocate more space to fit the required number of elements.
    DEBUG_ASSERT(required_elements > num_allocated_elements);

    // Try to allocate with the provided allocator first, fall back to malloc if it fails.
    T* new_array = nullptr;
    std::function<void(T*, std::size_t)> new_free_function = nullptr;

    if (auto allocated_memory = allocator.template TryAllocateUninitialised<T>(required_elements)) {
      // Primary allocator succeeded.
      new_array = EXPECT_DEBUG(allocated_memory);
      new_free_function = allocator.template GetFreeFunction<T>();
    } else {
      // Primary allocator failed, fall back to malloc.
      new_array = EXPECT_DEBUG(
          MallocDynamicSlabAllocator().template TryAllocateUninitialised<T>(required_elements));
      new_free_function = MallocDynamicSlabAllocator().template GetFreeFunction<T>();
    }

    // Move existing elements to the new array.
    std::size_t current_size = this->size();
    DEBUG_ASSERT(current_size < required_elements);
    for (std::size_t i = 0; i < current_size; i++) {
      T& existing_element = this->operator[](i);
      new (new_array + i) T(std::move(existing_element));
    }

    // Clean up the old array.
    DestroyArray();

    // Update our allocation tracking.
    num_allocated_elements = required_elements;
    free_allocated_data = new_free_function;

    // Update our span to point to the new array with the same logical size.
    SetSpan(Span<T>(new_array, current_size));
  }

  void DestroyArray() {
    // Destroy the elements.
    for (std::size_t i = 0; i < this->size(); i++) {
      this->operator[](i).~T();
    }

    // Then free the array, if it had been allocated.
    if (num_allocated_elements > 0) {
      if (!free_allocated_data) {
        // The allocator that allocated the old data does not need to be freed.
      } else {
        free_allocated_data(this->data(), num_allocated_elements);
      }
      num_allocated_elements = 0;
    }
  }
};

}  // namespace somnia