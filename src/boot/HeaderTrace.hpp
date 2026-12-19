#pragma once

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/BLAKE3.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/VirtualFileSystem.h>

#include "HeaderDependencies.hpp"

namespace AOO::Boot {
    // Observe the same VFS operations that Clang performed, including negative
    // probes. Replay raw path spellings; lexical normalization can change the
    // meaning of ".." following a symlink.
    class HeaderTrace {
        using Path = std::filesystem::path;
        using Status = llvm::vfs::Status;
        using File = llvm::vfs::File;
        using FileSystem = llvm::vfs::FileSystem;
        using UID = llvm::sys::fs::UniqueID;
        using Digest = llvm::BLAKE3Result<32>;

        struct Stat {
            std::error_code error;
            UID id{0, 0};
            llvm::sys::TimePoint<> modified{};
            std::uint64_t size = 0;
            llvm::sys::fs::file_type type{};
            llvm::sys::fs::perms permissions{};
            std::string externalName;

            inline explicit Stat(const llvm::ErrorOr<Status>& status) : error(status.getError()) {
                if (!status) return;
                id = status->getUniqueID();
                type = status->getType();
                if (!status->isDirectory()) {
                    modified = status->getLastModificationTime();
                    size = status->getSize();
                }
                permissions = status->getPermissions();
                if (status->ExposesExternalVFSPath) externalName = status->getName().str();
            }

            inline bool operator==(const Stat&) const = default;
        };

        struct Read {
            std::string name;
            std::int64_t size;
            std::size_t bytesRead;
            Digest bytes;
            inline bool operator==(const Read&) const = default;
        };

        struct RealPath {
            std::error_code error;
            std::string path;
            inline bool operator==(const RealPath&) const = default;
        };

        struct Probe {
            std::optional<Stat> status, opened;
            std::optional<Read> read;
            std::optional<RealPath> real, fileName;
        };

        // Overlay nodes are allocated fresh IDs. Preserve their alias
        // equivalence classes while comparing physical file IDs exactly.
        struct Compare {
            std::uint64_t virtualDevice;
            std::map<UID, UID> forward, backward;

            inline bool equal(const Stat& expected, Stat actual) {
                if (expected.error || actual.error) return expected.error == actual.error;
                const bool overlay = expected.id.getDevice() == virtualDevice;
                if (overlay != (actual.id.getDevice() == virtualDevice)) return false;
                if (overlay) {
                    const auto from = forward.try_emplace(expected.id, actual.id).first;
                    const auto to = backward.try_emplace(actual.id, expected.id).first;
                    if (from->second != actual.id || to->second != expected.id) return false;
                    actual.id = expected.id;
                }
                return expected == actual;
            }
        };

        static inline Digest digest(llvm::MemoryBuffer& buffer) {
            const auto bytes = buffer.getBuffer();
            return llvm::BLAKE3::hash({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
        }

        inline static bool missing(std::error_code error) {
            return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
        }

        template <typename T>
        inline void remember(std::optional<T>& slot, T value) {
            if (slot && *slot != value) valid = false;
            else slot = std::move(value);
        }

        inline void record(const std::string& name, const llvm::ErrorOr<Status>& result, bool opened) {
            auto& probe = probes[name];
            if (!result || !result->isDirectory()) paths.insert(name);
            else directories.insert(name);
            if ((!result && !missing(result.getError())) || (result && !result->isRegularFile() && !result->isDirectory()))
                valid = false;
            remember(opened ? probe.opened : probe.status, Stat(result));
        }

        inline void recordRead(const std::string& path, const llvm::Twine& name, std::int64_t size, llvm::MemoryBuffer& buffer) {
            remember(probes[path].read, Read{name.str(), size, buffer.getBufferSize(), digest(buffer)});
        }

        class TrackedFile final : public File {
            HeaderTrace& trace;
            std::string path;
            std::unique_ptr<File> file;

        public:
            inline TrackedFile(HeaderTrace& trace, std::string path, std::unique_ptr<File> file) :
                trace(trace), path(std::move(path)), file(std::move(file)) {}

            inline llvm::ErrorOr<Status> status() override {
                auto result = file->status();
                trace.record(path, result, true);
                return result;
            }

            inline llvm::ErrorOr<std::string> getName() override {
                auto result = file->getName();
                trace.remember(trace.probes[path].fileName, RealPath{result.getError(), result ? *result : std::string{}});
                return result;
            }

            inline llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> getBuffer(const llvm::Twine& name,
                std::int64_t size, bool /*nullTerminator*/, bool /*volatileFile*/) override {
                // Force a private buffer for the captured bytes. This keeps the
                // AST's SourceManager independent of subsequent disk writes.
                auto result = file->getBuffer(name, size, true, true);
                if (result) trace.recordRead(path, name, size, **result);
                else trace.valid = false;
                return result;
            }

            inline std::error_code close() override { return file->close(); }
        };

    public:
        class FileSystemView final : public llvm::vfs::ProxyFileSystem {
            HeaderTrace& trace;

        public:
            inline FileSystemView(llvm::IntrusiveRefCntPtr<FileSystem> fs, HeaderTrace& trace) :
                ProxyFileSystem(std::move(fs)), trace(trace) {}

            inline llvm::ErrorOr<Status> status(const llvm::Twine& path) override {
                auto result = ProxyFileSystem::status(path);
                trace.record(path.str(), result, false);
                return result;
            }

            inline llvm::ErrorOr<std::unique_ptr<File>> openFileForRead(const llvm::Twine& path) override {
                const auto name = path.str();
                auto result = ProxyFileSystem::openFileForRead(name);
                if (!result) {
                    trace.record(name, llvm::ErrorOr<Status>(result.getError()), true);
                    return result.getError();
                }
                trace.record(name, (*result)->status(), true);
                return std::unique_ptr<File>(new TrackedFile(trace, name, std::move(*result)));
            }

            inline llvm::ErrorOr<std::unique_ptr<File>> openFileForReadBinary(const llvm::Twine& path) override {
                // The overlay uses openFileForRead for text and binary files.
                return openFileForRead(path);
            }

            inline std::error_code getRealPath(const llvm::Twine& path, llvm::SmallVectorImpl<char>& output) override {
                const auto error = ProxyFileSystem::getRealPath(path, output);
                const auto name = path.str();
                if (error) trace.paths.insert(name);
                else trace.directories.insert(name);
                trace.remember(trace.probes[name].real, RealPath{error, error ? std::string{} : std::string(output.begin(), output.end())});
                return error;
            }

            inline llvm::vfs::directory_iterator dir_begin(const llvm::Twine& path, std::error_code& error) override {
                // Iteration has a richer result than a status probe.
                trace.paths.insert(path.str());
                trace.valid = false;
                return ProxyFileSystem::dir_begin(path, error);
            }

            inline std::error_code setCurrentWorkingDirectory(const llvm::Twine& path) override {
                trace.valid = false;
                return ProxyFileSystem::setCurrentWorkingDirectory(path);
            }

            inline std::error_code isLocal(const llvm::Twine& path, bool& result) override {
                trace.valid = false;
                trace.paths.insert(path.str());
                return ProxyFileSystem::isLocal(path, result);
            }

            inline void getDirectoryContentRealSources(const llvm::Twine& path, llvm::SmallVectorImpl<std::string>& out) override {
                trace.valid = false;
                trace.paths.insert(path.str());
                ProxyFileSystem::getDirectoryContentRealSources(path, out);
            }

            inline bool exists(const llvm::Twine& path) override {
                // Do not let ProxyFileSystem skip negative probes.
                const auto result = status(path);
                return result && result->exists();
            }
        };

        inline bool verify(FileSystem& fs, std::uint64_t virtualDevice) const {
            if (!valid) return false;
            Compare compare{virtualDevice};
            for (const auto& [path, probe] : probes) {
                // Open file status often supplies the same observation. Reuse
                // that handle's metadata and read only its consumed bytes.
                if (probe.opened) {
                    auto file = fs.openFileForRead(path);
                    const Stat current(file ? (*file)->status() : llvm::ErrorOr<Status>(file.getError()));
                    if (!compare.equal(*probe.opened, current)) return false;
                    if (probe.fileName) {
                        if (!file) return false;
                        const auto name = (*file)->getName();
                        if (RealPath{name.getError(), name ? *name : std::string{}} != *probe.fileName) return false;
                    }
                    if (probe.read) {
                        if (!file) return false;
                        const auto& read = *probe.read;
                        const auto bytes = (*file)->getBuffer(read.name, read.size, true, true);
                        if (!bytes || digest(**bytes) != read.bytes || !compare.equal(*probe.opened, Stat((*file)->status())))
                            return false;
                    }
                }
                if (probe.status && (!probe.opened || probe.status != probe.opened) &&
                    !compare.equal(*probe.status, Stat(fs.status(path)))) return false;
                if (probe.real) {
                    llvm::SmallString<256> real;
                    const auto error = fs.getRealPath(path, real);
                    if (RealPath{error, error ? std::string{} : real.str().str()} != *probe.real) return false;
                }
            }
            return true;
        }

        inline std::size_t estimate() const {
            return probes.size() * (sizeof(Probe) + sizeof(std::string) + 2048);
        }

        inline std::size_t readBytes() const {
            std::size_t total = 0;
            for (const auto& [path, probe] : probes)
                if (probe.read) total += probe.read->bytesRead;
            return total;
        }

        inline std::shared_ptr<HeaderDependencies> dependencies() const {
            auto result = std::make_shared<HeaderDependencies>();
            std::map<Path, PathIdentity, PathLess> identities;
            auto identity = [&](const std::string& name) -> const PathIdentity& {
                auto path = SourceInputs::filesystemPath(name);
                return identities.try_emplace(path, path).first->second;
            };
            for (const auto& path : paths) if (!path.empty()) result->lookup(identity(path));
            for (const auto& path : directories) if (!path.empty()) result->directory(identity(path));
            return result;
        }

    private:
        std::map<std::string, Probe> probes;
        std::set<std::string> paths, directories;
        bool valid = true;
    };
} // namespace AOO::Boot