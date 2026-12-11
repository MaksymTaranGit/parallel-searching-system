#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "core/hash.h"
#include "core/hash_table.h"
#include "core/posting.h"

namespace {

TEST(HashStringTest, DeterministicAndSensitiveToChanges) {
  const std::uint64_t h1 = hash_string("parallel");
  const std::uint64_t h2 = hash_string("parallel");
  EXPECT_EQ(h1, h2);

  EXPECT_NE(hash_string("cat"), hash_string("car"));
  EXPECT_NE(hash_string("cat"), hash_string("cats"));
  EXPECT_NE(hash_string("cat"), hash_string("Cat"));
  EXPECT_NE(hash_string("a"), hash_string("b"));

  const std::uint64_t empty1 = hash_string("");
  const std::uint64_t empty2 = hash_string("");
  EXPECT_EQ(empty1, empty2);
  EXPECT_NE(empty1, 0ULL);
}

TEST(HashTableIntTest, InitialStateAndCapacityRounding) {
  HashTable<int> default_table;
  EXPECT_TRUE(default_table.empty());
  EXPECT_EQ(default_table.size(), 0U);
  EXPECT_EQ(default_table.capacity(), 64U);

  EXPECT_EQ(HashTable<int>(0).capacity(), 16U);
  EXPECT_EQ(HashTable<int>(1).capacity(), 16U);
  EXPECT_EQ(HashTable<int>(16).capacity(), 16U);
  EXPECT_EQ(HashTable<int>(17).capacity(), 32U);
  EXPECT_EQ(HashTable<int>(65).capacity(), 128U);
}

TEST(HashTableIntTest, FindVsGetOrInsertBothOverloads) {
  HashTable<int> table(16);

  EXPECT_EQ(table.find("alpha"), nullptr);
  EXPECT_EQ(table.find("alpha", hash_string("alpha")), nullptr);
  EXPECT_EQ(table.size(), 0U);
  EXPECT_TRUE(table.empty());

  // Implicit-hash overload
  int& v_alpha = table.get_or_insert("alpha");
  EXPECT_EQ(v_alpha, 0);
  v_alpha = 42;
  EXPECT_EQ(table.size(), 1U);
  EXPECT_FALSE(table.empty());

  const int* found_implicit = table.find("alpha");
  ASSERT_NE(found_implicit, nullptr);
  EXPECT_EQ(*found_implicit, 42);

  const int* found_explicit = table.find("alpha", hash_string("alpha"));
  ASSERT_NE(found_explicit, nullptr);
  EXPECT_EQ(*found_explicit, 42);

  // Repeat insert must reuse the existing slot
  int& v_alpha_again = table.get_or_insert("alpha", hash_string("alpha"));
  EXPECT_EQ(v_alpha_again, 42);
  v_alpha_again += 8;
  EXPECT_EQ(table.size(), 1U);
  ASSERT_NE(table.find("alpha"), nullptr);
  EXPECT_EQ(*table.find("alpha"), 50);

  // Explicit-hash insert readable via implicit-hash find
  const std::uint64_t beta_hash = hash_string("beta");
  table.get_or_insert("beta", beta_hash) = 99;
  EXPECT_EQ(table.size(), 2U);
  ASSERT_NE(table.find("beta"), nullptr);
  EXPECT_EQ(*table.find("beta"), 99);
}

TEST(HashTableIntTest, LinearProbingSameHashAndSlotWrapAround) {
  HashTable<int> table(16);

  // Exact same hash across multiple distinct keys -> linear probing
  constexpr std::uint64_t identical_hash = 0x123456789ABCDEF0ULL;
  table.get_or_insert("k1", identical_hash) = 1;
  table.get_or_insert("k2", identical_hash) = 2;
  table.get_or_insert("k3", identical_hash) = 3;

  EXPECT_EQ(table.size(), 3U);
  ASSERT_NE(table.find("k1", identical_hash), nullptr);
  ASSERT_NE(table.find("k2", identical_hash), nullptr);
  ASSERT_NE(table.find("k3", identical_hash), nullptr);
  EXPECT_EQ(*table.find("k1", identical_hash), 1);
  EXPECT_EQ(*table.find("k2", identical_hash), 2);
  EXPECT_EQ(*table.find("k3", identical_hash), 3);
  EXPECT_EQ(table.find("k_missing", identical_hash), nullptr);

  // Distinct hashes landing on the last slot (15) to verify wrap-around probing
  const std::uint64_t h_last_1 = 15ULL;
  const std::uint64_t h_last_2 = 15ULL + 16ULL;
  const std::uint64_t h_last_3 = 15ULL + 32ULL;
  table.get_or_insert("wrap_a", h_last_1) = 101;
  table.get_or_insert("wrap_b", h_last_2) = 102;
  table.get_or_insert("wrap_c", h_last_3) = 103;

  ASSERT_NE(table.find("wrap_a", h_last_1), nullptr);
  ASSERT_NE(table.find("wrap_b", h_last_2), nullptr);
  ASSERT_NE(table.find("wrap_c", h_last_3), nullptr);
  EXPECT_EQ(*table.find("wrap_a", h_last_1), 101);
  EXPECT_EQ(*table.find("wrap_b", h_last_2), 102);
  EXPECT_EQ(*table.find("wrap_c", h_last_3), 103);
  EXPECT_EQ(table.find("wrap_missing", h_last_1), nullptr);
}

TEST(HashTableIntTest, RehashAtLoadFactorPointSevenAndBulkInsert) {
  HashTable<int> table(16);

  // 11 * 10 = 110 <= 16 * 7 = 112 -> stays at capacity 16
  for (int i = 0; i < 11; ++i) {
    table.get_or_insert("item_" + std::to_string(i)) = i;
  }
  EXPECT_EQ(table.size(), 11U);
  EXPECT_EQ(table.capacity(), 16U);

  // 12th element: (11 + 1) * 10 = 120 > 112 -> triggers rehash to 32
  table.get_or_insert("item_11") = 11;
  EXPECT_EQ(table.size(), 12U);
  EXPECT_EQ(table.capacity(), 32U);

  // Insert up to 2000 elements across multiple rehashes
  for (int i = 12; i < 2000; ++i) {
    table.get_or_insert("item_" + std::to_string(i)) = i * 3;
  }
  EXPECT_EQ(table.size(), 2000U);
  EXPECT_GE(table.capacity(), 2000U);

  for (int i = 0; i < 2000; ++i) {
    const int expected = (i < 12) ? i : i * 3;
    const int* val = table.find("item_" + std::to_string(i));
    ASSERT_NE(val, nullptr) << "Missing key at i=" << i;
    EXPECT_EQ(*val, expected);
  }
}

TEST(HashTableIntTest, RehashPreservesCollidingKeys) {
  HashTable<int> table(16);
  constexpr std::uint64_t shared_hash = 0xDEADBEEFCAFEBABEULL;

  for (int i = 0; i < 50; ++i) {
    table.get_or_insert("colliding_" + std::to_string(i), shared_hash) = i + 10;
  }

  EXPECT_EQ(table.size(), 50U);
  EXPECT_GT(table.capacity(), 16U);

  for (int i = 0; i < 50; ++i) {
    const int* val = table.find("colliding_" + std::to_string(i), shared_hash);
    ASSERT_NE(val, nullptr);
    EXPECT_EQ(*val, i + 10);
  }
}

TEST(HashTableIntTest, ClearResetsSizeAndCapacity) {
  HashTable<int> table(16);
  for (int i = 0; i < 100; ++i) {
    table.get_or_insert("k_" + std::to_string(i)) = i;
  }
  ASSERT_GT(table.capacity(), 16U);
  ASSERT_EQ(table.size(), 100U);

  table.clear();
  EXPECT_TRUE(table.empty());
  EXPECT_EQ(table.size(), 0U);
  EXPECT_EQ(table.capacity(), 16U);
  EXPECT_EQ(table.find("k_0"), nullptr);
  EXPECT_EQ(table.find("k_99"), nullptr);

  table.get_or_insert("fresh") = 777;
  EXPECT_EQ(table.size(), 1U);
  ASSERT_NE(table.find("fresh"), nullptr);
  EXPECT_EQ(*table.find("fresh"), 777);
}

TEST(HashTablePostingsTest, InsertFindRehashAndClear) {
  HashTable<std::vector<Posting>> table(16);

  EXPECT_EQ(table.find("engine"), nullptr);
  EXPECT_EQ(table.find("engine", hash_string("engine")), nullptr);

  const std::uint64_t h_engine = hash_string("engine");
  auto& postings_engine = table.get_or_insert("engine", h_engine);
  EXPECT_TRUE(postings_engine.empty());
  postings_engine.push_back(Posting{1, 3});
  postings_engine.push_back(Posting{4, 7});

  table.get_or_insert("search").push_back(Posting{2, 5});

  const auto* found_engine = table.find("engine");
  ASSERT_NE(found_engine, nullptr);
  ASSERT_EQ(found_engine->size(), 2U);
  EXPECT_EQ((*found_engine)[0].doc_id, 1);
  EXPECT_EQ((*found_engine)[0].term_freq, 3);
  EXPECT_EQ((*found_engine)[1].doc_id, 4);
  EXPECT_EQ((*found_engine)[1].term_freq, 7);

  const auto* found_search = table.find("search", hash_string("search"));
  ASSERT_NE(found_search, nullptr);
  ASSERT_EQ(found_search->size(), 1U);
  EXPECT_EQ((*found_search)[0].doc_id, 2);
  EXPECT_EQ((*found_search)[0].term_freq, 5);

  for (int i = 0; i < 500; ++i) {
    const std::string term = "term_" + std::to_string(i);
    auto& vec = table.get_or_insert(term, hash_string(term));
    vec.push_back(Posting{i, i + 1});
    vec.push_back(Posting{i + 1000, i + 2});
  }

  EXPECT_EQ(table.size(), 502U);
  EXPECT_GT(table.capacity(), 502U);

  for (int i = 0; i < 500; ++i) {
    const std::string term = "term_" + std::to_string(i);
    const auto* vec = table.find(term, hash_string(term));
    ASSERT_NE(vec, nullptr);
    ASSERT_EQ(vec->size(), 2U);
    EXPECT_EQ((*vec)[0].doc_id, i);
    EXPECT_EQ((*vec)[0].term_freq, i + 1);
    EXPECT_EQ((*vec)[1].doc_id, i + 1000);
    EXPECT_EQ((*vec)[1].term_freq, i + 2);
  }

  table.clear();
  EXPECT_TRUE(table.empty());
  EXPECT_EQ(table.size(), 0U);
  EXPECT_EQ(table.capacity(), 16U);
  EXPECT_EQ(table.find("engine", h_engine), nullptr);
}

}  // namespace
