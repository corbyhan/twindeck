// Unit tests for src/textdecode.cpp. Run: test.bat
#include "../src/textdecode.h"
#include <stdio.h>

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); g_failed++; } } while (0)

static std::vector<u8> Utf16Le(const std::wstring &s, bool bom) {
    std::vector<u8> b;
    if (bom) { b.push_back(0xFF); b.push_back(0xFE); }
    for (wchar_t c : s) { b.push_back((u8)(c & 0xFF)); b.push_back((u8)(c >> 8)); }
    return b;
}

// mp4 written with the index first ("faststart"): the moov box is tables of big-endian 32-bit sizes and offsets,
// so about half of the first 8 KB is zero bytes, at even and odd offsets alike
static void TestMp4HeaderIsBinary() {
    std::vector<u8> b = {0, 0, 0, 0x20, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0};
    for (u32 i = 0; b.size() < 64 * 1024; i++) {
        u32 v = 0x1A2B + i * 37;  // sample sizes: small numbers, so the top two bytes are zero
        b.push_back(0); b.push_back(0); b.push_back((u8)(v >> 8)); b.push_back((u8)v);
    }
    bool binary = false;
    std::wstring w = DecodePreviewText(b, &binary);
    CHECK(binary);
    CHECK(w.empty());
}

// little-endian 16-bit numbers: zeros only at odd offsets, like UTF-16, but the "characters" are control codes
static void TestSmallLittleEndianNumbersAreBinary() {
    std::vector<u8> b;
    for (int i = 0; i < 8192; i++) { b.push_back((u8)(1 + i % 30)); b.push_back(0); }
    bool binary = false;
    DecodePreviewText(b, &binary);
    CHECK(binary);
}

static void TestUtf16LeWithoutBom() {
    std::wstring s;
    for (int i = 0; i < 200; i++) s += L"hello world\tline\r\n";
    bool binary = true;
    std::wstring w = DecodePreviewText(Utf16Le(s, false), &binary);
    CHECK(!binary);
    CHECK(w == s);
}

static void TestUtf16LeWithBom() {
    bool binary = true;
    std::wstring w = DecodePreviewText(Utf16Le(L"회의록\r\nabc", true), &binary);
    CHECK(!binary);
    CHECK(w == L"회의록\r\nabc");
}

static void TestUtf8AndCp949() {
    bool binary = true;
    std::string u8s = "\xED\x9A\x8C\xEC\x9D\x98\xEB\xA1\x9D.txt";  // "회의록.txt" in UTF-8
    std::wstring w = DecodePreviewText(std::vector<u8>(u8s.begin(), u8s.end()), &binary);
    CHECK(!binary);
    CHECK(w == L"회의록.txt");
    std::vector<u8> cp949 = {0xC7, 0xD1, 0xB1, 0xDB};  // "한글" in CP949
    w = DecodePreviewText(cp949, &binary);
    CHECK(!binary);
    CHECK(w == L"한글");
}

static void TestBinaryWithFewZeros() {
    std::vector<u8> b(4096, 0x41);
    b[100] = 0;
    bool binary = false;
    DecodePreviewText(b, &binary);
    CHECK(binary);
}

static void TestSplitLinesCapsLongLines() {
    std::wstring text = std::wstring(10000, L'x') + L"\r\nshort\n\nend";
    std::vector<std::wstring> lines;
    SplitPreviewLines(text, 50000, 1000, lines);
    CHECK(lines.size() == 4);
    CHECK(lines[0].size() == 1001);  // 1000 characters and "…"
    CHECK(lines[0].back() == L'…');
    CHECK(lines[1] == L"short");
    CHECK(lines[2].empty());
    CHECK(lines[3] == L"end");
}

static void TestSplitLinesCapsLineCount() {
    std::wstring text;
    for (int i = 0; i < 100; i++) text += L"a\n";
    std::vector<std::wstring> lines;
    SplitPreviewLines(text, 10, 1000, lines);
    CHECK(lines.size() == 10);
}

int main() {
    TestMp4HeaderIsBinary();
    TestSmallLittleEndianNumbersAreBinary();
    TestUtf16LeWithoutBom();
    TestUtf16LeWithBom();
    TestUtf8AndCp949();
    TestBinaryWithFewZeros();
    TestSplitLinesCapsLongLines();
    TestSplitLinesCapsLineCount();
    if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
    printf("All tests passed\n");
    return 0;
}
