// vrtl: a directory of the host that the guest uses as a file system
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "share.h"

#include "common/fs_space.h"
#include "libc/dirent.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/time.h"
#include "libc/unistd.h"

namespace vrtl {

namespace {

constexpr uint32_t kPermissions = 07777;

bool is_name(std::string_view name) { return !name.empty() && name != "." && name != ".." && name.find('/') == name.npos && name.find('\0') == name.npos; }

int result(int r) { return r < 0 ? errno : 0; }

} // namespace

bool ShareSpec::parse(const char* text) {
    constexpr std::string_view kReadOnly = ",ro";
    std::string_view all = text;
    const size_t equals = all.find('=');
    if (equals == all.npos || equals == 0 || equals + 1 == all.size()) return false;
    read_only = all.size() > kReadOnly.size() && all.substr(all.size() - kReadOnly.size()) == kReadOnly;
    if (read_only) all = all.substr(0, all.size() - kReadOnly.size());
    tag = std::string(all.substr(0, equals));
    directory = std::string(all.substr(equals + 1));
    return !directory.empty();
}

Share::Share(const ShareSpec& spec) : _directory(spec.directory), _read_only(spec.read_only) {
    while (!_directory.empty() && _directory.back() == '/') _directory.pop_back(); // paths go on with one
    _nodes.emplace(kRoot, Node{0, {}, 1, S_IFDIR, false, {}});
}

Share* Share::open(const ShareSpec& spec) {
    struct stat st{};
    int error = result(stat(spec.directory.c_str(), &st));
    if (!error && !S_ISDIR(st.st_mode)) error = ENOTDIR;
    if (!error) {
        umask(0); // the guest has one of its own
        return new Share(spec);
    }
    fprintf(stderr, "vrtl: cannot share %s: %s\n", spec.directory.c_str(), strerror(error));
    return nullptr;
}

std::string Share::key(Id directory, std::string_view name) {
    std::string k(reinterpret_cast<const char*>(&directory), sizeof(directory));
    k.append(name.data(), name.size());
    return k;
}

int Share::path_of(Id id, std::string& path, uint32_t* kind) {
    Guard guard(_mutex);
    std::vector<const std::string*> names;
    for (Id at = id; at != kRoot;) {
        const auto it = _nodes.find(at);
        if (it == _nodes.end()) return EBADF;
        if (it->second.gone) return ENOENT;
        if (at == id && kind) *kind = it->second.kind;
        names.push_back(&it->second.name);
        at = it->second.parent;
    }
    if (id == kRoot && kind) *kind = S_IFDIR;
    path = _directory;
    for (size_t i = names.size(); i-- > 0;) path += '/', path += *names[i];
    if (path.empty()) path = "/";
    return 0;
}

int Share::path_in(Id directory, std::string_view name, std::string& path) {
    uint32_t kind = 0;
    if (!is_name(name)) return EINVAL;
    if (const int error = path_of(directory, path, &kind)) return error;
    if (kind != S_IFDIR) return ENOTDIR;
    if (path != "/") path += '/';
    path.append(name.data(), name.size());
    return 0;
}

// The node of an existing file, which may be known already
int Share::enter(Id directory, std::string_view name, const std::string& path, Id& id, struct stat& st) {
    if (lstat(path.c_str(), &st) != 0) return errno;
    const std::string k = key(directory, name);
    Guard guard(_mutex);
    const auto parent = _nodes.find(directory);
    if (parent == _nodes.end()) return EBADF;
    if (const auto known = _names.find(k); known != _names.end()) {
        Node& n = _nodes.find(known->second)->second;
        if (n.kind == (st.st_mode & S_IFMT)) {
            ++n.refs;
            id = known->second;
            return 0;
        }
        n.gone = true; // the host has replaced it
        _names.erase(k);
    }
    ++parent->second.refs;
    id = _next++;
    _nodes.emplace(id, Node{directory, std::string(name), 1, st.st_mode & S_IFMT, false, {}});
    _names.emplace(k, id);
    return 0;
}

bool Share::keep(Id id) {
    Guard guard(_mutex);
    const auto it = _nodes.find(id);
    if (it == _nodes.end()) return false;
    ++it->second.refs;
    return true;
}

void Share::forget(Id id, uint64_t times) {
    Guard guard(_mutex);
    while (id != kRoot) {
        const auto it = _nodes.find(id);
        if (it == _nodes.end()) return;
        Node& n = it->second;
        n.refs -= times < n.refs ? times : n.refs;
        if (n.refs) return;
        if (!n.gone) _names.erase(key(n.parent, n.name));
        id = n.parent, times = 1;
        _nodes.erase(it);
    }
}

// The name leads to something else from now on.
void Share::detach(Id directory, std::string_view name) {
    Guard guard(_mutex);
    const auto it = _names.find(key(directory, name));
    if (it == _names.end()) return;
    _nodes.find(it->second)->second.gone = true;
    _names.erase(it);
}

int Share::look(Id id, const std::string& path, struct stat& st) { return result(id == kRoot ? stat(path.c_str(), &st) : lstat(path.c_str(), &st)); }

int Share::lookup(Id directory, std::string_view name, Id& id, struct stat& st) {
    std::string path;
    Paths paths(*this, false);
    const int error = path_in(directory, name, path);
    return error ? error : enter(directory, name, path, id, st);
}

int Share::locate(Id id, Id& directory, std::string& name) {
    Guard guard(_mutex);
    const auto it = _nodes.find(id);
    if (it == _nodes.end()) return EBADF;
    if (id == kRoot) return EBUSY;
    if (it->second.gone) return ENOENT;
    directory = it->second.parent, name = it->second.name;
    return 0;
}

int Share::attributes(Id id, struct stat& st) {
    std::string path;
    Paths paths(*this, false);
    const int error = path_of(id, path);
    if (error != ENOENT) return error ? error : look(id, path, st);
    std::vector<std::weak_ptr<ShareFile>> files;
    {
        Guard guard(_mutex);
        if (const auto it = _nodes.find(id); it != _nodes.end()) files = it->second.files;
    }
    for (const auto& f : files)
        if (const ShareFilePtr open = f.lock()) return result(fstat(open->fd, &st));
    return ENOENT;
}

int Share::change(Id id, const Change& c, const ShareFile* file) {
    std::string path;
    uint32_t kind = 0;
    struct stat st{};
    if (_read_only) return EROFS;
    const bool resized = c.what & kSize && file && file->fd >= 0; // it may have no name any more
    if (resized && ftruncate(file->fd, static_cast<off_t>(c.size)) != 0) return errno;
    if (c.what == (resized ? kSize : 0u)) return 0;
    Paths paths(*this, false);
    if (const int error = path_of(id, path, &kind)) return error;
    if (const int error = look(id, path, st)) return error;
    if ((st.st_mode & S_IFMT) != kind) return ENOENT;
    if (kind == S_IFLNK) return EOPNOTSUPP; // the host would follow it
    if (c.what & kSize && !resized) {
        if (kind != S_IFREG) return kind == S_IFDIR ? EISDIR : EINVAL;
        const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
        const int error = fd < 0 ? errno : result(ftruncate(fd, static_cast<off_t>(c.size)));
        if (fd >= 0) close(fd);
        if (error) return error;
    }
    if (c.what & (kUid | kGid) && chown(path.c_str(), c.what & kUid ? c.uid : st.st_uid, c.what & kGid ? c.gid : st.st_gid) != 0) return errno;
    if (c.what & kMode && chmod(path.c_str(), c.mode & kPermissions) != 0) return errno;
    if (c.what & (kAtime | kMtime)) {
        const timeval times[2] = {{static_cast<time_t>(c.what & kAtime ? c.atime : static_cast<uint64_t>(st.st_atime)), 0},
                                  {static_cast<time_t>(c.what & kMtime ? c.mtime : static_cast<uint64_t>(st.st_mtime)), 0}};
        if (utimes(path.c_str(), times) != 0) return errno;
    }
    return 0;
}

void Share::opened(Id id, const ShareFilePtr& file) {
    Guard guard(_mutex);
    const auto it = _nodes.find(id);
    if (it == _nodes.end()) return;
    auto& files = it->second.files;
    for (size_t i = 0; i < files.size();) {
        if (files[i].expired()) files[i] = files.back(), files.pop_back();
        else ++i;
    }
    files.push_back(file);
}

int Share::open(Id id, int flags, ShareFilePtr& file) {
    std::string path;
    struct stat st{};
    if (_read_only && ((flags & O_ACCMODE) != O_RDONLY || flags & O_TRUNC)) return EROFS;
    Paths paths(*this, false);
    if (const int error = path_of(id, path)) return error;
    if (const int error = look(id, path, st)) return error;
    file = std::make_shared<ShareFile>();
    if (S_ISDIR(st.st_mode)) return (flags & O_ACCMODE) == O_RDONLY ? list(id, path, file->entries) : EISDIR;
    if (!S_ISREG(st.st_mode)) return S_ISLNK(st.st_mode) ? ENOENT : EOPNOTSUPP;
    file->fd = ::open(path.c_str(), (flags & (O_ACCMODE | O_TRUNC)) | O_CLOEXEC);
    if (file->fd < 0) return errno;
    opened(id, file);
    return 0;
}

int Share::own(const std::string& path, uint32_t mode, Owner owner) {
    if (chown(path.c_str(), owner.uid, owner.gid) != 0 && errno != ENOSYS) return errno; // not every file system has owners
    return chmod(path.c_str(), mode & kPermissions) != 0 && errno != ENOSYS ? errno : 0;
}

int Share::create(Id directory, std::string_view name, int flags, uint32_t mode, Owner owner, Id& id, struct stat& st, ShareFilePtr& file) {
    std::string path;
    if (_read_only) return EROFS;
    Paths paths(*this, true);
    if (const int error = path_in(directory, name, path)) return error;
    const bool exists = lstat(path.c_str(), &st) == 0;
    if (exists && (flags & O_EXCL || !S_ISREG(st.st_mode))) return EEXIST;
    file = std::make_shared<ShareFile>(::open(path.c_str(), (flags & (O_ACCMODE | O_TRUNC)) | O_CLOEXEC | (exists ? 0 : O_CREAT | O_EXCL), 0600));
    if (file->fd < 0) return errno;
    int error = exists ? 0 : own(path, mode, owner);
    if (!error) error = enter(directory, name, path, id, st);
    if (!error) opened(id, file);
    return error;
}

int Share::make_directory(Id directory, std::string_view name, uint32_t mode, Owner owner, Id& id, struct stat& st) {
    std::string path;
    if (_read_only) return EROFS;
    Paths paths(*this, true);
    if (const int error = path_in(directory, name, path)) return error;
    if (mkdir(path.c_str(), mode & 0777u) != 0) return errno;
    if (const int error = own(path, mode, owner)) return error;
    return enter(directory, name, path, id, st);
}

int Share::make_link(Id directory, std::string_view name, const std::string& target, Id& id, struct stat& st) {
    std::string path;
    if (_read_only) return EROFS;
    Paths paths(*this, true);
    if (const int error = path_in(directory, name, path)) return error;
    if (symlink(target.c_str(), path.c_str()) != 0) return errno;
    return enter(directory, name, path, id, st);
}

int Share::read_link(Id id, std::string& target) {
    std::string path;
    Paths paths(*this, false);
    if (const int error = path_of(id, path)) return error;
    target.resize(abi::kPathMax);
    const ssize_t n = readlink(path.c_str(), target.data(), target.size());
    if (n < 0) return errno;
    target.resize(static_cast<size_t>(n));
    return 0;
}

int Share::remove(Id directory, std::string_view name, bool is_directory) {
    std::string path;
    if (_read_only) return EROFS;
    Paths paths(*this, true);
    if (const int error = path_in(directory, name, path)) return error;
    if ((is_directory ? rmdir(path.c_str()) : unlink(path.c_str())) != 0) return errno;
    detach(directory, name);
    return 0;
}

int Share::rename(Id from, std::string_view name, Id to, std::string_view new_name, bool replace) {
    std::string old_path, new_path;
    struct stat st{};
    if (_read_only) return EROFS;
    Paths paths(*this, true);
    if (const int error = path_in(from, name, old_path)) return error;
    if (const int error = path_in(to, new_name, new_path)) return error;
    if (old_path == new_path) return 0;
    if (new_path.size() > old_path.size() && new_path[old_path.size()] == '/' && new_path.compare(0, old_path.size(), old_path) == 0) return EINVAL;
    if (!replace && lstat(new_path.c_str(), &st) == 0) return EEXIST;
    if (::rename(old_path.c_str(), new_path.c_str()) != 0) return errno;
    detach(to, new_name);
    Id left = 0;
    {
        Guard guard(_mutex);
        const auto it = _names.find(key(from, name));
        if (it == _names.end()) return 0;
        const Id id = it->second;
        Node& n = _nodes.find(id)->second;
        _names.erase(it);
        const auto parent = _nodes.find(to);
        if (parent == _nodes.end()) { // forgotten meanwhile
            n.gone = true;
            return 0;
        }
        ++parent->second.refs;
        left = from;
        n.parent = to, n.name = std::string(new_name);
        _names.emplace(key(to, new_name), id);
    }
    forget(left);
    return 0;
}

int Share::list(Id id, const std::string& path, std::vector<ShareEntry>& entries) {
    struct stat st{};
    if (const int error = look(id, path, st)) return error;
    DIR* d = opendir(path.c_str());
    if (!d) return errno;
    entries.push_back({".", st.st_ino, st.st_mode});
    if (id != kRoot) (void)stat((path + "/..").c_str(), &st);
    entries.push_back({"..", st.st_ino, S_IFDIR});
    const std::string prefix = path == "/" ? path : path + "/";
    while (const dirent* e = readdir(d))
        if (is_name(e->d_name) && lstat((prefix + e->d_name).c_str(), &st) == 0) entries.push_back({e->d_name, st.st_ino, st.st_mode});
    closedir(d);
    return 0;
}

ShareFile::~ShareFile() {
    if (fd >= 0) close(fd);
}

int64_t ShareFile::transfer(const Chain& chain, bool in, size_t from, size_t n, uint64_t at) const {
    if (fd < 0) return -EBADF;
    size_t done = 0;
    int error = 0;
    chain.each(in, from, n, [&](uint8_t* data, size_t part) {
        const ssize_t r = in ? pread(fd, data, part, static_cast<size_t>(at + done)) : pwrite(fd, data, part, static_cast<size_t>(at + done));
        if (r < 0) error = errno;
        else done += static_cast<size_t>(r);
        return r == static_cast<ssize_t>(part);
    });
    return error && !done ? -error : static_cast<int64_t>(done);
}

int share_open_flags(uint32_t v) {
    constexpr uint32_t kAccess = 3, kExclusive = 0200, kTruncate = 01000;
    constexpr int kModes[] = {O_RDONLY, O_WRONLY, O_RDWR, O_RDWR};
    return kModes[v & kAccess] | (v & kExclusive ? O_EXCL : 0) | (v & kTruncate ? O_TRUNC : 0);
}

// Only the root of a file system of the host has the file with the numbers.
int Share::space(abi::FsSpace& space) {
    for (std::string at = _directory;; at.resize(at.rfind('/'))) {
        const int fd = ::open((at + "/" + usr::kFsSpaceName).c_str(), O_RDONLY | O_CLOEXEC);
        const bool ok = fd >= 0 && read(fd, &space, sizeof(space)) == sizeof(space) && space.block_size;
        if (fd >= 0) close(fd);
        if (ok) return 0;
        if (at.rfind('/') == at.npos) return ENOSYS;
    }
}

} // namespace vrtl
