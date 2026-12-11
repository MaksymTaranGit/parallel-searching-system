#include <gtest/gtest.h>

#include <string>
#include <unordered_map>
#include <vector>

#include "nlp/tokenizer.h"

namespace {

TEST(TokenizerTest, EmptyAndDelimiterOnlyInputs) {
  Tokenizer tokenizer;

  EXPECT_TRUE(tokenizer.tokenize("").empty());
  EXPECT_TRUE(tokenizer.tokenize("   \t\n\r!?,.;:'\"()[]{}").empty());

  const HashTable<int> empty_tf = tokenizer.compute_frequencies("... --- !!!");
  EXPECT_TRUE(empty_tf.empty());
}

TEST(TokenizerTest, LowercasesAndSplitsOnPunctuationAndNonAscii) {
  Tokenizer tokenizer;

  const std::vector<std::string> tokens = tokenizer.tokenize(
      "Hello WORLD! Cpp17, fast-car; v2.0 (engine_test)\nline1\ttab "
      "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD1\x96\xD1\x82 tail");

  const std::vector<std::string> expected{
      "hello", "world", "cpp17", "fast", "car", "v2",
      "engine", "test", "line1", "tab", "tail"};
  EXPECT_EQ(tokens, expected);
}

TEST(TokenizerTest, StopWordFilteringAndIsStopWord) {
  Tokenizer tokenizer;

  EXPECT_TRUE(tokenizer.is_stop_word("the"));
  EXPECT_TRUE(tokenizer.is_stop_word("and"));
  EXPECT_TRUE(tokenizer.is_stop_word("because"));
  EXPECT_FALSE(tokenizer.is_stop_word("engine"));
  EXPECT_FALSE(tokenizer.is_stop_word("car"));
  // is_stop_word checks the normalized lowercase hash table directly
  EXPECT_FALSE(tokenizer.is_stop_word("THE"));

  const std::vector<std::string> tokens =
      tokenizer.tokenize("The quick AND brown fox is over there");
  const std::vector<std::string> expected{"quick", "brown", "fox"};
  EXPECT_EQ(tokens, expected);
}

TEST(TokenizerTest, EnforcesMinAndMaxTokenLengthsAndTrailingToken) {
  Tokenizer tokenizer;

  const std::string len1 = "a";
  const std::string len2 = "go";
  const std::string len64(64, 'x');
  const std::string len65(65, 'y');
  const std::string len100(100, 'z');

  const std::string input =
      len1 + " " + len2 + " " + len64 + " " + len65 + " " + len100 + " finalword";

  const std::vector<std::string> tokens = tokenizer.tokenize(input);
  const std::vector<std::string> expected{len2, len64, "finalword"};
  EXPECT_EQ(tokens, expected);
}

TEST(TokenizerTest, ComputeFrequenciesMatchesTokenizeCounts) {
  Tokenizer tokenizer;

  const std::string short_text =
      "Car, car! Fast engine; fast CAR. The engine runs and runs on fuel.";
  const std::vector<std::string> short_tokens = tokenizer.tokenize(short_text);
  const HashTable<int> short_tf = tokenizer.compute_frequencies(short_text);

  std::unordered_map<std::string, int> expected_short;
  for (const std::string& tok : short_tokens) {
    ++expected_short[tok];
  }

  EXPECT_EQ(short_tf.size(), expected_short.size());
  for (const auto& [term, count] : expected_short) {
    const int* actual = short_tf.find(term);
    ASSERT_NE(actual, nullptr) << "Missing term: " << term;
    EXPECT_EQ(*actual, count);
  }

  // Large text (> 16384 bytes) exercises the initial_capacity = 2048 branch
  std::string large_text;
  large_text.reserve(24000);
  for (int i = 0; i < 600; ++i) {
    large_text += "Alpha beta gamma_" + std::to_string(i % 25) + " the and delta! ";
  }
  ASSERT_GT(large_text.size(), 16384U);

  const std::vector<std::string> large_tokens = tokenizer.tokenize(large_text);
  const HashTable<int> large_tf = tokenizer.compute_frequencies(large_text);

  std::unordered_map<std::string, int> expected_large;
  for (const std::string& tok : large_tokens) {
    ++expected_large[tok];
  }

  EXPECT_EQ(large_tf.size(), expected_large.size());
  for (const auto& [term, count] : expected_large) {
    const int* actual = large_tf.find(term);
    ASSERT_NE(actual, nullptr) << "Missing term: " << term;
    EXPECT_EQ(*actual, count);
  }
}

}  // namespace
