#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/smash/smash.h"

namespace somnia::ice::internal {

// This is a vector type which is heavily optimised for the majority of elements being the default
// value of T. It will store only the sparse non-default elements.
template <typename T>
struct SparseVector {
  struct Iterator {
    Iterator& operator++() {
      // Increment in this element group.
      index_in_current_element_group++;

      // See if we need to move past the end of the current element group.
      DEBUG_ASSERT(element_group_index < list.element_groups.size());
      const ElementGroup& element_group = list.element_groups[element_group_index];
      if (index_in_current_element_group >= element_group.NumElements()) {
        // Move to the next element group.
        element_group_index++;
        index_in_current_element_group = 0;
      }

      return *this;
    }

    bool operator==(const Iterator& other) const {
      return element_group_index == other.element_group_index &&
          index_in_current_element_group == other.index_in_current_element_group;
    }

    bool operator!=(const Iterator& other) const {
      return element_group_index != other.element_group_index ||
          index_in_current_element_group != other.index_in_current_element_group;
    }

    T operator*() const {
      DEBUG_ASSERT(element_group_index < list.element_groups.size());
      const ElementGroup& element_group = list.element_groups[element_group_index];
      DEBUG_ASSERT(index_in_current_element_group < element_group.NumElements());
      if (index_in_current_element_group < element_group.num_default_elements) {
        // This is one of the default elements.
        return T{};
      } else {
        // This is the non-default element.
        DEBUG_ASSERT(element_group.non_default_element);
        return *element_group.non_default_element;
      }
    }

  private:
    friend struct SparseVector;

    const SparseVector& list;
    std::uint64_t element_group_index = 0;
    std::uint64_t index_in_current_element_group = 0;

    Iterator(const SparseVector& list) : list{list} {}
  };

  SparseVector() {
    // We always start with one empty element group.
    element_groups.emplace_back();
  }

  void push_back(T element) {
    if (UNLIKELY(element != T{})) {
      // This is a non-default element. Add to the last element group.
      DEBUG_ASSERT(!element_groups.empty());
      DEBUG_ASSERT(!element_groups.back().non_default_element);
      element_groups.back().non_default_element = element;

      // Then start a new element group.
      element_groups.emplace_back();
    } else {
      // This is an empty element. Add to the last element group.
      DEBUG_ASSERT(!element_groups.empty());
      DEBUG_ASSERT(!element_groups.back().non_default_element);
      element_groups.back().num_default_elements++;
    }
  }

  template <typename... Args>
  void emplace_back(Args&&... args) {
    push_back(T(std::forward<Args>(args)...));
  }

  void clear() {
    element_groups.clear();
    element_groups.emplace_back();
  }

  Iterator begin() const {
    return Iterator{*this};
  }

  Iterator end() const {
    Iterator iterator{*this};
    iterator.element_group_index = element_groups.size();
    iterator.index_in_current_element_group = 0;
    // Move the end iterator back to the first empty element group.
    while (iterator.element_group_index > 0 &&
           element_groups[iterator.element_group_index - 1].NumElements() == 0) {
      iterator.element_group_index--;
    }
    return iterator;
  }

  auto CollectProperties() const {
    return smash::Properties(element_groups);
  }

private:
  // An element group consists of N empty elements, then potentially one non-empty element.
  struct ElementGroup {
    std::uint64_t num_default_elements = 0;
    Optional<T> non_default_element;

    std::size_t NumElements() const {
      return num_default_elements + (non_default_element ? 1 : 0);
    }

    auto CollectProperties() const {
      return smash::Properties(num_default_elements, non_default_element);
    }
  };

  std::vector<ElementGroup> element_groups;
};

}  // namespace somnia::ice::internal