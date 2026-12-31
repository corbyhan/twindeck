// Unit tests for src/netprobe.cpp. Run: test.bat
#include "../src/netprobe.h"
#include <atomic>
#include <stdio.h>

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); g_failed++; } } while (0)

static std::atomic<int> g_calls{0};
static std::atomic<DWORD> g_delay{0};
static std::atomic<bool> g_up{true};
static bool FakeProbe(const std::wstring &) {
    bool up = g_up; // the state when the question was asked
    g_calls++;
    Sleep(g_delay);
    return up;
}

static void TestRemoteRoot() {
    CHECK(RemoteRoot(L"\\\\nas\\media\\a\\b.txt") == L"\\\\nas\\media\\");
    CHECK(RemoteRoot(L"\\\\NAS\\Media") == L"\\\\nas\\media\\"); // one entry per share, whatever the case
    CHECK(RemoteRoot(L"\\\\?\\UNC\\nas\\media\\a") == L"\\\\nas\\media\\");
    CHECK(RemoteRoot(L"C:\\Windows").empty());
    CHECK(RemoteRoot(L"\\\\?\\C:\\Windows").empty());
    CHECK(RemoteRoot(L"\\\\.\\PhysicalDrive0").empty());
    CHECK(RemoteRoot(L"shell:RecycleBinFolder").empty());
    CHECK(RemoteRoot(L"").empty());
}

static void TestLocalPathNeedsNoProbe() {
    g_calls = 0;
    CHECK(PathReady(L"C:\\Windows"));
    CHECK(g_calls == 0);
}

static void TestAnsweringShareIsReady() {
    g_calls = 0; g_delay = 0; g_up = true;
    CHECK(PathReady(L"\\\\fast\\share\\a", 2000));
    CHECK(PathReady(L"\\\\fast\\share\\b", 2000));
    CHECK(g_calls == 1); // the answer is reused for a moment
}

static void TestHangingShareReturnsQuickly() {
    g_calls = 0; g_delay = 1500; g_up = true;
    u64 t = GetTickCount64();
    CHECK(!PathReady(L"\\\\slow\\share", 100));
    CHECK(GetTickCount64() - t < 700);
    t = GetTickCount64();
    for (int i = 0; i < 50; i++) CHECK(!PathReady(L"\\\\slow\\share", 100)); // only the first call waits
    CHECK(GetTickCount64() - t < 700);
    CHECK(g_calls == 1); // and one probe is under way at most
    Sleep(1700);
    CHECK(PathReady(L"\\\\slow\\share", 0)); // the late answer counts
}

static void TestDeadShareIsNotReady() {
    g_calls = 0; g_delay = 0; g_up = false;
    CHECK(!PathReady(L"\\\\dead\\share", 2000));
    CHECK(!PathReady(L"\\\\dead\\share", 2000));
    CHECK(g_calls == 1);
}

int main() {
    NetProbeSetForTest(FakeProbe);
    TestRemoteRoot();
    TestLocalPathNeedsNoProbe();
    TestAnsweringShareIsReady();
    TestHangingShareReturnsQuickly();
    TestDeadShareIsNotReady();
    if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
    printf("All tests passed\n");
    return 0;
}
