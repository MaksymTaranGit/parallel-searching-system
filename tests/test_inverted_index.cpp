#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <future>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/hash.h"
#include "core/hash_table.h"
#include "core/index_shard.h"
#include "core/inverted_index.h"

namespace {

TEST(IndexShardTest, AddTermAddBatchClearAndUniqueCount) {
  IndexShard shard(16);
  EXPECT_EQ(shard.unique_term_count(), 0U);

  const std::uint64_t h_alpha = hash_string("alpha");
  const std::uint64_t h_beta = hash_string("beta");
  const std::uint64_t h_gamma = hash_string("gamma");

  shard.add_term("alpha", h_alpha, 0, 2);
  EXPECT_EQ(shard.unique_term_count(), 1U);

  // Empty batch should be a no-op
  shard.add_batch(1, {});
  EXPECT_EQ(shard.unique_term_count(), 1U);

  std::vector<ShardInsertItem> batch{
      {"alpha", h_alpha, 5},
      {"beta", h_beta, 3},
      {"gamma", h_gamma, 1},
  };
  shard.add_batch(1, batch);
  EXPECT_EQ(shard.unique_term_count(), 3U);

  const std::vector<Posting> alpha_postings = shard.get_postings("alpha", h_alpha);
  ASSERT_EQ(alpha_postings.size(), 2U);
  EXPECT_EQ(alpha_postings[0].doc_id, 0);
  EXPECT_EQ(alpha_postings[0].term_freq, 2);
  EXPECT_EQ(alpha_postings[1].doc_id, 1);
  EXPECT_EQ(alpha_postings[1].term_freq, 5);

  const std::vector<Posting> beta_postings = shard.get_postings("beta", h_beta);
  ASSERT_EQ(beta_postings.size(), 1U);
  EXPECT_EQ(beta_postings[0].doc_id, 1);
  EXPECT_EQ(beta_postings[0].term_freq, 3);

  EXPECT_TRUE(shard.get_postings("missing", hash_string("missing")).empty());

  shard.clear();
  EXPECT_EQ(shard.unique_term_count(), 0U);
  EXPECT_TRUE(shard.get_postings("alpha", h_alpha).empty());
}

TEST(InvertedIndexTest, ShardCountNormalizationAndDocRegistry) {
  EXPECT_EQ(ThreadSafeInvertedIndex().shard_count(), 64U);
  EXPECT_EQ(ThreadSafeInvertedIndex(0).shard_count(), 1U);
  EXPECT_EQ(ThreadSafeInvertedIndex(1).shard_count(), 1U);
  EXPECT_EQ(ThreadSafeInvertedIndex(3).shard_count(), 4U);
  EXPECT_EQ(ThreadSafeInvertedIndex(64).shard_count(), 64U);
  EXPECT_EQ(ThreadSafeInvertedIndex(5000).shard_count(), 4096U);

  ThreadSafeInvertedIndex index;
  EXPECT_EQ(index.get_document_count(), 0U);
  EXPECT_EQ(index.get_doc_path(-1), "");
  EXPECT_EQ(index.get_doc_path(0), "");

  const int id0 = index.register_doc("/tmp/doc0.txt");
  const int id1 = index.register_doc("/tmp/doc1.txt");
  const int id2 = index.register_doc("/tmp/doc2.txt");

  EXPECT_EQ(id0, 0);
  EXPECT_EQ(id1, 1);
  EXPECT_EQ(id2, 2);
  EXPECT_EQ(index.get_document_count(), 3U);

  EXPECT_EQ(index.get_doc_path(0), "/tmp/doc0.txt");
  EXPECT_EQ(index.get_doc_path(1), "/tmp/doc1.txt");
  EXPECT_EQ(index.get_doc_path(2), "/tmp/doc2.txt");
  EXPECT_EQ(index.get_doc_path(-1), "");
  EXPECT_EQ(index.get_doc_path(3), "");
}

TEST(InvertedIndexTest, AddDocumentSearchTermAndClear) {
  ThreadSafeInvertedIndex index(64);

  const int doc0 = index.register_doc("a.txt");
  const int doc1 = index.register_doc("b.txt");

  // Empty tf_table is a no-op
  HashTable<int> empty_tf;
  index.add_document(doc0, empty_tf);
  EXPECT_EQ(index.get_unique_term_count(), 0U);

  HashTable<int> tf0;
  tf0.get_or_insert("parallel") = 4;
  tf0.get_or_insert("search") = 1;
  index.add_document(doc0, tf0);

  HashTable<int> tf1;
  tf1.get_or_insert("parallel") = 2;
  tf1.get_or_insert("index") = 7;
  index.add_document(doc1, tf1);

  EXPECT_EQ(index.get_unique_term_count(), 3U);
  EXPECT_TRUE(index.search_term("").empty());
  EXPECT_TRUE(index.search_term("nonexistent").empty());

  const std::vector<Posting> parallel_postings = index.search_term("parallel");
  ASSERT_EQ(parallel_postings.size(), 2U);
  EXPECT_EQ(parallel_postings[0].doc_id, doc0);
  EXPECT_EQ(parallel_postings[0].term_freq, 4);
  EXPECT_EQ(parallel_postings[1].doc_id, doc1);
  EXPECT_EQ(parallel_postings[1].term_freq, 2);

  index.clear();
  EXPECT_EQ(index.get_document_count(), 0U);
  EXPECT_EQ(index.get_unique_term_count(), 0U);
  EXPECT_EQ(index.get_doc_path(doc0), "");
  EXPECT_TRUE(index.search_term("parallel").empty());
  EXPECT_EQ(index.register_doc("after_clear.txt"), 0);
}

TEST(InvertedIndexTest, SingleShardEdgeCase) {
  ThreadSafeInvertedIndex index(1);
  EXPECT_EQ(index.shard_count(), 1U);

  const int doc_id = index.register_doc("single_shard.txt");
  HashTable<int> tf;
  tf.get_or_insert("alpha") = 3;
  tf.get_or_insert("omega") = 5;
  index.add_document(doc_id, tf);

  EXPECT_EQ(index.get_unique_term_count(), 2U);
  const auto postings = index.search_term("omega");
  ASSERT_EQ(postings.size(), 1U);
  EXPECT_EQ(postings[0].doc_id, doc_id);
  EXPECT_EQ(postings[0].term_freq, 5);
}

TEST(InvertedIndexTest, ConcurrentWritersAndReadersAcross64Shards) {
  ThreadSafeInvertedIndex index(64);
  constexpr int num_writers = 8;
  constexpr int docs_per_writer = 40;
  constexpr int total_docs = num_writers * docs_per_writer;

  std::promise<void> start_promise;
  std::shared_future<void> start_gate = start_promise.get_future().share();

  std::atomic<bool> writers_done{false};
  std::atomic<bool> reader_saw_invalid_posting{false};

  std::vector<std::thread> readers;
  readers.reserve(2);
  for (int r = 0; r < 2; ++r) {
    readers.emplace_back([&]() {
      start_gate.wait();
      while (!writers_done.load(std::memory_order_acquire)) {
        const auto doc_count = index.get_document_count();
        const auto term_count = index.get_unique_term_count();
        (void)doc_count;
        (void)term_count;

        for (const Posting& p : index.search_term("shared_common")) {
          if (p.doc_id < 0 || p.term_freq <= 0) {
            reader_saw_invalid_posting.store(true, std::memory_order_relaxed);
          }
        }
      }
    });
  }

  std::vector<std::thread> writers;
  writers.reserve(num_writers);
  for (int w = 0; w < num_writers; ++w) {
    writers.emplace_back([&, w]() {
      start_gate.wait();
      for (int d = 0; d < docs_per_writer; ++d) {
        const int encoded_id = w * 100 + d;
        const std::string path = "writer_" + std::to_string(w) + "_doc_" + std::to_string(d) + ".txt";
        const int doc_id = index.register_doc(path);

        HashTable<int> tf;
        tf.get_or_insert("shared_common") = encoded_id + 1;
        tf.get_or_insert("writer_term_" + std::to_string(w)) = d + 1;
        tf.get_or_insert("unique_term_" + std::to_string(w) + "_" + std::to_string(d)) = 1;
        index.add_document(doc_id, tf);
      }
    });
  }

  start_promise.set_value();
  for (auto& w : writers) {
    w.join();
  }
  writers_done.store(true, std::memory_order_release);
  for (auto& r : readers) {
    r.join();
  }

  EXPECT_FALSE(reader_saw_invalid_posting.load(std::memory_order_acquire));
  ASSERT_EQ(index.get_document_count(), static_cast<std::size_t>(total_docs));
  // 1 shared term + num_writers writer-level terms + total_docs unique terms
  EXPECT_EQ(index.get_unique_term_count(),
            static_cast<std::size_t>(1 + num_writers + total_docs));

  // Verify every registered path is unique and matches expected doc_id -> expected freq mapping
  std::unordered_map<int, int> expected_shared_freq_by_doc_id;
  std::unordered_set<std::string> seen_paths;
  for (int doc_id = 0; doc_id < total_docs; ++doc_id) {
    const std::string path = index.get_doc_path(doc_id);
    ASSERT_FALSE(path.empty());
    EXPECT_TRUE(seen_paths.insert(path).second);

    const std::size_t w_pos = path.find("writer_") + 7;
    const std::size_t d_pos = path.find("_doc_") + 5;
    const int w = std::stoi(path.substr(w_pos, path.find('_', w_pos) - w_pos));
    const int d = std::stoi(path.substr(d_pos, path.find('.', d_pos) - d_pos));
    expected_shared_freq_by_doc_id[doc_id] = w * 100 + d + 1;
  }
  EXPECT_EQ(seen_paths.size(), static_cast<std::size_t>(total_docs));

  const std::vector<Posting> shared_postings = index.search_term("shared_common");
  ASSERT_EQ(shared_postings.size(), static_cast<std::size_t>(total_docs));

  std::unordered_set<int> seen_doc_ids;
  for (const Posting& p : shared_postings) {
    EXPECT_TRUE(seen_doc_ids.insert(p.doc_id).second);
    ASSERT_NE(expected_shared_freq_by_doc_id.find(p.doc_id), expected_shared_freq_by_doc_id.end());
    EXPECT_EQ(p.term_freq, expected_shared_freq_by_doc_id[p.doc_id]);
  }

  // Verify every unique term across all shards is intact
  for (int w = 0; w < num_writers; ++w) {
    const auto w_postings = index.search_term("writer_term_" + std::to_string(w));
    EXPECT_EQ(w_postings.size(), static_cast<std::size_t>(docs_per_writer));

    for (int d = 0; d < docs_per_writer; ++d) {
      const auto u_postings =
          index.search_term("unique_term_" + std::to_string(w) + "_" + std::to_string(d));
      ASSERT_EQ(u_postings.size(), 1U);
      EXPECT_EQ(u_postings[0].term_freq, 1);
    }
  }
}

}  // namespace
