// Text preview decoding (UTF-8 / UTF-16 / CP949 auto-detect) and line splitting; pure, no UI
#pragma once
#include "common.h"

// Decodes the start of a file for the text preview. Sets *binary (and returns "") when it does not look like text.
std::wstring DecodePreviewText(const std::vector<u8> &bytes, bool *binary);

// Splits text into lines (LF or CRLF), at most maxLines lines; a longer line is cut to maxLineChars and ends in "…"
void SplitPreviewLines(const std::wstring &text, size_t maxLines, size_t maxLineChars, std::vector<std::wstring> &out);
