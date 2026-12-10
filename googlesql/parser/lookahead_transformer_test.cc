//
// Copyright 2019 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

#include "googlesql/parser/lookahead_transformer.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/parser/macros/macro_catalog.h"
#include "googlesql/parser/macros/macro_expander.h"
#include "googlesql/parser/macros/token_provider.h"
#include "googlesql/parser/parse_tree.h"
#include "googlesql/parser/parser.h"
#include "googlesql/parser/parser_mode.h"
#include "googlesql/parser/tm_token.h"
#include "googlesql/parser/token_stream.h"
#include "googlesql/parser/token_with_location.h"
#include "googlesql/parser/tokenizer.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/parse_location.h"
#include "googlesql/public/parse_resume_location.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "googlesql/base/arena.h"
#include "googlesql/base/ret_check.h"
#include "googlesql/base/status_macros.h"

namespace googlesql::parser {

using ::testing::ContainerEq;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Eq;
using ::testing::Field;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Optional;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

using Location = ParseLocationRange;

// This class is a friend of the tokenizer so that it can help us test the
// private API.
class TokenTestThief {
 public:
  static Token Lookahead1(LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.Lookahead1();
  }
  static Token Lookahead2(LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.Lookahead2();
  }
  static Token Lookahead3(LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.Lookahead3();
  }
  static Token Lookback1(LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.Lookback1();
  }
  static Token Lookback2(LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.Lookback2();
  }

  static std::optional<TokenWithOverrideError> GetCurrentToken(
      const LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.current_token_;
  }

  static std::optional<TokenWithOverrideError> GetPreviousToken(
      const LookaheadTransformer& lookahead_transformer) {
    return lookahead_transformer.lookback_1_;
  }

  static absl::Status FuseLookahead1IntoCurrent(
      LookaheadTransformer& lookahead_transformer, Token fused_token_kind) {
    return lookahead_transformer.FuseLookahead1IntoCurrent(fused_token_kind);
  }
};

static std::unique_ptr<GoogleSqlTokenizer> MakeTokenStream(
    absl::string_view input) {
  return std::make_unique<GoogleSqlTokenizer>(
      /*filename=*/"", input, /*start_byte_offset=*/0);
}

class LookaheadTransformerTest : public ::testing::Test {
 public:
  std::vector<Token> GetAllTokens(ParserMode mode, absl::string_view sql) {
    auto token_stream = MakeTokenStream(sql);
    auto tokenizer =
        LookaheadTransformer::Create(mode, options_, token_stream.get());
    GOOGLESQL_DCHECK_OK(tokenizer);
    Location location;
    std::vector<Token> tokens;
    do {
      absl::string_view text;
      tokens.emplace_back(tokenizer.value()->GetNextToken(&text, &location));
    } while (tokens.back() != Token::EOI);
    return tokens;
  }

 protected:
  LanguageOptions options_;
};

TEST_F(LookaheadTransformerTest, ParameterKeywordStatementMode) {
  EXPECT_THAT(GetAllTokens(ParserMode::kStatement, "a @select c"),
              ElementsAre(Token::IDENTIFIER, Token::ATSIGN, Token::IDENTIFIER,
                          Token::IDENTIFIER, Token::EOI));
}

TEST_F(LookaheadTransformerTest, ParameterKeywordTokenizerMode) {
  EXPECT_THAT(GetAllTokens(ParserMode::kTokenizer, "a @select c"),
              ElementsAre(Token::IDENTIFIER, Token::ATSIGN, Token::IDENTIFIER,
                          Token::IDENTIFIER, Token::EOI));
}

TEST_F(LookaheadTransformerTest, SysvarKeywordStatementMode) {
  EXPECT_THAT(GetAllTokens(ParserMode::kStatement, "a @@where c"),
              ElementsAre(Token::IDENTIFIER, Token::KW_DOUBLE_AT,
                          Token::IDENTIFIER, Token::IDENTIFIER, Token::EOI));
}

TEST_F(LookaheadTransformerTest, SysvarKeywordTokenizerMode) {
  EXPECT_THAT(GetAllTokens(ParserMode::kTokenizer, "a @@where c"),
              ElementsAre(Token::IDENTIFIER, Token::KW_DOUBLE_AT,
                          Token::IDENTIFIER, Token::IDENTIFIER, Token::EOI));
}

TEST_F(LookaheadTransformerTest, QueryParamCurrentDate) {
  EXPECT_THAT(GetAllTokens(ParserMode::kStatement, "a @current_date c"),
              ElementsAre(Token::IDENTIFIER, Token::ATSIGN, Token::IDENTIFIER,
                          Token::IDENTIFIER, Token::EOI));
}

TEST_F(LookaheadTransformerTest, SysvarWithDotId) {
  EXPECT_THAT(GetAllTokens(ParserMode::kStatement, "SELECT @@ORDER.WITH.c"),
              ElementsAre(Token::KW_SELECT, Token::KW_DOUBLE_AT,
                          Token::IDENTIFIER, Token::DOT, Token::IDENTIFIER,
                          Token::DOT, Token::IDENTIFIER, Token::EOI));
}

absl::StatusOr<Token> GetNextToken(LookaheadTransformer& tokenizer,
                                   Location& location) {
  GOOGLESQL_ASSIGN_OR_RETURN(auto token_with_location, tokenizer.GetNextToken());
  location = token_with_location.location;
  return token_with_location.kind;
}

TEST_F(LookaheadTransformerTest, Lookahead1) {
  auto token_stream = MakeTokenStream("a 1 SELECT");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  Location location;
  LookaheadTransformer& tokenizer = *lexer;
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::IDENTIFIER);
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::IDENTIFIER);
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::IDENTIFIER);

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::IDENTIFIER));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer),
            Token::DECIMAL_INTEGER_LITERAL);

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::INTEGER_LITERAL));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::KW_SELECT);

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::KW_SELECT));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);

  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));

  // Then even after YYEOF
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
}

TEST_F(LookaheadTransformerTest, Lookahead2) {
  auto token_stream = MakeTokenStream("a 1 SELECT");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::IDENTIFIER);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer),
            Token::DECIMAL_INTEGER_LITERAL);

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::IDENTIFIER));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer),
            Token::DECIMAL_INTEGER_LITERAL);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::KW_SELECT);

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::INTEGER_LITERAL));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::KW_SELECT);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::EOI);

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::KW_SELECT));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::EOI);

  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::EOI);
}

TEST_F(LookaheadTransformerTest, Lookahead2BeforeLookahead1) {
  auto token_stream = MakeTokenStream("a 1 SELECT");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  // Calling Lookahead2 before Lookahead1 returns the correct token.
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer),
            Token::DECIMAL_INTEGER_LITERAL);
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::IDENTIFIER);

  // Repeated calling Lookahead2 returns the same token.
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer),
            Token::DECIMAL_INTEGER_LITERAL);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer),
            Token::DECIMAL_INTEGER_LITERAL);
}

TEST_F(LookaheadTransformerTest, Lookahead2NoEnoughTokens) {
  auto token_stream = MakeTokenStream("");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::EOI);

  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::EOI);

  // Fetching more tokens returns YYEOF.
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_EQ(TokenTestThief::Lookahead2(tokenizer), Token::EOI);
  EXPECT_EQ(TokenTestThief::Lookahead1(tokenizer), Token::EOI);
}

TEST_F(LookaheadTransformerTest, LookaheadTransformerReturnsYyeofWhenErrors) {
  auto token_stream = MakeTokenStream("SELECT * EXCEPT 1");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::KW_SELECT));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::MULT));

  TokenWithLocation token;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(token, tokenizer.GetNextToken());
  EXPECT_EQ(token.kind, Token::ERROR_EXCEPT_IN_UNEXPECTED_CONTEXT);
}

TEST_F(LookaheadTransformerTest, IsEoiTestBasic) {
  auto token_stream = MakeTokenStream("SELECT 1; SELECT 2");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  EXPECT_FALSE(lexer->IsAtEoi());

  ParseLocationRange loc;
  int i = 0;
  for (Token token :
       {Token::KW_SELECT, Token::INTEGER_LITERAL, Token::SEMICOLON,
        Token::KW_SELECT, Token::INTEGER_LITERAL, Token::EOI}) {
    EXPECT_THAT(GetNextToken(*lexer, loc), IsOkAndHolds(token));
    EXPECT_EQ(lexer->IsAtEoi(), ++i >= 5) << i;
  }
}

TEST_F(LookaheadTransformerTest, IsEoiTestBasicTrailingSemicolon) {
  auto token_stream = MakeTokenStream("SELECT 1; SELECT 2;");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  ParseLocationRange loc;
  int i = 0;
  for (Token token : {Token::KW_SELECT, Token::INTEGER_LITERAL,
                      Token::SEMICOLON, Token::KW_SELECT,
                      Token::INTEGER_LITERAL, Token::SEMICOLON, Token::EOI}) {
    EXPECT_THAT(GetNextToken(*lexer, loc), IsOkAndHolds(token));
    // IsEoi() returns true both for the last semicolon or for the real eof
    // token.
    EXPECT_EQ(lexer->IsAtEoi(), ++i >= 6) << i;
    ;
  }
}

TEST_F(LookaheadTransformerTest, IsEoiTestTokenError) {
  auto token_stream = MakeTokenStream("SELECT * 'abc");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  ParseLocationRange loc;

  EXPECT_THAT(GetNextToken(*lexer, loc), IsOkAndHolds(Token::KW_SELECT));
  EXPECT_THAT(GetNextToken(*lexer, loc), IsOkAndHolds(Token::MULT));

  TokenWithLocation token;
  lexer->GetNextToken().IgnoreError();
  EXPECT_FALSE(lexer->IsAtEoi());
}

static void AdvanceLexer(LookaheadTransformer& tokenizer, Location& location) {
  absl::string_view unused;
  tokenizer.GetNextToken(&unused, &location);
}

MATCHER_P2(TokenIs, expected_kind, status_matcher, "") {
  return ExplainMatchResult(
      Optional(FieldsAre(Field(&TokenWithLocation::kind, Eq(expected_kind)),
                         Eq(Token::UNAVAILABLE), status_matcher)),
      arg, result_listener);
}

MATCHER_P(TokenIs, expected_kind, "") {
  return ExplainMatchResult(TokenIs(expected_kind, Eq(absl::OkStatus())), arg,
                            result_listener);
}

TEST_F(LookaheadTransformerTest, LookaheadTransformerHasCorrectPrevToken) {
  auto token_stream = MakeTokenStream("SELECT 1 FULL UNION ALL");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer),
              TokenIs(Token::KW_SELECT));

  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer),
              TokenIs(Token::INTEGER_LITERAL));

  // The stored token should be KW_FULL_IN_SET_OP rather than KW_FULL.
  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer),
              TokenIs(Token::KW_FULL_IN_SET_OP));
}

TEST_F(LookaheadTransformerTest,
       LookaheadTransformerHasCorrectPrevTokenAndError) {
  auto token_stream = MakeTokenStream("SELECT * 'abc 1");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer),
              TokenIs(Token::KW_SELECT));

  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer), TokenIs(Token::MULT));

  constexpr absl::string_view error_message =
      R"(Syntax error: Unclosed string literal)";

  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer),
              TokenIs(Token::EOI, StatusIs(absl::StatusCode::kInvalidArgument,
                                           HasSubstr(error_message))));

  // Further advancing the lexer returns the same token and error.
  AdvanceLexer(tokenizer, location);
  EXPECT_THAT(TokenTestThief::GetCurrentToken(tokenizer),
              TokenIs(Token::EOI, StatusIs(absl::StatusCode::kInvalidArgument,
                                           HasSubstr(error_message))));
}

constexpr int kFurtherLookaheadBeyondEof = 5;

// Keep calling GetNextToken after YYEOF is returned with no errors.
TEST_F(LookaheadTransformerTest,
       LookaheadTransformerGetNextTokenAfterEofNoError) {
  auto token_stream = MakeTokenStream("SELECT *");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::KW_SELECT));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::MULT));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));

  // Keep calling GetNextToken should always return YYEOF.
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  }
}

// Keep calling GetNextToken after YYEOF is returned with errors.
TEST_F(LookaheadTransformerTest,
       LookaheadTransformerGetNextTokenAfterEofWithError) {
  auto token_stream = MakeTokenStream("SELECT * 'abc 1");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetNextToken(tokenizer, location),
              IsOkAndHolds(Token::KW_SELECT));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::MULT));

  constexpr absl::string_view error_message =
      R"(Syntax error: Unclosed string literal)";
  EXPECT_THAT(
      GetNextToken(tokenizer, location),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(error_message)));

  // Keep calling GetNextToken should always return the same error.
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    EXPECT_THAT(
        GetNextToken(tokenizer, location),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(error_message)));
  }
}

TEST_F(LookaheadTransformerTest,
       LookaheadTransformerOverrideLookbackInvalidAnduselessCalls) {
  auto token_stream = MakeTokenStream("BEGIN BEGIN END END");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kScript, options_,
                                               token_stream.get()));
  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(tokenizer.OverrideNextTokenLookback(
                  /*parser_lookahead_is_empty=*/true, Token::KW_BEGIN,
                  Token::LB_BEGIN_AT_STATEMENT_START),
              StatusIs(absl::StatusCode::kInternal));

  EXPECT_THAT(tokenizer.OverrideNextTokenLookback(
                  /*parser_lookahead_is_empty=*/false, Token::KW_BEGIN,
                  Token::LB_BEGIN_AT_STATEMENT_START),
              StatusIs(absl::StatusCode::kInternal));

  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::UNAVAILABLE));
  // Signal a lookback override of an irrelevant token. This should be ignored
  GOOGLESQL_ASSERT_OK(tokenizer.OverrideNextTokenLookback(
      /*parser_lookahead_is_empty=*/true, Token::KW_LOOP,
      Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(TokenTestThief::Lookahead1(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_BEGIN));
  // Signal a lookback override of an irrelevant token. This should be ignored
  GOOGLESQL_ASSERT_OK(tokenizer.OverrideNextTokenLookback(
      /*parser_lookahead_is_empty=*/false, Token::KW_LOOP,
      Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(TokenTestThief::Lookahead1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookahead1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::KW_END));
}

TEST_F(LookaheadTransformerTest,
       LookaheadTransformerOverrideLookbackForEmptyParserLA) {
  auto token_stream = MakeTokenStream("BEGIN BEGIN END END");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kScript, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::UNAVAILABLE));
  // Now signal that the next token (the second BEGIN) is the first token in a
  // statement.
  GOOGLESQL_ASSERT_OK(tokenizer.OverrideNextTokenLookback(
      /*parser_lookahead_is_empty=*/true, Token::KW_BEGIN,
      Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(TokenTestThief::Lookahead1(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(TokenTestThief::Lookahead1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_END));
  // This is where we first see the effect of the statement start.
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer),
              Eq(Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookahead1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_END));
  // And this is where we first see the effect in lookback2
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer),
              Eq(Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback2(tokenizer), Eq(Token::KW_END));
}

TEST_F(LookaheadTransformerTest,
       LookaheadTransformerOverrideLookbackForNonEmptyParserLA) {
  auto token_stream = MakeTokenStream("BEGIN BEGIN END END");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kScript, options_,
                                               token_stream.get()));

  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::UNAVAILABLE));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_BEGIN));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::UNAVAILABLE));
  // Now signal that the previously consumed token (the first BEGIN) is the
  // first token in statement.
  GOOGLESQL_ASSERT_OK(tokenizer.OverrideNextTokenLookback(
      /*parser_lookahead_is_empty=*/false, Token::KW_BEGIN,
      Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_BEGIN));
  // This is where we first see the effect of the statement start.
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer),
              Eq(Token::LB_BEGIN_AT_STATEMENT_START));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_BEGIN));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::KW_END));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_END));
  EXPECT_THAT(GetNextToken(tokenizer, location), IsOkAndHolds(Token::EOI));
  EXPECT_THAT(TokenTestThief::Lookback1(tokenizer), Eq(Token::KW_END));
}

TEST_F(LookaheadTransformerTest,
       LookaheadTransformerIdentifyingStartOfExplainExplian) {
  auto token_stream = MakeTokenStream("EXPLAIN EXPLAIN SELECT 1");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  std::vector<Token> seen_tokens, seen_lookbacks;
  do {
    seen_tokens.push_back(*GetNextToken(*lexer, location));
    seen_lookbacks.push_back(TokenTestThief::Lookback1(*lexer));
  } while (seen_lookbacks.back() != Token::EOI);
  EXPECT_THAT(seen_tokens, ContainerEq(std::vector<Token>{
                               Token::KW_EXPLAIN,
                               Token::KW_EXPLAIN,
                               Token::KW_SELECT,
                               Token::INTEGER_LITERAL,
                               Token::EOI,
                               Token::EOI,
                           }));
  EXPECT_THAT(seen_lookbacks, ContainerEq(std::vector<Token>{
                                  Token::UNAVAILABLE,
                                  Token::LB_EXPLAIN_SQL_STATEMENT,
                                  Token::LB_EXPLAIN_SQL_STATEMENT,
                                  Token::KW_SELECT,
                                  Token::INTEGER_LITERAL,
                                  Token::EOI,
                              }));
}

TEST_F(LookaheadTransformerTest,
       LookaheadTransformerIdentifyingStartOfHintExplainHint) {
  auto token_stream = MakeTokenStream("@5 EXPLAIN @{a = 1} EXPLAIN SELECT 1");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  Location location;
  std::vector<Token> seen_tokens, seen_lookbacks, seen_lookback2s;
  int i = 0;
  do {
    seen_tokens.push_back(*GetNextToken(*lexer, location));
    if (int current = i++; current == 1 || current == 8) {
      // Simulate having parser context to identify end of statement level
      // hints.
      GOOGLESQL_EXPECT_OK(lexer->OverrideCurrentTokenLookback(
          Token::LB_END_OF_STATEMENT_LEVEL_HINT));
    }
    seen_lookbacks.push_back(TokenTestThief::Lookback1(*lexer));
    seen_lookback2s.push_back(TokenTestThief::Lookback2(*lexer));
  } while (seen_lookbacks.back() != Token::EOI);
  EXPECT_THAT(seen_tokens, ContainerEq(std::vector<Token>{
                               Token::KW_OPEN_INTEGER_HINT,
                               Token::INTEGER_LITERAL,
                               Token::KW_EXPLAIN,
                               Token::KW_OPEN_HINT,
                               Token::LBRACE,
                               Token::IDENTIFIER,
                               Token::ASSIGN,
                               Token::INTEGER_LITERAL,
                               Token::RBRACE,
                               Token::KW_EXPLAIN,
                               Token::KW_SELECT,
                               Token::INTEGER_LITERAL,
                               Token::EOI,
                               Token::EOI,
                           }));
  EXPECT_THAT(seen_lookbacks, ContainerEq(std::vector<Token>{
                                  Token::UNAVAILABLE,
                                  Token::KW_OPEN_INTEGER_HINT,
                                  Token::LB_END_OF_STATEMENT_LEVEL_HINT,
                                  Token::LB_EXPLAIN_SQL_STATEMENT,
                                  Token::KW_OPEN_HINT,
                                  Token::LBRACE,
                                  Token::IDENTIFIER,
                                  Token::ASSIGN,
                                  Token::INTEGER_LITERAL,
                                  Token::LB_END_OF_STATEMENT_LEVEL_HINT,
                                  Token::LB_EXPLAIN_SQL_STATEMENT,
                                  Token::KW_SELECT,
                                  Token::INTEGER_LITERAL,
                                  Token::EOI,
                              }));
  EXPECT_THAT(seen_lookback2s, ContainerEq(std::vector<Token>{
                                   Token::UNAVAILABLE,
                                   Token::UNAVAILABLE,
                                   Token::KW_OPEN_INTEGER_HINT,
                                   Token::LB_END_OF_STATEMENT_LEVEL_HINT,
                                   Token::LB_EXPLAIN_SQL_STATEMENT,
                                   Token::KW_OPEN_HINT,
                                   Token::LBRACE,
                                   Token::IDENTIFIER,
                                   Token::ASSIGN,
                                   Token::INTEGER_LITERAL,
                                   Token::LB_END_OF_STATEMENT_LEVEL_HINT,
                                   Token::LB_EXPLAIN_SQL_STATEMENT,
                                   Token::KW_SELECT,
                                   Token::INTEGER_LITERAL,
                               }));
}

static TokenWithOverrideError GetTokenKindAndError(
    LookaheadTransformer& tokenizer) {
  absl::string_view unused_text;
  Location unused_location;
  Token token_kind = tokenizer.GetNextToken(&unused_text, &unused_location);
  return {.token = {.kind = token_kind}, .error = tokenizer.GetOverrideError()};
}

MATCHER_P2(TokenKindIs, expected_kind, status_matcher, "") {
  return ExplainMatchResult(
      FieldsAre(Field(&TokenWithLocation::kind, Eq(expected_kind)),
                Eq(Token::UNAVAILABLE), status_matcher),
      arg, result_listener);
}

MATCHER_P(TokenKindIs, expected_kind, "") {
  return ExplainMatchResult(TokenKindIs(expected_kind, Eq(absl::OkStatus())),
                            arg, result_listener);
}

TEST_F(LookaheadTransformerTest, GetNextTokenContinuesToReturnYyeof) {
  constexpr absl::string_view kInput = "SELECT";
  auto token_stream = MakeTokenStream(kInput);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));

  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::KW_SELECT));

  // Fetching more tokens should always return YYEOF with no errors because the
  // last token is YYEOF without errors.
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::EOI));
  }
}

TEST_F(LookaheadTransformerTest, GetNextTokenContinuesToReturnTheSameError) {
  constexpr absl::string_view kInput = "SELECT `";
  constexpr absl::string_view kError =
      "Syntax error: Unclosed identifier literal";

  auto token_stream = MakeTokenStream(kInput);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::KW_SELECT));
  EXPECT_THAT(
      GetTokenKindAndError(tokenizer),
      TokenKindIs(Token::EOI, StatusIs(absl::StatusCode::kInvalidArgument,
                                       HasSubstr(kError))));

  // Fetching more tokens should always return YYEOF with the same error.
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    EXPECT_THAT(
        GetTokenKindAndError(tokenizer),
        TokenKindIs(Token::EOI, StatusIs(absl::StatusCode::kInvalidArgument,
                                         HasSubstr(kError))));
  }
}

MATCHER_P(IsSameOptionalToken, token, "") {
  if (arg.has_value() != token.has_value()) {
    *result_listener << "expected.has_value() = " << token.has_value()
                     << " but actual.has_value() = " << arg.has_value();
    return false;
  }
  if (!arg.has_value()) {
    return true;
  }
  if (!ExplainMatchResult(Eq(token->error), arg->error, result_listener)) {
    return false;
  }
  const TokenWithLocation& expected = token->token;
  return ExplainMatchResult(
      AllOf(Field(&TokenWithLocation::kind, Eq(expected.kind)),
            Field(&TokenWithLocation::location, Eq(expected.location)),
            Field(&TokenWithLocation::text, Eq(expected.text)),
            Field(&TokenWithLocation::preceding_whitespaces,
                  Eq(expected.preceding_whitespaces))),
      arg->token, result_listener);
}

TEST_F(LookaheadTransformerTest, PreviousTokensAreCorrectNoErrors) {
  constexpr absl::string_view kInput = "SELECT 1 *";
  auto token_stream = MakeTokenStream(kInput);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  LookaheadTransformer& tokenizer = *lexer;

  std::optional<TokenWithOverrideError> previous_current_token;
  do {
    EXPECT_THAT(TokenTestThief::GetPreviousToken(tokenizer),
                IsSameOptionalToken(previous_current_token));
    previous_current_token = TokenTestThief::GetCurrentToken(tokenizer);

    Location unused_location;
    AdvanceLexer(tokenizer, unused_location);
  } while (TokenTestThief::GetCurrentToken(tokenizer)->token.kind !=
           Token::EOI);

  EXPECT_THAT(TokenTestThief::GetPreviousToken(tokenizer),
              IsSameOptionalToken(previous_current_token));

  // The previous tokens should remain YYEOF.
  Location unused_location;
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    AdvanceLexer(tokenizer, unused_location);
    EXPECT_THAT(TokenTestThief::GetPreviousToken(tokenizer),
                TokenIs(Token::EOI));
  }
}

TEST_F(LookaheadTransformerTest, PreviousTokensAreCorrectWithErrors) {
  constexpr absl::string_view kInput = "SELECT `";
  constexpr absl::string_view kError =
      "Syntax error: Unclosed identifier literal";
  auto token_stream = MakeTokenStream(kInput);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  LookaheadTransformer& tokenizer = *lexer;

  std::optional<TokenWithOverrideError> previous_current_token;
  do {
    EXPECT_THAT(TokenTestThief::GetPreviousToken(tokenizer),
                IsSameOptionalToken(previous_current_token));
    previous_current_token = TokenTestThief::GetCurrentToken(tokenizer);

    Location unused_location;
    AdvanceLexer(tokenizer, unused_location);
  } while (TokenTestThief::GetCurrentToken(tokenizer)->token.kind !=
           Token::EOI);

  EXPECT_THAT(TokenTestThief::GetPreviousToken(tokenizer),
              IsSameOptionalToken(previous_current_token));

  // The previous token of the lookahead_transformer should remain YYEOF with
  // the same error.
  Location unused_location;
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    AdvanceLexer(tokenizer, unused_location);
    EXPECT_THAT(TokenTestThief::GetPreviousToken(tokenizer),
                TokenIs(Token::EOI, StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr(kError))));
  }
}

TEST_F(LookaheadTransformerTest, TokenFusion) {
  constexpr absl::string_view kInput = ">>";
  auto token_stream = MakeTokenStream(kInput);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetTokenKindAndError(tokenizer),
              TokenKindIs(Token::KW_SHIFT_RIGHT));
  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::EOI));
}

TEST_F(LookaheadTransformerTest, TokensWithWhitespacesInBetweenCannotFuse) {
  constexpr absl::string_view kInput = "> >";
  auto token_stream = MakeTokenStream(kInput);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::GT));
  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::GT));
  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::EOI));
}

static constexpr absl::string_view kDefsFileName = "defs.sql";

static absl::Status RegisterMacros(absl::string_view source,
                                   const LanguageOptions& language_options,
                                   macros::MacroCatalog& macro_catalog,
                                   absl::string_view filename = kDefsFileName) {
  ParseResumeLocation location =
      ParseResumeLocation::FromStringView(filename, source);
  bool at_end_of_input = false;
  while (!at_end_of_input) {
    std::unique_ptr<ParserOutput> output;
    GOOGLESQL_RETURN_IF_ERROR(ParseNextStatement(
        &location,
        ParserOptions(language_options, MacroExpansionMode::kLenient), &output,
        &at_end_of_input));
    GOOGLESQL_RET_CHECK(output->statement() != nullptr);
    auto def_macro_stmt =
        output->statement()->GetAsOrNull<ASTDefineMacroStatement>();
    GOOGLESQL_RET_CHECK(def_macro_stmt != nullptr);
    GOOGLESQL_RETURN_IF_ERROR(macro_catalog.RegisterMacro(macros::MacroInfo(
        source, def_macro_stmt->location(), def_macro_stmt->name()->location(),
        def_macro_stmt->body()->location())));
  }
  return absl::OkStatus();
}

TEST_F(LookaheadTransformerTest, FusedMacroTokensPreserveProvenance) {
  macros::MacroCatalog macro_catalog;
  GOOGLESQL_ASSERT_OK(
      RegisterMacros("DEFINE MACRO float_lit 1.2", options_, macro_catalog));
  auto arena = std::make_unique<googlesql_base::UnsafeArena>(/*block_size=*/4096);

  constexpr absl::string_view kInput = "SELECT $float_lit";
  auto token_stream = std::make_unique<macros::TokenProvider>(
      "fake_file", kInput, 0, std::nullopt, 0);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto macro_expander,
      macros::MacroExpander::Create(token_stream.get(), &macro_catalog,
                                    arena.get(), macros::MacroExpanderOptions{},
                                    /*parent_location=*/nullptr));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               macro_expander.get()));
  LookaheadTransformer& tokenizer = *lexer;

  absl::string_view text;
  Location location;
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location),
            Token::FLOATING_POINT_LITERAL);
  EXPECT_EQ(text, "1.2");
  EXPECT_EQ(location,
            Location(ParseLocationPoint::FromByteOffset("fake_file", 7),
                     ParseLocationPoint::FromByteOffset("fake_file", 17)));
  ASSERT_TRUE(TokenTestThief::GetCurrentToken(tokenizer).has_value());
  EXPECT_NE(TokenTestThief::GetCurrentToken(tokenizer)->token.stack_frame,
            nullptr);
  EXPECT_EQ(TokenTestThief::GetCurrentToken(tokenizer)
                ->token.topmost_invocation_location,
            Location(ParseLocationPoint::FromByteOffset("fake_file", 7),
                     ParseLocationPoint::FromByteOffset("fake_file", 17)));
}

TEST_F(LookaheadTransformerTest, TokensFromDifferentFilesCannotFuse) {
  macros::MacroCatalog macro_catalog;
  GOOGLESQL_ASSERT_OK(
      RegisterMacros("DEFINE MACRO greater_than >", options_, macro_catalog));
  auto arena = std::make_unique<googlesql_base::UnsafeArena>(/*block_size=*/4096);

  constexpr absl::string_view kInput = ">$greater_than";
  auto token_stream = std::make_unique<macros::TokenProvider>(
      "fake_file", kInput, 0, std::nullopt, 0);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto macro_expander,
      macros::MacroExpander::Create(token_stream.get(), &macro_catalog,
                                    arena.get(), macros::MacroExpanderOptions{},
                                    /*parent_location=*/nullptr));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               macro_expander.get()));
  LookaheadTransformer& tokenizer = *lexer;

  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::GT));
  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::GT));
  EXPECT_THAT(GetTokenKindAndError(tokenizer), TokenKindIs(Token::EOI));
}

TEST_F(LookaheadTransformerTest, RightShiftIsAllowedAfterParentheses) {
  EXPECT_THAT(GetAllTokens(ParserMode::kStatement, "ARRAY<TYPEOF(1 >> 2)>"),
              ElementsAreArray(std::vector<Token>{
                  Token::KW_ARRAY,
                  Token::LT,
                  Token::IDENTIFIER,
                  Token::LPAREN,
                  Token::INTEGER_LITERAL,
                  Token::KW_SHIFT_RIGHT,
                  Token::INTEGER_LITERAL,
                  Token::RPAREN,
                  Token::GT,
                  Token::EOI,
              }));
}

TEST_F(LookaheadTransformerTest, RightShiftIsAllowedAfterUnpairedParentheses) {
  EXPECT_THAT(GetAllTokens(ParserMode::kStatement, "ARRAY<)>>>>>"),
              ElementsAreArray(std::vector<Token>{
                  Token::KW_ARRAY,
                  Token::LT,
                  Token::RPAREN,
                  Token::KW_SHIFT_RIGHT,
                  Token::KW_SHIFT_RIGHT,
                  Token::GT,
                  Token::EOI,
              }));
}

TEST_F(LookaheadTransformerTest, Lookahead3) {
  auto token_stream = MakeTokenStream("a 1 SELECT SELECT");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto lexer, LookaheadTransformer::Create(ParserMode::kStatement, options_,
                                               token_stream.get()));
  Location location;
  LookaheadTransformer& tokenizer = *lexer;

  // Ok to examine lookaheads before fetching any tokens.
  EXPECT_EQ(TokenTestThief::Lookahead3(tokenizer), Token::KW_SELECT);

  AdvanceLexer(tokenizer, location);
  EXPECT_EQ(TokenTestThief::Lookahead3(tokenizer), Token::KW_SELECT);

  AdvanceLexer(tokenizer, location);
  EXPECT_EQ(TokenTestThief::Lookahead3(tokenizer), Token::EOI);

  // Continue fetching tokens returns the same YYEOF.
  for (int i = 0; i < kFurtherLookaheadBeyondEof; ++i) {
    AdvanceLexer(tokenizer, location);
    EXPECT_EQ(TokenTestThief::Lookahead3(tokenizer), Token::EOI);
  }
}

struct MacroTransformerState {
  std::unique_ptr<googlesql_base::UnsafeArena> arena;
  std::unique_ptr<macros::TokenProvider> token_stream;
  std::unique_ptr<macros::MacroExpander> macro_expander;
  std::unique_ptr<LookaheadTransformer> transformer;
};

static absl::StatusOr<MacroTransformerState> CreateMacroTransformer(
    absl::string_view filename, absl::string_view input,
    const LanguageOptions& language_options,
    macros::MacroCatalog& macro_catalog, bool is_strict = true) {
  MacroTransformerState state;
  state.arena = std::make_unique<googlesql_base::UnsafeArena>(/*block_size=*/4096);
  state.token_stream = std::make_unique<macros::TokenProvider>(
      filename, input, /*start_offset=*/0, /*end_offset=*/std::nullopt,
      /*offset_in_original_input=*/0);
  GOOGLESQL_ASSIGN_OR_RETURN(
      state.macro_expander,
      macros::MacroExpander::Create(
          state.token_stream.get(), &macro_catalog, state.arena.get(),
          macros::MacroExpanderOptions{.is_strict = is_strict},
          /*parent_location=*/nullptr));
  GOOGLESQL_ASSIGN_OR_RETURN(
      state.transformer,
      LookaheadTransformer::Create(ParserMode::kStatement, language_options,
                                   state.macro_expander.get()));
  return state;
}

// Verifies that a `$$IDENTIFIER` expansion does not fuse with a preceding
// integer in a path expression, even when their locations are adjacent.
TEST_F(LookaheadTransformerTest,
       BuiltinIdentifierCannotFuseWithPrecedingIntegerInPath) {
  macros::MacroCatalog macro_catalog;
  const std::string big_macro_def =
      "DEFINE MACRO big aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa;";
  GOOGLESQL_ASSERT_OK(RegisterMacros(big_macro_def, options_, macro_catalog));

  const auto check_path_does_not_fuse = [&](absl::string_view input,
                                            absl::string_view expected_prefix,
                                            absl::string_view expected_ident) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        MacroTransformerState state,
        CreateMacroTransformer("main.sql", input, options_, macro_catalog));
    LookaheadTransformer& tokenizer = *state.transformer;

    absl::string_view text;
    Location location;
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, "t");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::DOT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, expected_prefix);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, expected_ident);
    // Verify locations were adjacent so this test exercises the guard.
    EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
        tokenizer.LastTokenLocation()));
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
    GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
  };

  // Decimal prefix with a short expansion.
  check_path_does_not_fuse("SELECT t.1$$IDENTIFIER(abc)", "1", "abc");
  // Hex integer prefix.
  check_path_does_not_fuse("SELECT t.0x1$$IDENTIFIER(abc)", "0x1", "abc");
  // Expansion longer than the remaining input buffer.
  check_path_does_not_fuse("SELECT t.1$$IDENTIFIER($big())", "1",
                           "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
}

// Verifies that a `$0` macro-name expansion does not fuse with a preceding
// integer in a path expression.
TEST_F(LookaheadTransformerTest,
       MacroNameArg0CannotFuseWithPrecedingIntegerInPath) {
  macros::MacroCatalog macro_catalog;
  const std::string macro_def = "DEFINE MACRO abc $0;";
  GOOGLESQL_ASSERT_OK(RegisterMacros(macro_def, options_, macro_catalog));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(MacroTransformerState state,
                       CreateMacroTransformer("main.sql", "SELECT t.1$abc()",
                                              options_, macro_catalog));
  LookaheadTransformer& tokenizer = *state.transformer;

  absl::string_view text;
  Location location;
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "t");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::DOT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "1");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "abc");
  EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
      tokenizer.LastTokenLocation()));
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
  GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
}

// Verifies that a leniently spliced macro token does not fuse with a preceding
// integer token from the macro body.
TEST_F(LookaheadTransformerTest, SplicedMacroTokenCannotFuseWithMacroBody) {
  macros::MacroCatalog macro_catalog;
  // Intentionally omit a trailing semicolon so an over-read past `a` would
  // cross the end of this buffer.
  const std::string macro_def = "DEFINE MACRO m t.1a";
  GOOGLESQL_ASSERT_OK(RegisterMacros(macro_def, options_, macro_catalog));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      MacroTransformerState state,
      CreateMacroTransformer("main.sql", "SELECT $m()bbbbbbbbbb", options_,
                             macro_catalog, /*is_strict=*/false));
  LookaheadTransformer& tokenizer = *state.transformer;

  absl::string_view text;
  Location location;
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "t");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::DOT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "1");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "abbbbbbbbbb");
  EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
      tokenizer.LastTokenLocation()));
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
  GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
}

// Verifies that `$$IDENTIFIER` after a literal is not treated as an attached
// alias despite adjacent locations.
TEST_F(LookaheadTransformerTest, BuiltinIdentifierIsNotAnAttachedAlias) {
  macros::MacroCatalog macro_catalog;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      MacroTransformerState state,
      CreateMacroTransformer("main.sql", "SELECT 1$$IDENTIFIER(a)", options_,
                             macro_catalog));
  LookaheadTransformer& tokenizer = *state.transformer;

  absl::string_view text;
  Location location;
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
  EXPECT_EQ(text, "1");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "a");
  EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
      tokenizer.LastTokenLocation()));
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
  GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
}

// Verifies that operator tokens (`>>`, `<>`) from separate buffers with the
// same filename and adjacent byte offsets do not fuse.
TEST_F(LookaheadTransformerTest,
       CrossBufferAdjacentOffsetsCannotFuseOperators) {
  // Separate heap buffers with empty filenames whose token byte offsets align:
  // `>` / `<` at [15, 16) and second `>` at [16, 17).
  const std::vector<std::string> macro_defs = {
      "DEFINE MACRO a >;",
      "DEFINE MACRO b  >;",
      "DEFINE MACRO c <;",
  };
  macros::MacroCatalog macro_catalog;
  for (const std::string& def : macro_defs) {
    GOOGLESQL_ASSERT_OK(RegisterMacros(def, options_, macro_catalog, /*filename=*/""));
  }

  const auto check_unfused = [&](absl::string_view input, Token expected_first,
                                 Token expected_second) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(MacroTransformerState state,
                         CreateMacroTransformer(/*filename=*/"", input,
                                                options_, macro_catalog));
    LookaheadTransformer& tokenizer = *state.transformer;

    absl::string_view text;
    Location location;
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), expected_first);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), expected_second);
    EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
        tokenizer.LastTokenLocation()));
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
    GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
  };

  check_unfused("SELECT $a() $b()", Token::GT, Token::GT);
  check_unfused("SELECT $c() $b()", Token::LT, Token::GT);
}

// Verifies that floating-point literal components from separate buffers with
// the same filename and adjacent byte offsets do not fuse.
TEST_F(LookaheadTransformerTest, CrossBufferAdjacentOffsetsCannotFuseFloats) {
  const std::vector<std::string> macro_defs = {
      "DEFINE MACRO a 1;",     // '1'  at [15, 16)
      "DEFINE MACRO b  .5;",   // '.'  at [16, 17)
      "DEFINE MACRO c 1. ;",   // '1.' at [15, 17)
      "DEFINE MACRO d   5;",   // '5'  at [17, 18)
      "DEFINE MACRO e  e5;",   // 'e5' at [16, 18)
      "DEFINE MACRO f 1e  ;",  // 'e'  at [16, 17)
      "DEFINE MACRO g   +5;",  // '+'  at [17, 18)
      "DEFINE MACRO h .;",     // '.'  at [15, 16)
      "DEFINE MACRO i  5;",    // '5'  at [16, 17)
  };
  macros::MacroCatalog macro_catalog;
  for (const std::string& def : macro_defs) {
    GOOGLESQL_ASSERT_OK(RegisterMacros(def, options_, macro_catalog, /*filename=*/""));
  }

  const auto check_two_tokens =
      [&](absl::string_view input, Token expected_first,
          absl::string_view expected_first_text, Token expected_second,
          absl::string_view expected_second_text) {
        GOOGLESQL_ASSERT_OK_AND_ASSIGN(MacroTransformerState state,
                             CreateMacroTransformer(/*filename=*/"", input,
                                                    options_, macro_catalog));
        LookaheadTransformer& tokenizer = *state.transformer;

        absl::string_view text;
        Location location;
        EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
        EXPECT_EQ(tokenizer.GetNextToken(&text, &location), expected_first);
        EXPECT_EQ(text, expected_first_text);
        EXPECT_EQ(tokenizer.GetNextToken(&text, &location), expected_second);
        EXPECT_EQ(text, expected_second_text);
        EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
            tokenizer.LastTokenLocation()));
        EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
        GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
      };

  // 1 + .5 -> INTEGER_LITERAL("1") then FLOATING_POINT_LITERAL(".5")
  check_two_tokens("SELECT $a()$b()", Token::INTEGER_LITERAL, "1",
                   Token::FLOATING_POINT_LITERAL, ".5");
  // 1. + 5 -> FLOATING_POINT_LITERAL("1.") then INTEGER_LITERAL("5")
  check_two_tokens("SELECT $c()$d()", Token::FLOATING_POINT_LITERAL, "1.",
                   Token::INTEGER_LITERAL, "5");
  // 1 + e5 -> INTEGER_LITERAL("1") then IDENTIFIER("e5")
  check_two_tokens("SELECT $a()$e()", Token::INTEGER_LITERAL, "1",
                   Token::IDENTIFIER, "e5");
  // . + 5 -> DOT(".") then INTEGER_LITERAL("5")
  check_two_tokens("SELECT $h()$i()", Token::DOT, ".", Token::INTEGER_LITERAL,
                   "5");

  // 1e + +5 -> `1` and `e` do not fuse across buffer boundary with `+5`.
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        MacroTransformerState state,
        CreateMacroTransformer(/*filename=*/"", "SELECT $f()$g()", options_,
                               macro_catalog));
    LookaheadTransformer& tokenizer = *state.transformer;

    absl::string_view text;
    Location location;
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
    EXPECT_EQ(text, "1");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::ATTACHED_ALIAS);
    EXPECT_EQ(text, "e");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::PLUS);
    EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
        tokenizer.LastTokenLocation()));
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
    EXPECT_EQ(text, "5");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
    GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
  }
}

// Verifies that digit-prefixed path fields and literal-followed-by-identifier
// pairs from separate buffers with adjacent byte offsets do not fuse or trigger
// `ATTACHED_ALIAS`.
TEST_F(LookaheadTransformerTest,
       CrossBufferAdjacentOffsetsCannotFusePathFieldOrAttachAlias) {
  const std::vector<std::string> macro_defs = {
      "DEFINE MACRO m1 t.1 ;",    // '1'   at [18, 19)
      "DEFINE MACRO m2 123;",     // '123' at [16, 19)
      "DEFINE MACRO m3    abc;",  // 'abc' at [19, 22)
  };
  macros::MacroCatalog macro_catalog;
  for (const std::string& def : macro_defs) {
    GOOGLESQL_ASSERT_OK(RegisterMacros(def, options_, macro_catalog, /*filename=*/""));
  }

  // Path field `t.1` + `abc` across separate buffers must not fuse.
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        MacroTransformerState state,
        CreateMacroTransformer(/*filename=*/"", "SELECT $m1()$m3()", options_,
                               macro_catalog));
    LookaheadTransformer& tokenizer = *state.transformer;

    absl::string_view text;
    Location location;
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, "t");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::DOT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, "1");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, "abc");
    EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
        tokenizer.LastTokenLocation()));
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
    GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
  }

  // `123` + `abc` across separate buffers with space must not become
  // ATTACHED_ALIAS.
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        MacroTransformerState state,
        CreateMacroTransformer(/*filename=*/"", "SELECT $m2() $m3()", options_,
                               macro_catalog));
    LookaheadTransformer& tokenizer = *state.transformer;

    absl::string_view text;
    Location location;
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
    EXPECT_EQ(text, "123");
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
    EXPECT_EQ(text, "abc");
    EXPECT_TRUE(tokenizer.LastLastTokenLocation().IsAdjacentlyFollowedBy(
        tokenizer.LastTokenLocation()));
    EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
    GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
  }
}

// Verifies that adjacent tokens within the same macro argument or macro body
// buffer still fuse into floats, operators, and digit-prefixed path fields.
TEST_F(LookaheadTransformerTest, MacroArgumentAndBodyTokensCanStillFuse) {
  macros::MacroCatalog macro_catalog;
  const std::string macro_defs = "DEFINE MACRO id $1; DEFINE MACRO num 1.5e+3;";
  GOOGLESQL_ASSERT_OK(RegisterMacros(macro_defs, options_, macro_catalog));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      MacroTransformerState state,
      CreateMacroTransformer("main.sql",
                             "SELECT $id(1.5e+3), $id(1>>2), $id(1<>2), "
                             "$id(.5), $id(t.1abc), $num()",
                             options_, macro_catalog));
  LookaheadTransformer& tokenizer = *state.transformer;

  absl::string_view text;
  Location location;
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location),
            Token::FLOATING_POINT_LITERAL);
  EXPECT_EQ(text, "1.5e+3");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::COMMA);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SHIFT_RIGHT);
  EXPECT_EQ(text, ">>");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::COMMA);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location),
            Token::KW_NOT_EQUALS_SQL_STYLE);
  EXPECT_EQ(text, "<>");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::INTEGER_LITERAL);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::COMMA);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location),
            Token::FLOATING_POINT_LITERAL);
  EXPECT_EQ(text, ".5");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::COMMA);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "t");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::DOT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "1abc");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::COMMA);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location),
            Token::FLOATING_POINT_LITERAL);
  EXPECT_EQ(text, "1.5e+3");
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::EOI);
  GOOGLESQL_EXPECT_OK(tokenizer.GetOverrideError());
}

// Verifies that `FuseLookahead1IntoCurrent` returns an internal error if called
// directly on non-contiguous non-empty tokens.
TEST_F(LookaheadTransformerTest,
       FuseLookahead1IntoCurrentFailsClosedOnNonContiguousTexts) {
  macros::MacroCatalog macro_catalog;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      MacroTransformerState state,
      CreateMacroTransformer("main.sql", "SELECT t.1$$IDENTIFIER(abc)",
                             options_, macro_catalog));
  LookaheadTransformer& tokenizer = *state.transformer;

  absl::string_view text;
  Location location;
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::KW_SELECT);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::DOT);
  // Advance to `1`; `lookahead_1_` is arena-allocated `abc` with an adjacent
  // location.
  EXPECT_EQ(tokenizer.GetNextToken(&text, &location), Token::IDENTIFIER);
  EXPECT_EQ(text, "1");
  EXPECT_THAT(
      TokenTestThief::FuseLookahead1IntoCurrent(tokenizer, Token::IDENTIFIER),
      StatusIs(absl::StatusCode::kInternal));
}

// End-to-end parser check that non-contiguous macro tokens neither over-read
// nor fuse across buffers.
TEST_F(LookaheadTransformerTest,
       ParseStatementDoesNotOverReadOrFuseCrossBufferTokens) {
  const std::vector<std::string> macro_defs = {
      "DEFINE MACRO big aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa;",
      "DEFINE MACRO a >;",
      "DEFINE MACRO b  >;",
  };
  macros::MacroCatalog macro_catalog;
  for (const std::string& def : macro_defs) {
    GOOGLESQL_ASSERT_OK(RegisterMacros(def, options_, macro_catalog, /*filename=*/""));
  }

  const ParserOptions parser_options(options_, MacroExpansionMode::kStrict,
                                     &macro_catalog);

  // Synthesized identifier longer than the remaining input buffer.
  std::unique_ptr<ParserOutput> output;
  GOOGLESQL_ASSERT_OK(ParseStatement("SELECT t.1$$IDENTIFIER($big())", parser_options,
                           &output));
  EXPECT_THAT(output->statement()->DebugString(),
              HasSubstr("Identifier(aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa)"));

  // Cross-buffer `>` + `>` must not fuse into `>>`.
  EXPECT_THAT(ParseStatement("SELECT 8 $a()$b() 1", parser_options, &output),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// Verifies that adjacent tokens with empty text (null or literal `""`) still
// fuse safely by returning the peer's text.
TEST_F(LookaheadTransformerTest, EmptyTokenTextsFuseWithoutOverReading) {
  class VectorTokenStream final : public TokenStream {
   public:
    explicit VectorTokenStream(std::vector<TokenWithLocation> tokens)
        : tokens_(std::move(tokens)) {}

    absl::StatusOr<TokenWithLocation> GetNextToken() override {
      if (index_ >= tokens_.size()) {
        return TokenWithLocation{.kind = Token::EOI};
      }
      return tokens_[index_++];
    }

    int num_consumed_tokens() const override { return index_; }

   private:
    std::vector<TokenWithLocation> tokens_;
    int index_ = 0;
  };

  const auto make_loc = [](int start, int end) {
    return Location(ParseLocationPoint::FromByteOffset("test.sql", start),
                    ParseLocationPoint::FromByteOffset("test.sql", end));
  };

  const auto check_fuse = [&](absl::string_view text1, absl::string_view text2,
                              absl::string_view expected_text) {
    VectorTokenStream stream({
        TokenWithLocation{
            .kind = Token::GT, .location = make_loc(0, 1), .text = text1},
        TokenWithLocation{
            .kind = Token::GT, .location = make_loc(1, 2), .text = text2},
        TokenWithLocation{.kind = Token::EOI, .location = make_loc(2, 2)},
    });
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto tokenizer,
                         LookaheadTransformer::Create(ParserMode::kStatement,
                                                      options_, &stream));

    absl::string_view text;
    Location location;
    EXPECT_EQ(tokenizer->GetNextToken(&text, &location), Token::KW_SHIFT_RIGHT);
    EXPECT_EQ(text, expected_text);
    EXPECT_EQ(location, make_loc(0, 2));
    EXPECT_EQ(tokenizer->GetNextToken(&text, &location), Token::EOI);
    GOOGLESQL_EXPECT_OK(tokenizer->GetOverrideError());
  };

  // Default-constructed (nullptr data) and literal "" empty views with
  // non-empty or empty peers.
  check_fuse(absl::string_view(), ">", ">");
  check_fuse("", ">", ">");
  check_fuse(">", absl::string_view(), ">");
  check_fuse(">", "", ">");
  check_fuse(absl::string_view(), absl::string_view(), "");
}

}  // namespace googlesql::parser
