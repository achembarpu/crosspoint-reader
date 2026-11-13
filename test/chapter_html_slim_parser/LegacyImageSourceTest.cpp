#include <Epub.h>
#include <gtest/gtest.h>

#include "Epub/LegacyImageSource.h"

namespace {
Epub bookWithHtml(const std::string& html) {
  Epub book;
  book.imageBytes.assign(html.begin(), html.end());
  return book;
}
}  // namespace

TEST(LegacyImageSource, UniqueHrefUsesParserPathRules) {
  const std::string html = "<html><body><img src='../img/My%20Book.gif#cover'/></body></html>";
  const auto book = bookWithHtml(html);
  const auto found = legacyImageSource::findUnique(book, "OEBPS/text/one.xhtml", "OEBPS/img/My Book.gif");
  ASSERT_TRUE(found);
  EXPECT_EQ(found->offset, html.find("<img"));
  EXPECT_EQ(found->occurrence, 0u);
  EXPECT_FALSE(legacyImageSource::findUnique(book, "OEBPS/text/one.xhtml", "OEBPS/img/other.gif"));
}

TEST(LegacyImageSource, RejectsDuplicateSourcesAndCountsAllEntityImages) {
  const std::string unique = "<!DOCTYPE html [<!ENTITY pics '<img src=\"hidden.gif\" hidden=\"hidden\"/>"
                             "<img src=\"other.jpg\"/><image xlink:href=\"wanted.gif\"/>'>]>"
                             "<html><body>&pics;</body></html>";
  const auto book = bookWithHtml(unique);
  const auto found = legacyImageSource::findUnique(book, "text/one.xhtml", "text/wanted.gif");
  ASSERT_TRUE(found);
  EXPECT_EQ(found->offset, unique.find("&pics;"));
  EXPECT_EQ(found->occurrence, 2u);
  const auto duplicate = bookWithHtml("<html><body><img src='a.gif'/><img src='./a.gif'/></body></html>");
  // A '.' component is retained by the reader's path normalization.
  EXPECT_TRUE(legacyImageSource::findUnique(duplicate, "one.xhtml", "a.gif"));
  const auto exactDuplicate = bookWithHtml("<html><body><img src='a.gif'/><img src='a.gif'/></body></html>");
  EXPECT_FALSE(legacyImageSource::findUnique(exactDuplicate, "one.xhtml", "a.gif"));
}

TEST(LegacyImageSource, PreservesUnresolvedProgressOnUnreadableOrMalformedSource) {
  auto book = bookWithHtml("<html><body><img src='a.gif'/></body></html>");
  EXPECT_FALSE(legacyImageSource::findUnique(book, "one.xhtml", ""));
  EXPECT_FALSE(legacyImageSource::findUnique(book, "", "a.gif"));
  book.failSourceRead = true;
  EXPECT_FALSE(legacyImageSource::findUnique(book, "one.xhtml", "a.gif"));
  book = bookWithHtml("<html><body><img src='a.gif'/>");
  EXPECT_FALSE(legacyImageSource::findUnique(book, "one.xhtml", "a.gif"));
  book = bookWithHtml("<html><body><img src='" + std::string(513, 'a') + "'/></body></html>");
  EXPECT_FALSE(legacyImageSource::findUnique(book, "one.xhtml", "a.gif"));
}
