#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "nlp/ollama_client.h"
#include "test_helpers.h"

namespace {

TEST(OllamaClientTest, UnavailablePortGracefulDegradation) {
  const int unused_port = test_util::reserve_unused_local_port();
  ASSERT_GT(unused_port, 0);

  OllamaClient client("http://127.0.0.1:" + std::to_string(unused_port), "qwen2.5:0.5b");

  bool healthy = true;
  EXPECT_NO_THROW({ healthy = client.ping(); });
  EXPECT_FALSE(healthy);

  std::vector<std::string> terms{"sentinel"};
  EXPECT_NO_THROW({ terms = client.expand_query("fast car"); });
  EXPECT_TRUE(terms.empty());
}

TEST(OllamaClientTest, EmptyQuerySkipsServerCall) {
  test_util::LocalMockHttpServer mock;
  std::atomic<int> post_count{0};
  mock.server().Post("/api/generate", [&](const httplib::Request&, httplib::Response& res) {
    post_count.fetch_add(1, std::memory_order_relaxed);
    res.status = 200;
    res.set_content("{\"response\": \"{\\\"terms\\\": [\\\"alpha\\\"]}\"}", "application/json");
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "test-model");
  EXPECT_TRUE(client.expand_query("").empty());
  EXPECT_EQ(post_count.load(std::memory_order_acquire), 0);
}

TEST(OllamaClientTest, PingHandlesOkAndServerError) {
  test_util::LocalMockHttpServer mock;
  std::atomic<int> status_to_return{200};
  mock.server().Get("/api/tags", [&](const httplib::Request&, httplib::Response& res) {
    res.status = status_to_return.load(std::memory_order_acquire);
    res.set_content("{\"models\":[]}", "application/json");
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "test-model");
  EXPECT_TRUE(client.ping());

  status_to_return.store(500, std::memory_order_release);
  EXPECT_FALSE(client.ping());
}

TEST(OllamaClientTest, ExpandQuerySendsExpectedPayloadAndParsesValidResponse) {
  test_util::LocalMockHttpServer mock;
  nlohmann::json captured_request;

  mock.server().Post("/api/generate", [&](const httplib::Request& req, httplib::Response& res) {
    captured_request = nlohmann::json::parse(req.body, nullptr, false);
    const nlohmann::json inner = {{"terms", {"vehicle", "automobile", "speed"}}};
    const nlohmann::json body = {{"response", inner.dump()}};
    res.set_content(body.dump(), "application/json");
    res.status = 200;
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "custom-model");
  const std::vector<std::string> terms = client.expand_query("fast car");

  const std::vector<std::string> expected{"vehicle", "automobile", "speed"};
  EXPECT_EQ(terms, expected);

  ASSERT_TRUE(captured_request.is_object());
  EXPECT_EQ(captured_request.value("model", ""), "custom-model");
  EXPECT_EQ(captured_request.value("stream", true), false);
  EXPECT_EQ(captured_request.value("format", ""), "json");
  EXPECT_NE(captured_request.value("prompt", "").find("fast car"), std::string::npos);
}

TEST(OllamaClientTest, ParsesAllInnerResponseFormatsAndSanitizesTerms) {
  test_util::LocalMockHttpServer mock;
  std::string next_inner_response;

  mock.server().Post("/api/generate", [&](const httplib::Request&, httplib::Response& res) {
    const nlohmann::json body = {{"response", next_inner_response}};
    res.set_content(body.dump(), "application/json");
    res.status = 200;
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "test-model");

  // 1. Top-level JSON array
  next_inner_response = R"(["alpha", "beta"])";
  EXPECT_EQ(client.expand_query("q"), (std::vector<std::string>{"alpha", "beta"}));

  // 2. JSON object with arbitrary array key
  next_inner_response = R"({"synonyms": ["gamma", "delta"]})";
  EXPECT_EQ(client.expand_query("q"), (std::vector<std::string>{"gamma", "delta"}));

  // 3. Valid JSON with empty array or no array does not fall back to text parsing keys
  next_inner_response = R"({"terms": []})";
  EXPECT_TRUE(client.expand_query("q").empty());
  next_inner_response = R"({"note": "alpha, beta"})";
  EXPECT_TRUE(client.expand_query("q").empty());

  // 4. Filtering: non-strings, punctuation trim, lowercasing, hyphens/spaces,
  //    deduplication, min len (< 2), max len (> 40), cap at 5 terms
  const std::string too_long(41, 'a');
  const nlohmann::json noisy = {
      {"terms",
       {123, "x", too_long, "  High-Speed Car! ", "high-speed car", "alpha", "BETA",
        "gamma", "delta", "epsilon"}}};
  next_inner_response = noisy.dump();
  EXPECT_EQ(client.expand_query("q"),
            (std::vector<std::string>{"high-speed car", "alpha", "beta", "gamma", "delta"}));

  // 5. Truncated JSON array fallback extracts complete quoted strings
  next_inner_response = R"({"terms": ["alpha", "beta", "untermin)";
  EXPECT_EQ(client.expand_query("q"), (std::vector<std::string>{"alpha", "beta"}));

  // 6. Plain-text delimited fallback when no '{' is present
  next_inner_response = "alpha, beta\ngamma; delta";
  EXPECT_EQ(client.expand_query("q"),
            (std::vector<std::string>{"alpha", "beta", "gamma", "delta"}));

  // 7. Broken JSON object with '{' and no '[' yields empty
  next_inner_response = R"({"broken": true)";
  EXPECT_TRUE(client.expand_query("q").empty());
}

TEST(OllamaClientTest, HandlesHttp500AndMalformedOuterJson) {
  test_util::LocalMockHttpServer mock;
  int next_status = 200;
  std::string next_body;

  mock.server().Post("/api/generate", [&](const httplib::Request&, httplib::Response& res) {
    res.status = next_status;
    res.set_content(next_body, "application/json");
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "test-model");

  next_status = 500;
  next_body = "{\"response\": \"{\\\"terms\\\": [\\\"alpha\\\"]}\"}";
  EXPECT_TRUE(client.expand_query("q").empty());

  next_status = 200;
  next_body = "not valid json {{{";
  EXPECT_TRUE(client.expand_query("q").empty());

  next_body = "{\"other\": \"value\"}";
  EXPECT_TRUE(client.expand_query("q").empty());

  next_body = "{\"response\": 42}";
  EXPECT_TRUE(client.expand_query("q").empty());
}

TEST(OllamaClientTest, PingReturnsFalseOnSlowResponse) {
  test_util::LocalMockHttpServer mock;
  mock.server().Get("/api/tags", [&](const httplib::Request&, httplib::Response& res) {
    mock.wait_or_stop(std::chrono::seconds(5));
    res.status = 200;
    res.set_content("{\"models\":[]}", "application/json");
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "test-model");
  EXPECT_FALSE(client.ping());
}

TEST(OllamaClientTest, ExpandQueryDegradesGracefullyWhenLockTimesOut) {
  test_util::LocalMockHttpServer mock;
  std::atomic<int> request_count{0};

  std::promise<void> first_entered_promise;
  std::future<void> first_entered = first_entered_promise.get_future();

  std::promise<void> release_promise;
  std::shared_future<void> release_gate = release_promise.get_future().share();

  mock.server().Post("/api/generate", [&](const httplib::Request&, httplib::Response& res) {
    const int call_num = request_count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (call_num == 1) {
      first_entered_promise.set_value();
      release_gate.wait_for(std::chrono::seconds(5));
    }
    res.status = 200;
    res.set_content("{\"response\": \"{\\\"terms\\\": [\\\"engine\\\", \\\"motor\\\"]}\"}",
                    "application/json");
  });
  ASSERT_GT(mock.start(), 0);

  OllamaClient client(mock.base_url(), "test-model", 100);

  std::vector<std::string> first_terms;
  std::thread first_call([&]() { first_terms = client.expand_query("first"); });

  const auto entered_status = first_entered.wait_for(std::chrono::seconds(2));
  EXPECT_EQ(entered_status, std::future_status::ready);

  if (entered_status == std::future_status::ready) {
    // While the first request holds llm_mutex_, the second request must time out quickly.
    const std::vector<std::string> second_terms = client.expand_query("second");
    EXPECT_TRUE(second_terms.empty());
    EXPECT_EQ(request_count.load(std::memory_order_acquire), 1);
  }

  release_promise.set_value();
  first_call.join();

  if (entered_status == std::future_status::ready) {
    EXPECT_EQ(first_terms, (std::vector<std::string>{"engine", "motor"}));
  }
}

}  // namespace
