#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
// Shared, cancellable LAN transport for the script-facing Browser and chat APIs.
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>
#endif
#include <array>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <mbedtls/sha256.h>
namespace LAN {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket Invalid = INVALID_SOCKET;
inline void Close(Socket s) {
    if (s != Invalid)
        closesocket(s);
}
inline bool Again() {
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
inline void Nonblock(Socket s) {
    u_long v = 1;
    if (ioctlsocket(s, FIONBIO, &v))
        throw std::runtime_error("Cannot configure socket");
}
#else
using Socket = int;
constexpr Socket Invalid = -1;
inline void Close(Socket s) {
    if (s != Invalid)
        ::close(s);
}
inline bool Again() {
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS || errno == EINTR;
}
inline void Nonblock(Socket s) {
    if (fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK) < 0)
        throw std::runtime_error("Cannot configure socket");
}
#endif
struct Connection {
    Socket socket = Invalid;
    std::atomic<bool> &cancel;
    Connection(Socket s, std::atomic<bool> &c) : socket(s), cancel(c) {}
    ~Connection() { Close(socket); }
    Connection(const Connection &) = delete;
    bool Ready(bool write, int ms) {
        if (cancel.load())
            throw std::runtime_error("Cancelled");
        fd_set set;
        FD_ZERO(&set);
        FD_SET(socket, &set);
        timeval t{ms / 1000, (ms % 1000) * 1000};
        int result = select(int(socket + 1), write ? nullptr : &set, write ? &set : nullptr, nullptr, &t);
        if (result < 0)
            throw std::runtime_error("Socket connection failed");
        return result > 0;
    }
    void Bytes(void *data, size_t size, bool write) {
        auto deadline = Clock::now() + std::chrono::seconds(30);
        char *bytes = static_cast<char *>(data);
        while (size) {
            if (!Ready(write, 100)) {
                if (Clock::now() > deadline)
                    throw std::runtime_error("Peer timed out");
                continue;
            }
            int chunk = int(std::min<size_t>(size, 65536));
#ifdef _WIN32
            int n = write ? send(socket, bytes, chunk, 0) : recv(socket, bytes, chunk, 0);
#else
            int n =
                write ? int(send(socket, bytes, chunk, MSG_NOSIGNAL)) : int(recv(socket, bytes, chunk, 0));
#endif
            if (n < 0 && Again())
                continue;
            if (n <= 0)
                throw std::runtime_error("Peer disconnected");
            bytes += n;
            size -= size_t(n);
            deadline = Clock::now() + std::chrono::seconds(30);
        }
    }
    void Put(const void *p, size_t n) { Bytes(const_cast<void *>(p), n, true); }
    void Get(void *p, size_t n) { Bytes(p, n, false); }
    void Number(uint64_t value, int count) {
        unsigned char data[8];
        for (int i = count - 1; i >= 0; --i) {
            data[i] = static_cast<unsigned char>(value & 255);
            value >>= 8;
        }
        Put(data, size_t(count));
    }
    uint64_t Number(int count) {
        unsigned char data[8];
        Get(data, size_t(count));
        uint64_t value = 0;
        for (int i = 0; i < count; ++i)
            value = (value << 8) | data[i];
        return value;
    }
    void Text(const std::string &text) {
        Number(text.size(), 4);
        Put(text.data(), text.size());
    }
    std::string Text(size_t limit) {
        auto n = Number(4);
        if (n > limit)
            throw std::runtime_error("Protocol field is too large");
        std::string text(size_t(n), '\0');
        Get(text.data(), text.size());
        return text;
    }
};
inline sockaddr_in Address(const std::string &ip, int port) {
    if (port < 1 || port > 65535)
        throw std::runtime_error("Port must be between 1 and 65535");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, ip.c_str(), &address.sin_addr) != 1)
        throw std::runtime_error("Enter an IPv4 address, for example 192.168.1.10");
    return address;
}
inline Socket Dial(const std::string &ip, int port, std::atomic<bool> &cancel) {
    auto address = Address(ip, port);
    Socket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == Invalid)
        throw std::runtime_error("Cannot create connection");
    try {
        Nonblock(s);
        int result = connect(s, reinterpret_cast<sockaddr *>(&address), sizeof(address));
        if (result != 0 && !Again())
            throw std::runtime_error("Cannot connect to the other computer");
        if (result != 0) {
            auto deadline = Clock::now() + std::chrono::seconds(5);
            Connection wait(s, cancel);
            wait.socket = Invalid;
            for (;;) {
                wait.socket = s;
                bool ready;
                try {
                    ready = wait.Ready(true, 100);
                } catch (...) {
                    wait.socket = Invalid;
                    throw;
                }
                wait.socket = Invalid;
                if (ready)
                    break;
                if (Clock::now() > deadline)
                    throw std::runtime_error("Connection timed out; check the IP, sharing port and firewall");
            }
            int error = 0;
#ifdef _WIN32
            int length = sizeof(error);
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &length);
#else
            socklen_t length = sizeof(error);
            getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &length);
#endif
            if (error)
                throw std::runtime_error("Cannot connect; start sharing on the other computer first");
        }
        return s;
    } catch (...) {
        Close(s);
        throw;
    }
}
inline Socket Listen(int port) {
    auto address = Address("0.0.0.0", port);
    Socket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == Invalid)
        throw std::runtime_error("Cannot create listener");
    try {
#ifdef _WIN32
        int exclusive = 1;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char *>(&exclusive),
                   sizeof(exclusive));
#else
        int reuse = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
        if (bind(s, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || listen(s, 8) != 0)
            throw std::runtime_error("Cannot listen on this port; it may already be in use");
        Nonblock(s);
        return s;
    } catch (...) {
        Close(s);
        throw;
    }
}
struct Hash {
    mbedtls_sha256_context context;
    Hash() {
        mbedtls_sha256_init(&context);
        if (mbedtls_sha256_starts(&context, 0))
            throw std::runtime_error("Cannot initialize SHA-256");
    }
    ~Hash() { mbedtls_sha256_free(&context); }
    void Add(const void *data, size_t n) {
        if (mbedtls_sha256_update(&context, static_cast<const unsigned char *>(data), n))
            throw std::runtime_error("SHA-256 failed");
    }
    std::array<unsigned char, 32> Finish() {
        std::array<unsigned char, 32> out{};
        if (mbedtls_sha256_finish(&context, out.data()))
            throw std::runtime_error("SHA-256 failed");
        return out;
    }
};
constexpr uint64_t MaxFile = 8ull * 1024 * 1024 * 1024;
inline bool Equal(const std::string &a, const std::string &b) {
    unsigned diff = unsigned(a.size() ^ b.size());
    for (size_t i = 0; i < std::max(a.size(), b.size()); ++i)
        diff |= unsigned((i < a.size() ? a[i] : 0) ^ (i < b.size() ? b[i] : 0));
    return diff == 0;
}
inline void Token(const std::string &t) {
    if (t.size() < 8 || t.size() > 128)
        throw std::runtime_error("Use an access code of 8 to 128 characters");
}
inline fs::path Contained(const fs::path &root, const std::string &relative) {
    if (relative.size() > 4096 || relative.find('\\') != std::string::npos ||
        relative.find(':') != std::string::npos || relative.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid remote path");
    auto path = fs::u8path(relative);
    if (path.is_absolute() || path.has_root_name())
        throw std::runtime_error("Only shared-folder-relative paths are allowed");
    auto result = root;
    for (const auto &part : path) {
        if (part == "..")
            throw std::runtime_error("Parent traversal is not allowed");
        if (part == ".")
            continue;
        result /= part;
        if (fs::is_symlink(fs::symlink_status(result)))
            throw std::runtime_error("Symbolic links are not shared");
    }
    auto canonical = fs::canonical(result);
    auto rel = canonical.lexically_relative(root);
    if (rel.empty() && canonical != root)
        throw std::runtime_error("Path is outside shared folder");
    for (const auto &p : rel)
        if (p == "..")
            throw std::runtime_error("Path is outside shared folder");
    return canonical;
}
struct Entry {
    std::string name, path;
    bool directory = false;
    uint64_t size = 0;
};
inline std::string Display(std::string text) {
    for (char &c : text)
        if (c == '|' || c == '#' || static_cast<unsigned char>(c) < 32)
            c = '_';
    return text;
}
struct Job {
    std::mutex mutex;
    std::thread worker;
    std::atomic<bool> cancel{false}, busy{false};
    std::string state = "IDLE", status = "Ready", error;
    uint64_t bytes = 0, total = 0;
    ~Job() { Stop(); }
    void Stop() {
        cancel = true;
        if (worker.joinable())
            worker.join();
        busy = false;
    }
    void Set(std::string s, std::string message) {
        std::lock_guard<std::mutex> l(mutex);
        state = std::move(s);
        status = std::move(message);
        if (state == "ERROR")
            error = status;
    }
    void Progress(uint64_t n, uint64_t all) {
        std::lock_guard<std::mutex> l(mutex);
        bytes = n;
        total = all;
        status = "Downloading: " + std::to_string(n) + " / " + std::to_string(all) + " bytes";
    }
    bool Start(const std::function<void()> &operation) {
        if (busy)
            return false;
        if (worker.joinable())
            worker.join();
        cancel = false;
        busy = true;
        {
            std::lock_guard<std::mutex> l(mutex);
            error.clear();
            bytes = total = 0;
            state = "CONNECTING";
            status = "Connecting...";
        }
        worker = std::thread([this, operation] {
            try {
                operation();
            } catch (const std::exception &e) {
                std::lock_guard<std::mutex> l(mutex);
                state = cancel ? "CANCELLED" : "ERROR";
                error = cancel ? "Cancelled" : e.what();
                status = error;
            }
            busy = false;
        });
        return true;
    }
    std::string Value(const std::string &key) {
        std::lock_guard<std::mutex> l(mutex);
        if (key == "Busy")
            return busy ? "1" : "0";
        if (key == "State")
            return state;
        if (key == "Status")
            return status;
        if (key == "Error")
            return error;
        if (key == "Bytes")
            return std::to_string(bytes);
        if (key == "Total")
            return std::to_string(total);
        if (key == "Progress")
            return state == "COMPLETE" ? "100" : std::to_string(total ? int(bytes * 100 / total) : 0);
        return "";
    }
};
struct Share {
    Job job;
    fs::path root;
    std::string token;
    void Stop() {
        job.Stop();
        job.Set("STOPPED", "Sharing stopped");
    }
    bool Start(const std::string &folder, int port, const std::string &code) {
        Stop();
        try {
            Token(code);
            root = fs::canonical(fs::u8path(folder));
            if (!fs::is_directory(root))
                throw std::runtime_error("Choose an existing folder to share");
            token = code;
            Socket listener = Listen(port);
            job.Start([this, listener, port] {
                Connection listening(listener, job.cancel);
                job.Set("LISTENING", "Sharing selected folder on TCP port " + std::to_string(port));
                while (!job.cancel) {
                    if (!listening.Ready(false, 100))
                        continue;
                    Socket peer = accept(listener, nullptr, nullptr);
                    if (peer == Invalid)
                        continue;
                    Nonblock(peer);
                    Connection wire(peer, job.cancel);
                    try {
                        char magic[8];
                        wire.Get(magic, 8);
                        if (std::string(magic, 8) != "APRSHR1\n")
                            throw std::runtime_error("Unknown sharing protocol");
                        auto suppliedCode = wire.Text(128);
                        char command;
                        wire.Get(&command, 1);
                        auto requestedPath = wire.Text(4096);
                        if (!Equal(suppliedCode, token))
                            throw std::runtime_error("Access code rejected");
                        auto path = Contained(root, requestedPath);
                        if (command == 'L') {
                            if (!fs::is_directory(path))
                                throw std::runtime_error("This is not a folder");
                            std::vector<Entry> entries;
                            for (const auto &e : fs::directory_iterator(path)) {
                                auto s = e.symlink_status();
                                if (fs::is_symlink(s) || (!fs::is_directory(s) && !fs::is_regular_file(s)))
                                    continue;
                                if (entries.size() >= 4096)
                                    throw std::runtime_error("This folder has more than 4096 entries");
                                entries.push_back({e.path().filename().u8string(),
                                                   e.path().lexically_relative(root).generic_u8string(),
                                                   fs::is_directory(s),
                                                   fs::is_regular_file(s) ? e.file_size() : 0});
                            }
                            std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
                                if (a.directory != b.directory)
                                    return a.directory > b.directory;
                                return a.name < b.name;
                            });
                            wire.Number(1, 1);
                            wire.Text(path == root ? "" : path.lexically_relative(root).generic_u8string());
                            wire.Number(entries.size(), 4);
                            for (auto &e : entries) {
                                wire.Text(e.name);
                                wire.Number(e.directory ? 1 : 0, 1);
                                wire.Number(e.size, 8);
                            }
                            job.Set("LISTENING", "Folder listing sent; sharing remains active");
                        } else if (command == 'G') {
                            if (!fs::is_regular_file(path))
                                throw std::runtime_error("Choose a regular file");
                            uint64_t size = fs::file_size(path);
                            if (size > MaxFile)
                                throw std::runtime_error("Maximum download size is 8 GiB");
                            std::ifstream file(path, std::ios::binary);
                            if (!file)
                                throw std::runtime_error("Cannot read this file");
                            wire.Number(1, 1);
                            wire.Number(size, 8);
                            Hash hash;
                            std::array<char, 65536> buffer;
                            uint64_t remaining = size;
                            job.Set("SENDING", "Sending " + Display(path.filename().u8string()));
                            while (remaining) {
                                size_t n = size_t(std::min<uint64_t>(remaining, buffer.size()));
                                file.read(buffer.data(), std::streamsize(n));
                                if (size_t(file.gcount()) != n)
                                    throw std::runtime_error("File changed or could not be read");
                                hash.Add(buffer.data(), n);
                                wire.Put(buffer.data(), n);
                                remaining -= n;
                            }
                            auto digest = hash.Finish();
                            wire.Put(digest.data(), digest.size());
                            if (wire.Number(1) != 1)
                                throw std::runtime_error("Receiver could not save the file");
                            job.Set("LISTENING", "Download delivered and verified; sharing remains active");
                        } else
                            throw std::runtime_error("Unknown sharing request");
                    } catch (const std::exception &e) {
                        try {
                            wire.Number(0, 1);
                            wire.Text(e.what());
                        } catch (...) {
                        }
                        if (!job.cancel)
                            job.Set("LISTENING", std::string("Request failed: ") + e.what());
                    }
                }
            });
            return true;
        } catch (const std::exception &e) {
            std::lock_guard<std::mutex> l(job.mutex);
            job.state = "ERROR";
            job.status = job.error = e.what();
            return false;
        }
    }
};
struct Output {
    fs::path temporary, final;
    FILE *file = nullptr;
    bool committed = false;
    explicit Output(const fs::path &target) : final(target) {
#ifdef _WIN32
        auto name = target.filename().u8string();
        auto stem = name.substr(0, name.find('.'));
        std::transform(stem.begin(), stem.end(), stem.begin(),
                       [](unsigned char c) { return char(std::toupper(c)); });
        if (name.find_first_of("<>:\"/\\|?*") != std::string::npos ||
            (!name.empty() && (name.back() == '.' || name.back() == ' ')) ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }) || stem == "CON" ||
            stem == "PRN" || stem == "AUX" || stem == "NUL" ||
            (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) && stem[3] >= '1' &&
             stem[3] <= '9'))
            throw std::runtime_error("This filename cannot be saved on Windows");
#endif
        if (target.filename().empty() || !fs::is_directory(target.parent_path()))
            throw std::runtime_error("Choose an existing download folder");
        if (fs::exists(target) || fs::is_symlink(fs::symlink_status(target)))
            throw std::runtime_error("A file with this name already exists; choose another download folder");
        static std::atomic<unsigned> next{0};
        temporary = target.parent_path() /
                    fs::u8path(".appeal-download-" + std::to_string(Clock::now().time_since_epoch().count()) +
                               "-" + std::to_string(next++) + ".part");
#ifdef _WIN32
        HANDLE h = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Cannot create download file");
        int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_WRONLY | _O_BINARY);
        if (fd < 0) {
            CloseHandle(h);
            std::error_code ignored;
            fs::remove(temporary, ignored);
            throw std::runtime_error("Cannot open download stream");
        }
        file = _fdopen(fd, "wb");
        if (!file)
            _close(fd);
#else
        int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            file = fdopen(fd, "wb");
            if (!file)
                close(fd);
        }
#endif
        if (!file) {
            std::error_code e;
            fs::remove(temporary, e);
            throw std::runtime_error("Cannot create download file");
        }
    }
    void Write(const void *p, size_t n) {
        if (fwrite(p, 1, n, file) != n)
            throw std::runtime_error("Cannot write download; check available disk space");
    }
    void Commit() {
        if (fflush(file))
            throw std::runtime_error("Cannot flush downloaded file");
        int closed = fclose(file);
        file = nullptr;
        if (closed)
            throw std::runtime_error("Cannot close downloaded file");
#ifdef _WIN32
        if (!MoveFileExW(temporary.c_str(), final.c_str(), 0))
            throw std::runtime_error("Cannot finish download; destination may already exist");
#else
        // Unlike a hard-link-only publication, this also works on FAT/USB volumes.
        // Both paths preserve an existing destination, including creation races.
        if (syscall(SYS_renameat2, AT_FDCWD, temporary.c_str(), AT_FDCWD, final.c_str(), RENAME_NOREPLACE) !=
            0) {
            const int rename_error = errno;
            if ((rename_error != ENOSYS && rename_error != EINVAL && rename_error != EOPNOTSUPP) ||
                link(temporary.c_str(), final.c_str()) != 0)
                throw std::runtime_error("Cannot finish download; destination may already exist");
            unlink(temporary.c_str());
        }
#endif
        committed = true;
    }
    ~Output() {
        if (file)
            fclose(file);
        if (!committed) {
            std::error_code e;
            fs::remove(temporary, e);
        }
    }
};
inline void Hello(Connection &wire, const std::string &token, char command, const std::string &path) {
    wire.Put("APRSHR1\n", 8);
    wire.Text(token);
    wire.Put(&command, 1);
    wire.Text(path);
    if (wire.Number(1) != 1)
        throw std::runtime_error(wire.Text(4096));
}
struct Remote {
    Job job;
    std::mutex entriesMutex;
    std::vector<Entry> entries;
    std::string current;
    bool List(std::string ip, int port, std::string code, std::string path) {
        if (job.busy)
            return false;
        {
            std::lock_guard<std::mutex> l(entriesMutex);
            entries.clear();
        }
        return job.Start([=] {
            Token(code);
            Connection wire(Dial(ip, port, job.cancel), job.cancel);
            Hello(wire, code, 'L', path);
            auto directory = wire.Text(4096);
            auto count = wire.Number(4);
            if (count > 4096)
                throw std::runtime_error("Too many remote entries");
            std::vector<Entry> values;
            for (uint64_t i = 0; i < count; ++i) {
                auto name = wire.Text(1024);
                auto child = fs::u8path(name);
                if (name.empty() || child.filename() != child || name == "." || name == ".." ||
                    name.find_first_of("\\/:") != std::string::npos || name.find('\0') != std::string::npos)
                    throw std::runtime_error("Invalid remote filename");
                bool folder = wire.Number(1) != 0;
                auto size = wire.Number(8);
                values.push_back({name, directory.empty() ? name : directory + "/" + name, folder, size});
            }
            {
                std::lock_guard<std::mutex> l(entriesMutex);
                entries = std::move(values);
                current = directory;
            }
            job.Set("LIST_READY", "Folder loaded. Select a folder to open, or a file to download.");
        });
    }
    bool Download(std::string ip, int port, std::string code, std::string path, std::string destination) {
        return job.Start([=] {
            Token(code);
            Connection wire(Dial(ip, port, job.cancel), job.cancel);
            Hello(wire, code, 'G', path);
            uint64_t size = wire.Number(8);
            if (size > MaxFile)
                throw std::runtime_error("Maximum download size is 8 GiB");
            Output file(fs::absolute(fs::u8path(destination)));
            Hash hash;
            std::array<char, 65536> buffer;
            uint64_t done = 0;
            job.Set("DOWNLOADING", "Downloading...");
            job.Progress(0, size);
            while (done < size) {
                auto n = size_t(std::min<uint64_t>(size - done, buffer.size()));
                wire.Get(buffer.data(), n);
                file.Write(buffer.data(), n);
                hash.Add(buffer.data(), n);
                done += n;
                job.Progress(done, size);
            }
            std::array<unsigned char, 32> expected;
            wire.Get(expected.data(), expected.size());
            if (expected != hash.Finish())
                throw std::runtime_error("SHA-256 mismatch; incomplete download removed");
            if (job.cancel)
                throw std::runtime_error("Cancelled");
            file.Commit();
            try {
                wire.Number(1, 1);
            } catch (...) {
            }
            job.Set("COMPLETE", "Download complete; SHA-256 verified. Saved to " + destination);
        });
    }
    std::string Items() {
        std::lock_guard<std::mutex> l(entriesMutex);
        std::string out;
        size_t index = 0;
        for (auto &e : entries) {
            if (!out.empty())
                out += '|';
            out += (e.directory ? "[folder] " : "[file] ") + Display(e.name) + "##remote-entry-" +
                   std::to_string(index++);
        }
        return out;
    }
    std::string EntryValue(int index, const std::string &field) {
        std::lock_guard<std::mutex> l(entriesMutex);
        if (index < 0 || size_t(index) >= entries.size())
            return "";
        auto &e = entries[size_t(index)];
        if (field == "Path")
            return e.path;
        if (field == "Name")
            return e.name;
        if (field == "Type")
            return e.directory ? "Folder" : "File";
        if (field == "Size")
            return std::to_string(e.size);
        return "";
    }
    std::string Directory(bool parent) {
        std::lock_guard<std::mutex> l(entriesMutex);
        return parent ? fs::u8path(current).parent_path().generic_u8string() : current;
    }
};
// Chat serving uses nonblocking per-peer queues, so a slow reader cannot stall the room.
struct Room {
    Job job;
    struct Peer {
        Socket socket = Invalid;
        std::string input, output;
    };
    struct Peers {
        std::vector<Peer> values;
        ~Peers() {
            for (auto &p : values)
                LAN::Close(p.socket);
        }
    };
    struct View : Connection {
        using Connection::Connection;
        ~View() { socket = Invalid; }
    };
    void Stop() {
        job.Stop();
        job.Set("STOPPED", "Chat hosting stopped");
    }
    bool Start(int port) {
        Stop();
        try {
            Socket listener = Listen(port);
            return job.Start([this, listener] {
                Connection listening(listener, job.cancel);
                Peers peers;
                job.Set("LISTENING", "Chatroom is open");
                while (!job.cancel) {
                    if (listening.Ready(false, 10)) {
                        Socket socket = accept(listener, nullptr, nullptr);
                        if (socket != Invalid) {
                            if (peers.values.size() >= 32)
                                LAN::Close(socket);
                            else {
                                Nonblock(socket);
                                peers.values.push_back({socket, "", ""});
                            }
                        }
                    }
                    for (auto &peer : peers.values) {
                        View view(peer.socket, job.cancel);
                        if (view.Ready(false, 0)) {
                            char data[4096];
                            int n = int(recv(peer.socket, data, sizeof(data), 0));
                            if (n <= 0) {
                                if (n < 0 && Again())
                                    continue;
                                LAN::Close(peer.socket);
                                peer.socket = Invalid;
                                continue;
                            }
                            peer.input.append(data, size_t(n));
                            if (peer.input.size() > 8192) {
                                LAN::Close(peer.socket);
                                peer.socket = Invalid;
                                continue;
                            }
                            size_t end;
                            while ((end = peer.input.find('\n')) != std::string::npos) {
                                auto message = peer.input.substr(0, end + 1);
                                peer.input.erase(0, end + 1);
                                for (auto &other : peers.values)
                                    if (other.socket != Invalid)
                                        other.output += message;
                            }
                        }
                    }
                    for (auto &peer : peers.values) {
                        if (peer.socket == Invalid)
                            continue;
                        if (peer.output.size() > 65536) {
                            LAN::Close(peer.socket);
                            peer.socket = Invalid;
                            continue;
                        }
                        View view(peer.socket, job.cancel);
                        if (!peer.output.empty() && view.Ready(true, 0)) {
#ifdef _WIN32
                            int n = send(peer.socket, peer.output.data(), int(peer.output.size()), 0);
#else
                            int n =
                                int(send(peer.socket, peer.output.data(), peer.output.size(), MSG_NOSIGNAL));
#endif
                            if (n > 0)
                                peer.output.erase(0, size_t(n));
                            else if (n == 0 || !Again()) {
                                LAN::Close(peer.socket);
                                peer.socket = Invalid;
                            }
                        }
                    }
                    peers.values.erase(std::remove_if(peers.values.begin(), peers.values.end(),
                                                      [](const Peer &p) { return p.socket == Invalid; }),
                                       peers.values.end());
                }
            });
        } catch (const std::exception &e) {
            job.Set("ERROR", e.what());
            return false;
        }
    }
};
struct Chat {
    Job job;
    std::mutex mutex;
    std::deque<std::string> outgoing, lines;
    std::string name;
    void Add(std::string text) {
        std::lock_guard<std::mutex> l(mutex);
        lines.push_back(std::move(text));
        while (lines.size() > 200)
            lines.pop_front();
    }
    void Close() {
        job.Stop();
        {
            std::lock_guard<std::mutex> l(mutex);
            outgoing.clear();
        }
        job.Set("DISCONNECTED", "Disconnected");
    }
    bool Join(std::string ip, int port, std::string user) {
        Close();
        if (user.empty() || user.size() > 32 || user.find_first_of("\r\n") != std::string::npos) {
            job.Set("ERROR", "Enter a name of 1 to 32 characters");
            return false;
        }
        name = user;
        return job.Start([=] {
            Connection wire(Dial(ip, port, job.cancel), job.cancel);
            job.Set("CONNECTED", "Connected to chatroom");
            Add("Connected as " + user);
            std::string buffer;
            while (!job.cancel) {
                std::string send;
                {
                    std::lock_guard<std::mutex> l(mutex);
                    if (!outgoing.empty()) {
                        send = outgoing.front();
                        outgoing.pop_front();
                    }
                }
                if (!send.empty()) {
                    send = user + ": " + send + "\n";
                    wire.Put(send.data(), send.size());
                }
                if (wire.Ready(false, 20)) {
                    char data[4096];
#ifdef _WIN32
                    int n = recv(wire.socket, data, sizeof(data), 0);
#else
                    int n = int(recv(wire.socket, data, sizeof(data), 0));
#endif
                    if (n <= 0) {
                        if (n < 0 && Again())
                            continue;
                        throw std::runtime_error("Chat server disconnected");
                    }
                    buffer.append(data, size_t(n));
                    if (buffer.size() > 65536)
                        throw std::runtime_error("Chat message is too large");
                    size_t end;
                    while ((end = buffer.find('\n')) != std::string::npos) {
                        auto text = buffer.substr(0, end);
                        if (!text.empty() && text.back() == '\r')
                            text.pop_back();
                        Add(text);
                        buffer.erase(0, end + 1);
                    }
                }
            }
        });
    }
    bool Send(const std::string &text) {
        if (job.Value("State") != "CONNECTED" || text.empty() || text.size() > 4000 ||
            text.find_first_of("\r\n") != std::string::npos)
            return false;
        std::lock_guard<std::mutex> l(mutex);
        if (outgoing.size() >= 64)
            return false;
        outgoing.push_back(text);
        return true;
    }
    std::string Log() {
        std::lock_guard<std::mutex> l(mutex);
        std::string text;
        for (auto &line : lines)
            text += line + "\n";
        return text;
    }
};
static Room room;
static Share share;
static Remote remote;
static Chat chat;
inline void Stop() {
    chat.Close();
    room.Stop();
    remote.job.Stop();
    share.Stop();
}
} // namespace LAN
