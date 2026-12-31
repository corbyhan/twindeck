// Keeps a name index (nameindex.h) of every internal NTFS SSD on disk and answers subfolder searches from it.
// An index is in memory only while it is used: loaded by the first search, dropped after five quiet minutes.
#pragma once
#include "fs.h"

void IndexerStart(const std::wstring &dir, bool enabled); // dir: where the index files live
void IndexerEnable(bool enabled);                         // off also deletes the files
void IndexerStop();

// Same results as EnumerateRecursive. False, with nothing reported: no index covers root (yet), walk it.
bool IndexerSearch(const std::wstring &root, const std::atomic<bool> &cancel, const std::function<bool(const FileEntry &)> &accept,
                   const std::function<void(std::vector<FileEntry> &&)> &onChunk, u64 maxResults, std::atomic<u64> *scanned);

std::wstring IndexerStatus(); // for the options page
