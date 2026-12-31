// Name index of a whole NTFS volume, so that searching subfolders (initials too) takes milliseconds instead of a walk.
// Built by listing every folder once; afterwards the volume's change journal, readable without administrator rights,
// says which folders to list again. The idea and the journal access follow rustyfiles (MIT, github.com/gelenmedya/rustyfiles).
#pragma once
#include "common.h"

class NameIndex {
public:
    struct Hit {
        std::wstring relDir; // below the searched folder, "" = directly in it
        std::wstring name;
    };

    // Lists everything below root except the folders in `skip` (full paths): those stay in the index, not their contents.
    // False: cancelled, or no change journal on the volume.
    bool Build(const std::wstring &root, const std::vector<std::wstring> &skip, int threads, const std::atomic<bool> &cancel);
    // Applies what changed since the last call (or Save). False: the journal no longer reaches back, build again.
    bool CatchUp(const std::atomic<bool> &cancel);
    // Names below `folder` that `match` accepts. unlisted: folders in there whose contents are not indexed (relative).
    // False: the folder is not covered by the index.
    bool Search(const std::wstring &folder, const std::function<bool(const std::wstring &)> &match, size_t max,
                const std::atomic<bool> &cancel, std::vector<Hit> &hits, std::vector<std::wstring> &unlisted) const;

    bool Save(const std::wstring &file); // drops removed entries first
    bool Load(const std::wstring &file);
    // journal position in a saved index, without loading it
    static bool ReadPosition(const std::wstring &file, u64 &journalId, i64 &usn);

    size_t Count() const { return parent.size(); }
    size_t Memory() const;

private:
    enum : u8 { DIR = 1, UNLISTED = 2, REMOVED = 128 };
    struct Listed; // one directory entry as read from disk

    u32 InternName(const std::wstring &name);
    std::wstring Name(u32 nameId) const;
    std::wstring PathOf(u32 node) const;
    u32 Append(u32 parentNode, const Listed &e);
    bool Walk(std::vector<u32> dirs, int threads, const std::atomic<bool> &cancel); // lists these folders and all below
    void Compact();
    void RehashNames(size_t slots);
    void SetDirId(u64 id, u32 node);
    u32 FindDirId(u64 id) const;

    std::wstring root; // "C:\"
    std::vector<std::wstring> skipDirs;
    u64 journal = 0;
    i64 position = 0;
    // one entry per file or folder; a parent always comes before its children, entry 0 is the root
    std::vector<u32> parent, nameOf;
    std::vector<u8> flags;
    // every different name once, UTF-8 (lone surrogates kept)
    std::string names;
    std::vector<u32> nameEnd;
    std::vector<u32> nameSlots;              // hash table of name ids
    std::vector<u64> dirIds;                 // hash table: NTFS file id of a folder -> entry
    std::vector<u32> dirNodes;
    size_t dirCount = 0;
};

// Journal of the volume holding path. False: none (FAT, network, turned off).
bool QueryJournal(const std::wstring &path, u64 &id, i64 &first, i64 &next);
