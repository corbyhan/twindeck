// Keeps the UI thread off dead network shares: any file call on an unreachable server blocks for some 20 seconds.
#pragma once
#include "common.h"

// "\\server\share\" (lower case) or "x:\" of a mapped drive; empty for paths that never touch the network
std::wstring RemoteRoot(const std::wstring &path);

// Whether file calls on `path` can be made from the UI thread. Local paths: always. Remote paths: a background thread
// asks the share, and only the call that starts it waits for the answer, up to waitMs. False = no answer (yet).
bool PathReady(const std::wstring &path, DWORD waitMs = 200);

void NetProbeSetForTest(bool (*probe)(const std::wstring &root));
