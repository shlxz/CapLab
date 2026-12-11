// 由 tools/make_book_data.py 生成，不要手改。
// 书：福尔摩斯在霍格沃茨（第550章 守住男人的尊严 … 第700章 维多利亚时代的老人）
// 章数 152，压缩块 739,536 B，原文 1,480,314 B，最长一章 13,427 B
#pragma once
#include <stdint.h>

namespace book {

constexpr const char* TITLE = "福尔摩斯在霍格沃茨";
constexpr int   CH_COUNT  = 152;
constexpr int   MAX_RAW   = 13427;      // 单章解压后的最大字节数
constexpr int   BLOB_SIZE = 739536;

struct Chapter {
  uint32_t dataOff;    // 在 BLOB 里的偏移
  uint32_t compLen;    // 压缩长度（raw deflate）
  uint32_t rawLen;     // 解压后长度
  uint32_t titleOff;   // 在 TITLES 里的偏移
};

extern const Chapter CH[CH_COUNT];
extern const uint8_t BLOB[BLOB_SIZE];
extern const char    TITLES[];
extern const uint32_t TITLES_SIZE;

}  // namespace book
