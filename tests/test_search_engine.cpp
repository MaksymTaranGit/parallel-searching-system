#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/hash_table.h"
#include "core/inverted_index.h"
#include "engine/search_engine.h"
#include "nlp/ollama_client.h"
#include "nlp/tokenizer.h"
#include "test_helpers.h"

namespace {

double compute_expected_tfidf(double weight, int term_freq, std::size_t df,
                              std::size_t total_docs) {
  const double tf = 1.0 + std::log(static_cast<double>(term_freq));
  const double idf =
      std::log(1.0 + static_cast<double>(total_docs) / static_cast<double>(df));
  const double raw = weight * tf * idf;
  return std::round(raw * 10000.0) / 10000.0;
}

bool is_valid_utf8(std::string_view bytes) {
  std::size_t i = 0;
  while (i < bytes.size()) {
    const auto b0 = static_cast<unsigned char>(bytes[i]);
    if (b0 <= 0x7FU) {
      ++i;
      continue;
    }

    std::size_t extra = 0;
    std::uint32_t cp = 0;
    std::uint32_t min_cp = 0;

    if ((b0 & 0xE0U) == 0xC0U) {
      extra = 1;
      cp = b0 & 0x1FU;
      min_cp = 0x80U;
    } else if ((b0 & 0xF0U) == 0xE0U) {
      extra = 2;
      cp = b0 & 0x0FU;
      min_cp = 0x800U;
    } else if ((b0 & 0xF8U) == 0xF0U) {
      extra = 3;
      cp = b0 & 0x07U;
      min_cp = 0x10000U;
    } else {
      return false;
    }

    if (i + extra >= bytes.size()) {
      return false;
    }
    for (std::size_t j = 1; j <= extra; ++j) {
      const auto cont = static_cast<unsigned char>(bytes[i + j]);
      if ((cont & 0xC0U) != 0x80U) {
        return false;
      }
      cp = (cp << 6) | (cont & 0x3FU);
    }

    if (cp < min_cp || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
      return false;
    }
    i += extra + 1;
  }
  return true;
}

class SearchEngineTest : public ::testing::Test {
 protected:
  void SetUp() override { temp_dir_.emplace(); }

  void TearDown() override { temp_dir_.reset(); }

  std::optional<test_util::TempDir> temp_dir_;
};

TEST_F(SearchEngineTest, BuildIndexFiltersExtensionsSkipsEmptyAndRebuildsCleanly) {
  temp_dir_->write_file("book1.txt", "parallel search algorithm");
  temp_dir_->write_file("nested/book2.TXT", "inverted index engine");
  temp_dir_->write_file("nested/empty.txt", "");
  temp_dir_->write_file("notes.md", "parallel search markdown ignored");
  temp_dir_->write_file("data.json", "{\"text\": \"parallel\"}");

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine(index, nullptr);

  // threads = 0 should clamp to 1
  const IndexResult res1 = engine.build_index(temp_dir_->path().string(), 0);
  EXPECT_EQ(res1.documents_indexed, 2U);
  EXPECT_EQ(res1.threads_used, 1U);

  const StatsResult stats = engine.get_stats();
  EXPECT_EQ(stats.documents, 2U);
  EXPECT_EQ(stats.threads_used, 1U);

  EXPECT_TRUE(engine.search("markdown").results.empty());
  EXPECT_EQ(engine.search("parallel").results.size(), 1U);
  EXPECT_EQ(engine.search("inverted").results.size(), 1U);

  // Non-existent path yields 0 documents
  const IndexResult missing_res =
      engine.build_index((temp_dir_->path() / "does_not_exist").string(), 2);
  EXPECT_EQ(missing_res.documents_indexed, 0U);
  EXPECT_EQ(engine.get_stats().documents, 0U);
}

TEST_F(SearchEngineTest, BuildIndexOneVsFourThreadsIsDeterministic) {
  for (int i = 1; i <= 12; ++i) {
    std::string content;
    for (int r = 0; r < i; ++r) {
      content += "quantum ";
    }
    if (i > 6) {
      for (int r = 0; r < i; ++r) {
        content += "photon ";
      }
    }
    content += "filler document " + std::to_string(i);
    const std::string rel =
        (i % 3 == 0) ? ("sub/doc_" + std::to_string(i) + ".txt")
                     : ("doc_" + std::to_string(i) + ".txt");
    temp_dir_->write_file(rel, content);
  }

  auto index1 = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine1(index1, nullptr);
  const IndexResult build1 = engine1.build_index(temp_dir_->path().string(), 1);

  auto index4 = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine4(index4, nullptr);
  const IndexResult build4 = engine4.build_index(temp_dir_->path().string(), 4);

  EXPECT_EQ(build1.documents_indexed, 12U);
  EXPECT_EQ(build4.documents_indexed, 12U);
  EXPECT_EQ(build1.threads_used, 1U);
  EXPECT_EQ(build4.threads_used, 4U);

  const SearchResult res1 = engine1.search("quantum photon", "keyword", 10);
  const SearchResult res4 = engine4.search("quantum photon", "keyword", 10);

  ASSERT_EQ(res1.results.size(), 10U);
  ASSERT_EQ(res4.results.size(), 10U);

  for (std::size_t i = 0; i < res1.results.size(); ++i) {
    EXPECT_EQ(res1.results[i].doc_id, res4.results[i].doc_id);
    EXPECT_DOUBLE_EQ(res1.results[i].score, res4.results[i].score);
    EXPECT_EQ(res1.results[i].snippet, res4.results[i].snippet);
  }
}

TEST_F(SearchEngineTest, TfIdfRankingTopKAndEmptyEdgeCases) {
  temp_dir_->write_file("high.txt", "nebula nebula nebula nebula galaxy");
  temp_dir_->write_file("medium.txt", "nebula nebula galaxy");
  temp_dir_->write_file("low.txt", "nebula orbit");
  temp_dir_->write_file("unrelated.txt", "ocean mountain forest");

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine(index, nullptr);

  // Empty index returns no results
  EXPECT_TRUE(engine.search("nebula").results.empty());

  ASSERT_EQ(engine.build_index(temp_dir_->path().string(), 2).documents_indexed, 4U);

  const SearchResult full = engine.search("nebula", "keyword", 10);
  ASSERT_EQ(full.results.size(), 3U);
  EXPECT_EQ(full.results[0].doc_id, "high.txt");
  EXPECT_EQ(full.results[1].doc_id, "medium.txt");
  EXPECT_EQ(full.results[2].doc_id, "low.txt");

  EXPECT_DOUBLE_EQ(full.results[0].score, compute_expected_tfidf(1.0, 4, 3, 4));
  EXPECT_DOUBLE_EQ(full.results[1].score, compute_expected_tfidf(1.0, 2, 3, 4));
  EXPECT_DOUBLE_EQ(full.results[2].score, compute_expected_tfidf(1.0, 1, 3, 4));

  // top_k truncation and top_k == 0
  const SearchResult top2 = engine.search("nebula", "keyword", 2);
  ASSERT_EQ(top2.results.size(), 2U);
  EXPECT_EQ(top2.results[0].doc_id, "high.txt");
  EXPECT_EQ(top2.results[1].doc_id, "medium.txt");

  EXPECT_TRUE(engine.search("nebula", "keyword", 0).results.empty());

  // Stop-words only, empty query, and absent terms
  EXPECT_TRUE(engine.search("").results.empty());
  EXPECT_TRUE(engine.search("the and is of").results.empty());
  EXPECT_TRUE(engine.search("supernova").results.empty());
}

TEST_F(SearchEngineTest, TieBreakerOrdersByAscendingDocId) {
  const auto p0 = temp_dir_->write_file("z_first.txt", "horizon signal");
  const auto p1 = temp_dir_->write_file("a_second.txt", "horizon signal");
  const auto p2 = temp_dir_->write_file("m_third.txt", "horizon signal");

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  Tokenizer tokenizer;

  const int id0 = index->register_doc(p0.string());
  index->add_document(id0, tokenizer.compute_frequencies("horizon signal"));
  const int id1 = index->register_doc(p1.string());
  index->add_document(id1, tokenizer.compute_frequencies("horizon signal"));
  const int id2 = index->register_doc(p2.string());
  index->add_document(id2, tokenizer.compute_frequencies("horizon signal"));

  SearchEngine engine(index, nullptr);
  const SearchResult res = engine.search("horizon", "keyword", 10);

  ASSERT_EQ(res.results.size(), 3U);
  EXPECT_DOUBLE_EQ(res.results[0].score, res.results[1].score);
  EXPECT_DOUBLE_EQ(res.results[1].score, res.results[2].score);
  EXPECT_EQ(res.results[0].doc_id, "z_first.txt");
  EXPECT_EQ(res.results[1].doc_id, "a_second.txt");
  EXPECT_EQ(res.results[2].doc_id, "m_third.txt");
}

TEST_F(SearchEngineTest, KeywordSearchDoesNotCallOllamaAndHealthReflectsOllama) {
  test_util::LocalMockHttpServer mock;
  std::atomic<int> generate_calls{0};
  mock.server().Get("/api/tags", [](const httplib::Request&, httplib::Response& res) {
    res.set_content("{\"models\":[]}", "application/json");
    res.status = 200;
  });
  mock.server().Post("/api/generate", [&](const httplib::Request&, httplib::Response& res) {
    generate_calls.fetch_add(1, std::memory_order_relaxed);
    res.set_content("{\"response\": \"{\\\"terms\\\": [\\\"alpha\\\"]}\"}",
                    "application/json");
    res.status = 200;
  });
  ASSERT_GT(mock.start(), 0);

  temp_dir_->write_file("doc.txt", "rocket propulsion");
  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  auto ollama = std::make_shared<OllamaClient>(mock.base_url(), "test-model");
  SearchEngine engine(index, ollama);
  engine.build_index(temp_dir_->path().string(), 1);

  EXPECT_TRUE(engine.check_health());
  EXPECT_FALSE(SearchEngine(index, nullptr).check_health());

  const SearchResult res = engine.search("rocket", "keyword", 5);
  EXPECT_EQ(res.results.size(), 1U);
  EXPECT_TRUE(res.expanded_terms.empty());
  EXPECT_EQ(generate_calls.load(std::memory_order_acquire), 0);
}

TEST_F(SearchEngineTest, ExpandedSearchTermWeightsDeduplicationAndStreamingCallbacks) {
  test_util::LocalMockHttpServer mock;
  mock.server().Post("/api/generate", [](const httplib::Request&, httplib::Response& res) {
    const nlohmann::json inner = {
        {"terms", {"car", "car engine", "fast engine", "fast-racing"}}};
    const nlohmann::json body = {{"response", inner.dump()}};
    res.set_content(body.dump(), "application/json");
    res.status = 200;
  });
  ASSERT_GT(mock.start(), 0);

  temp_dir_->write_file("orig.txt", "car");
  temp_dir_->write_file("multi.txt", "engine fast racing");
  temp_dir_->write_file("syn.txt", "engine");
  temp_dir_->write_file("filler.txt", "ocean mountain river");

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  auto ollama = std::make_shared<OllamaClient>(mock.base_url(), "test-model");
  SearchEngine engine(index, ollama);
  ASSERT_EQ(engine.build_index(temp_dir_->path().string(), 2).documents_indexed, 4U);

  // "car" appears in 1 doc (weight 1.0), "engine" in 2 docs (weight 0.2),
  // "fast" in 1 doc (weight 0.2), "racing" in 1 doc (weight 0.2).
  // Deduplication prevents "car" or "engine" from counting multiple times.
  const double expected_orig = compute_expected_tfidf(1.0, 1, 1, 4);
  const double expected_multi = std::round((
      0.2 * 1.0 * std::log(1.0 + 4.0 / 2.0) +
      0.2 * 1.0 * std::log(1.0 + 4.0 / 1.0) +
      0.2 * 1.0 * std::log(1.0 + 4.0 / 1.0)) * 10000.0) / 10000.0;
  const double expected_syn = compute_expected_tfidf(0.2, 1, 2, 4);

  const SearchResult search_res = engine.search("car", "expanded", 10);
  const std::vector<std::string> expected_expanded{
      "car", "car engine", "fast engine", "fast-racing"};
  EXPECT_EQ(search_res.expanded_terms, expected_expanded);

  ASSERT_EQ(search_res.results.size(), 3U);
  EXPECT_EQ(search_res.results[0].doc_id, "orig.txt");
  EXPECT_DOUBLE_EQ(search_res.results[0].score, expected_orig);
  EXPECT_EQ(search_res.results[1].doc_id, "multi.txt");
  EXPECT_DOUBLE_EQ(search_res.results[1].score, expected_multi);
  EXPECT_EQ(search_res.results[2].doc_id, "syn.txt");
  EXPECT_DOUBLE_EQ(search_res.results[2].score, expected_syn);

  // Verify execute_expanded_search callback order and payloads
  std::vector<std::string> stages;
  std::string cb_original;
  std::vector<std::string> cb_expanded;
  SearchResult cb_search_res;

  SearchStageCallbacks callbacks;
  callbacks.on_query_expansion = [&](const std::string& original,
                                     const std::vector<std::string>& expanded) {
    stages.push_back("query_expansion");
    cb_original = original;
    cb_expanded = expanded;
  };
  callbacks.on_keyword_search = [&](const SearchResult& res) {
    stages.push_back("keyword_search");
    cb_search_res = res;
  };
  callbacks.on_done = [&]() { stages.push_back("done"); };

  const SearchResult streamed = engine.execute_expanded_search("car", callbacks, 10);
  const std::vector<std::string> expected_stages{"query_expansion", "keyword_search", "done"};
  EXPECT_EQ(stages, expected_stages);
  EXPECT_EQ(cb_original, "car");
  EXPECT_EQ(cb_expanded, expected_expanded);
  ASSERT_EQ(cb_search_res.results.size(), streamed.results.size());
  ASSERT_EQ(streamed.results.size(), 3U);
  EXPECT_EQ(cb_search_res.results[0].doc_id, "orig.txt");
  EXPECT_EQ(streamed.results[0].doc_id, "orig.txt");

  // Empty callbacks and null OllamaClient must work without throwing
  SearchEngine no_ollama_engine(index, nullptr);
  const SearchResult no_ollama_res =
      no_ollama_engine.execute_expanded_search("car", SearchStageCallbacks{}, 10);
  EXPECT_TRUE(no_ollama_res.expanded_terms.empty());
  ASSERT_EQ(no_ollama_res.results.size(), 1U);
  EXPECT_EQ(no_ollama_res.results[0].doc_id, "orig.txt");
}

TEST_F(SearchEngineTest, SnippetsContextEllipsesAndWholeWordMatching) {
  // Short doc: no ellipses
  temp_dir_->write_file("short.txt", "target appears near start");

  // Long doc: substring "catalog" appears early, whole-word "cat" appears later (> 60 bytes in)
  const std::string prefix(90, 'a');
  const std::string suffix(220, 'b');
  temp_dir_->write_file("long.txt",
                        "catalog " + prefix + "\n\t  cat   is\r\nhere " + suffix);

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine(index, nullptr);
  engine.build_index(temp_dir_->path().string(), 1);

  const SearchResult short_res = engine.search("target", "keyword", 5);
  ASSERT_EQ(short_res.results.size(), 1U);
  EXPECT_EQ(short_res.results[0].snippet, "target appears near start");

  const SearchResult long_res = engine.search("cat", "keyword", 5);
  ASSERT_EQ(long_res.results.size(), 1U);
  const std::string& snippet = long_res.results[0].snippet;
  EXPECT_EQ(snippet.rfind("...", 0), 0U);
  ASSERT_GE(snippet.size(), 3U);
  EXPECT_EQ(snippet.substr(snippet.size() - 3), "...");
  EXPECT_NE(snippet.find("cat is here"), std::string::npos);
  EXPECT_EQ(snippet.find("catalog"), std::string::npos);
  EXPECT_EQ(snippet.find('\n'), std::string::npos);
  EXPECT_EQ(snippet.find('\t'), std::string::npos);
}

TEST_F(SearchEngineTest, SnippetsAlignUtf8BoundariesWithoutSplittingCodePoints) {
  // 4-byte emoji at start boundary: byte 0 is 'x', then 45 * 4 bytes = 180 bytes -> bytes [1..180].
  // " beacon " starts at 181, "beacon" is at 182.
  // start = 182 - 60 = 122. Since (122 - 1) % 4 == 1, byte 122 is inside a 4-byte UTF-8 char.
  std::string doc_4_3;
  doc_4_3.push_back('x');
  for (int i = 0; i < 45; ++i) {
    doc_4_3 += "\xF0\x9F\x9A\x80";
  }
  doc_4_3 += " beacon ";  // ends at byte 189
  // Aligned start becomes 125; end = 125 + 200 = 325.
  // 50 * 3-byte euro signs cover bytes [189..338].
  // At 325: (325 - 189) % 3 == 1 -> cuts inside a 3-byte char starting at 324.
  for (int i = 0; i < 50; ++i) {
    doc_4_3 += "\xE2\x82\xAC";
  }
  doc_4_3 += " tail";
  temp_dir_->write_file("utf8_4_3.txt", doc_4_3);

  // 2-byte Cyrillic across both boundaries: byte 0 is 'y', then 50 * 2 bytes = 100 bytes [1..100].
  // " lantern " -> "lantern" at byte 102, start = 102 - 60 = 42 -> (42 - 1) % 2 == 1 (continuation byte).
  // Aligned start = 43; end = 43 + 200 = 243 -> odd index in 2-byte stream is continuation byte,
  //Wait: 2-byte chars after " lantern " (9 bytes -> ends at 110): start at 110, so lead bytes are even (110, 112, ..., 242).
  // At end = 243: byte 242 is lead, byte 243 is excluded -> cuts right after 1st byte of 2-byte char!
  std::string doc_2;
  doc_2.push_back('y');
  for (int i = 0; i < 50; ++i) {
    doc_2 += "\xD0\xB0";
  }
  doc_2 += " lantern ";
  for (int i = 0; i < 80; ++i) {
    doc_2 += "\xD0\xB1";
  }
  doc_2 += " tail";
  temp_dir_->write_file("utf8_2.txt", doc_2);

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine(index, nullptr);
  engine.build_index(temp_dir_->path().string(), 1);

  const SearchResult r1 = engine.search("beacon", "keyword", 5);
  ASSERT_EQ(r1.results.size(), 1U);
  EXPECT_TRUE(is_valid_utf8(r1.results[0].snippet));
  EXPECT_NE(r1.results[0].snippet.find("beacon"), std::string::npos);

  const SearchResult r2 = engine.search("lantern", "keyword", 5);
  ASSERT_EQ(r2.results.size(), 1U);
  EXPECT_TRUE(is_valid_utf8(r2.results[0].snippet));
  EXPECT_NE(r2.results[0].snippet.find("lantern"), std::string::npos);
}

TEST_F(SearchEngineTest, SnippetFallsBackToFileHeadWhenMatchSpansChunkBoundary) {
  constexpr std::size_t chunk_size = 65536;
  const std::string header = "BeginMarker intro text ";
  std::string content = header;

  // Pad up to byte 65534 with space-separated "pad" so "quantum" spans [65534..65540]
  while (content.size() + 4 <= chunk_size - 2) {
    content += "pad ";
  }
  while (content.size() < chunk_size - 3) {
    content.push_back('x');
  }
  content.push_back(' ');
  ASSERT_EQ(content.size(), chunk_size - 2);
  content += "quantum trailing text after boundary.";

  temp_dir_->write_file("boundary.txt", content);

  auto index = std::make_shared<ThreadSafeInvertedIndex>();
  SearchEngine engine(index, nullptr);
  engine.build_index(temp_dir_->path().string(), 1);

  const SearchResult res = engine.search("quantum", "keyword", 5);
  ASSERT_EQ(res.results.size(), 1U);
  EXPECT_EQ(res.results[0].doc_id, "boundary.txt");
  EXPECT_EQ(res.results[0].snippet.rfind("BeginMarker intro text", 0), 0U);
}

}  // namespace
