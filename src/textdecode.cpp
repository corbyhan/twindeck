// Text preview decoding (UTF-8 / UTF-16 / CP949 자동 판별) and line splitting
#include "textdecode.h"

static bool IsValidUtf8(const u8 *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        u8 c = s[i];
        if (c < 0x80) { i++; continue; }
        int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len) return false;
        if (i + len > n) return true; // truncated at buffer end
        for (int k = 1; k < len; k++) if ((s[i + k] & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

std::wstring DecodePreviewText(const std::vector<u8> &b, bool *binary) {
    *binary = false;
    size_t n = b.size();
    if (n >= 2 && b[0] == 0xFF && b[1] == 0xFE) return std::wstring((const wchar_t *)(b.data() + 2), (n - 2) / 2);
    if (n >= 2 && b[0] == 0xFE && b[1] == 0xFF) {
        std::wstring w((n - 2) / 2, L'\0');
        for (size_t i = 0; i < w.size(); i++) w[i] = (wchar_t)((b[2 + i * 2] << 8) | b[3 + i * 2]);
        return w;
    }
    size_t off = (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) ? 3 : 0;
    size_t probe = std::min<size_t>(n, 8192);
    size_t zeros = 0, evenZeros = 0;
    for (size_t i = off; i < probe; i++) {
        if (b[i] == 0) { zeros++; if (!(i & 1)) evenZeros++; }
    }
    if (zeros > 0) {
        // UTF-16LE without BOM looks like ASCII interleaved with zeros, so the zeros sit at odd offsets only.
        // Binary formats full of zeros (an mp4's index of big-endian integers) have them at even offsets too.
        bool utf16 = probe > 2 && zeros - evenZeros > probe / 3 && evenZeros <= probe / 256;
        if (utf16) {
            std::wstring w((const wchar_t *)b.data(), n / 2);
            // ... and its characters are text: little-endian tables of small numbers come out as control codes
            size_t controls = 0, probeChars = probe / 2;
            for (size_t i = 0; i < probeChars; i++) {
                wchar_t c = w[i];
                if (c < 0x20 && c != L'\t' && c != L'\n' && c != L'\r' && c != L'\f') controls++;
            }
            if (controls <= probeChars / 100) return w;
        }
        *binary = true;
        return L"";
    }
    UINT cp = IsValidUtf8(b.data() + off, n - off) ? CP_UTF8 : 949; // Korean ANSI (EUC-KR/CP949) fallback
    int len = MultiByteToWideChar(cp, 0, (const char *)b.data() + off, (int)(n - off), nullptr, 0);
    std::wstring w(len, L'\0');
    MultiByteToWideChar(cp, 0, (const char *)b.data() + off, (int)(n - off), &w[0], len);
    return w;
}

void SplitPreviewLines(const std::wstring &text, size_t maxLines, size_t maxLineChars, std::vector<std::wstring> &out) {
    size_t start = 0;
    while (start <= text.size() && out.size() < maxLines) {
        size_t nl = text.find(L'\n', start);
        size_t end = nl == std::wstring::npos ? text.size() : nl;
        if (end > start && text[end - 1] == L'\r') end--;
        // the preview lays out every visible line each frame: one huge line (minified code) would stall the UI
        bool cut = end - start > maxLineChars;
        std::wstring line = text.substr(start, cut ? maxLineChars : end - start);
        if (cut) {
            if (!line.empty() && IS_HIGH_SURROGATE(line.back())) line.pop_back();
            line += L'…';
        }
        out.push_back(std::move(line));
        if (nl == std::wstring::npos) break;
        start = nl + 1;
    }
}
