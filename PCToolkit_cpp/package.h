// package.h - Reading MSI and EXE installers, comparing them, and snapshots of this PC.
// It has no window: inspector.cpp shows the results. Nothing here runs or changes a package.
#pragma once
#include "common.h"

namespace pkg {

struct Field   { wstring name, value; bool section = false; };
struct Command { wstring label, text, hint; };

enum class Kind { None, Msi, Exe };

// One line in a list of differences: 's' section title, '+' added, '-' removed, '~' changed.
struct Change { char type = 's'; wstring item, before, after; };

struct InstalledApp {
    wstring key, name, version, uninstall, quiet;
    bool    wow32 = false, perUser = false;
};

struct ChangeSet {
    wstring              title, note, error;
    vector<Change>       rows;
    size_t               total = 0;     // rows without the section titles
    vector<InstalledApp> programs;      // snapshots only: programs that were added or updated
    bool Empty() const { return title.empty() && error.empty(); }
};

struct InspectOptions {
    vector<wstring> transforms;         // full paths, applied in this order
    wstring         key;                // uninstall key found by a snapshot
    bool            wow32 = false, perUser = false;
};

struct Package {
    InspectOptions  opts;
    ChangeSet       transformChanges;
    bool            transformFailed = false;
    Kind            kind = Kind::None;
    wstring         path, file;
    wstring         error;              // non-empty when the package could not be read
    wstring         name, version;
    vector<Field>   summary;
    vector<wstring> notes;
    vector<Command> commands;           // use @FILE@ and @MST@ where the paths go
    vector<Field>   detection;
    wstring         script;
    vector<Field>   properties;
    vector<wstring> tables;
};

struct TableData {
    vector<wstring>         columns;
    vector<vector<wstring>> rows;
};

typedef std::shared_ptr<std::atomic<bool>> CancelFlag;

wstring OneLine(wstring s);
wstring ReplaceAll(wstring s, const wstring& from, const wstring& to);
bool ContainsNoCase(const wstring& text, const wstring& what);
wstring SafeName(const wstring& s);                                 // safe to use in a file name
wstring NameAndVersion(const wstring& name, const wstring& version);

// These read files, so they don't belong on the window's own thread.
std::unique_ptr<Package> Inspect(const wstring& path, const CancelFlag& cancel, const InspectOptions& opts);
ChangeSet ComparePackages(const Package& a, const Package& b);
bool ReadTable(const wstring& path, const vector<wstring>& transforms, const wstring& name, TableData& out);

wstring CommandText(const Package& p, const Command& c, bool fullPath);
wstring BuildReport(const Package& p, bool fullPath);
const wchar_t* ChangeName(char type);
wstring ChangeText(const ChangeSet& set);
wstring ChangeCsv(const ChangeSet& set);

// Snapshots of this PC: programs, services, tasks, files and registry.
struct SnapInfo {
    bool      valid = false, admin = false;
    wstring   when, computer;
    U64 files = 0, registry = 0, other = 0;
    wstring Text() const {
        return when + L"   " + FormatCount(files) + L" files, " + FormatCount(registry) + L" registry entries, " +
               FormatCount(other) + L" programs, services and tasks" + (admin ? L"" : L"   (not run as administrator)");
    }
};

typedef std::function<void(int phase, U64 count)> Progress;
typedef std::function<void(int phase, U64 count)> Progress;        // 0 files, 1 registry keys, 2 sorting

SnapInfo ReadSnapInfo(const wstring& file);
// Both return what went wrong, or blank.
wstring TakeSnapshot(const wstring& file, const CancelFlag& cancel, const Progress& progress, SnapInfo& info);
wstring CompareWithNow(const wstring& file, const CancelFlag& cancel, const Progress& progress, SnapInfo& info, ChangeSet& set);
}
