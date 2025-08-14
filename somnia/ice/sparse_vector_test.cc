#include "somnia/ice/sparse_vector.h"
#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::ice;
using namespace somnia::ice::internal;

std::vector<std::uint64_t> ToVector(const SparseVector<std::uint64_t>& sparse_vector) {
  std::vector<std::uint64_t> vector;
  for (auto it = sparse_vector.begin(); it != sparse_vector.end(); ++it) {
    vector.emplace_back(*it);
  }
  return vector;
}

TEST(SparseVectorTest, Test) {
  SparseVector<std::uint64_t> sparse_vector;
  std::vector<std::uint64_t> vector;
  ASSERT_EQ(sparse_vector.begin(), sparse_vector.end());

  // Create a number of random vectors and assert the sparse vector iterates to the same as the
  // normal vector.
  for (std::size_t i = 0; i < 10000; i++) {
    // Build the vectors.
    std::size_t num_elements = NonRandomInteger(i, 0, 20);
    for (std::size_t j = 0; j < num_elements; j++) {
      std::uint64_t value = NonRandomInteger(10000 * i + j, 0, 4);
      vector.emplace_back(value);
      sparse_vector.emplace_back(value);
    }

    // Assert they are identical.
    ASSERT_EQ(ToVector(sparse_vector), vector);

    // And clear both.
    sparse_vector.clear();
    vector.clear();
    ASSERT_EQ(sparse_vector.begin(), sparse_vector.end());
  }
}
