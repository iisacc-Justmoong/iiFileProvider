#include "iiFileProvider.h"
#include "TemporaryLease.h"
#include <QCoreApplication>
#include <QBuffer>
#include <QDir>
#include "iiFileProviderDevice.h"
#include <QLockFile>
#include <QTemporaryDir>
#include <cstdlib>
#include <iostream>

using namespace iiFileProvider;
void require(bool value, const char *message) {
    if (!value) { std::cerr << message << '\n'; std::exit(1); }
}
template<class F> void fails(FileCode code, F action) {
    try { action(); } catch (const FileError &error) {
        require(error.code() == code, "wrong failure classification"); return;
    }
    require(false, "operation unexpectedly succeeded");
}
class BrokenInput final : public QIODevice {
    bool delivered = false;
public:
    BrokenInput() { open(QIODevice::ReadOnly); }
    bool isSequential() const override { return true; }
    bool atEnd() const override { return false; }
protected:
    qint64 readData(char *data, qint64 maximum) override {
        if (!delivered && maximum > 0) { delivered = true; *data = 'x'; return 1; }
        setErrorString("synthetic read failure"); return -1;
    }
    qint64 writeData(const char *, qint64) override { return -1; }
};
int main(int argc, char **argv) try {
    QCoreApplication app(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    const auto path = directory.filePath(QString::fromUtf8("문서.unknown"));
    QString abandonedStage;
    {
        StagedFile staged(path);
        TemporaryLease cleaner(std::filesystem::path(QFileInfo(directory.path()).canonicalFilePath().toStdU16String()), TemporaryLease::Mode::TryExclusive);
        require(!cleaner.locked(), "live staged codec output is protected from cleanup");
        abandonedStage = staged.path();
        require(abandonedStage.endsWith(".unknown"), "codec stage retains its destination suffix");
        const auto moved = abandonedStage + ".moved";
        require(iiFileProvider::FileDevice::rename(abandonedStage, moved), "stage releases native file handle");
        require(iiFileProvider::FileDevice::rename(moved, abandonedStage), "restore stage for cleanup");
    }
    require(!iiFileProvider::FileDevice::exists(abandonedStage), "unpublished stage is removed");
    const QByteArray initial("\0payload\xff", 9);
    File::create(path, initial);
    require(File::read(path) == initial, "opaque bytes round trip");
    // The boolean image API must reject throwing codecs, including codecs
    // that have already written bytes. The explicit writeWith API below
    // retains its exception contract for callers that want the cause.
    struct BrokenImage {
        bool save(QIODevice *output, const char *, int) const {
            output->write("partial");
            throw 7;
        }
    };
    try { require(!File::saveImage(BrokenImage{}, path), "throwing image encoder accepted"); }
    catch (...) { require(false, "image encoder escaped the boolean I/O boundary"); }
    require(File::read(path) == initial, "failed image encoder changed the committed file");
#if defined(Q_OS_UNIX)
    // A component longer than the filesystem limit fails the status probe
    // deterministically without requiring permissions, devices or a mount.
    const auto overlong = directory.filePath(QString(8192, 'x'));
    require(!File::prepareDatabase(overlong), "database status failure reported success");
    fails(FileCode::IoError, [&] { File::publishDirectory(overlong, directory.filePath("unexpected")); });
#endif
    fails(FileCode::AlreadyExists, [&] { File::create(path, "replace"); });
    fails(FileCode::LimitExceeded, [&] { (void)File::read(path, 8); });
    require(File::readPrefix(path, 2) == initial.first(2), "prefix read");
    fails(FileCode::Conflict, [&] { File::update(path, "stale", "lost update"); });
    require(File::read(path) == initial, "rejected update preserves data");
    {
        QLockFile anotherWriter(path + ".iisacc-lock");
        require(anotherWriter.tryLock(0), "competing writer lock");
        fails(FileCode::Conflict, [&] { File::update(path, initial, "locked update"); });
        fails(FileCode::Conflict, [&] { File::remove(path); });
    }
    File::update(path, initial, "next");
    try {
        File::writeWith(path, [](QIODevice &output) {
            output.write("partial"); throw std::runtime_error("encoder failed");
        });
        require(false, "encoder exception");
    } catch (const std::runtime_error &) {}
    require(File::read(path) == "next", "failed encoder preserves original");
    File::writeWith(path, [](QIODevice &output) {
        require(output.write("complete") == 8, "stream write");
    });
    require(File::read(path) == "complete", "stream commit");
    {
        StagedFile staged(path);
        File::write(staged.path(), "validated codec output");
        const auto published=staged.publish();
        require(published.succeeded, published.message.c_str());
    }
    require(File::read(path) == "validated codec output", "stage reaches final path");
    File::write(path, "complete");
    require(!File::publish(std::filesystem::path(path.toStdU16String()),
                          std::filesystem::path(path.toStdU16String())).succeeded,
            "publishing a path over itself is rejected");
    const auto oldPermissions = iiFileProvider::FileDevice::permissions(path);
    File::write(path, "complete");
    require(iiFileProvider::FileDevice::permissions(path) == oldPermissions, "replacement preserves permissions");
    const auto copy = directory.filePath("copy.iisc");
    File::copy(path, copy);
    require(File::read(copy) == "complete", "copy bytes");
    QBuffer input; input.setData(initial); require(input.open(QIODevice::ReadOnly), "input device");
    File::copyToUrl(input, QUrl::fromLocalFile(copy));
    require(File::read(copy) == initial, "provider publishes an opaque stream to a selected native URL");
    BrokenInput broken;
    fails(FileCode::IoError, [&] { File::copyToUrl(broken, QUrl::fromLocalFile(copy)); });
    require(File::read(copy) == initial, "source read error must preserve existing destination");
    fails(FileCode::InvalidPath, [&] { File::copyToUrl(input, QUrl("https://example.invalid/output")); });
    QBuffer closed;
    fails(FileCode::InvalidPath, [&] { File::copyToUrl(closed, QUrl::fromLocalFile(copy)); });
    require(File::remove(copy) && !File::remove(copy), "delete and missing delete");
    fails(FileCode::InvalidPath, [&] { File::create({}, {}); });
    fails(FileCode::InvalidPath, [&] { File::write(QString::fromUtf8("a\0b", 3), {}); });
    fails(FileCode::InvalidPath, [&] { File::remove(directory.path()); });
    require(File::remove(path), "delete document");
    const auto stageDirectory = directory.filePath("stage-directory");
    const auto finalDirectory = directory.filePath("final-directory");
    fails(FileCode::InvalidPath, [&] { File::publishDirectory(stageDirectory, finalDirectory); });
    File::createDirectories(stageDirectory);
    File::create(QDir(stageDirectory).filePath("payload"), "original");
    File::publishDirectory(stageDirectory, finalDirectory);
    File::createDirectories(stageDirectory);
    File::create(QDir(stageDirectory).filePath("payload"), "pending");
    fails(FileCode::AlreadyExists, [&] { File::publishDirectory(stageDirectory, finalDirectory); });
    require(File::read(QDir(finalDirectory).filePath("payload")) == "original"
                && File::read(QDir(stageDirectory).filePath("payload")) == "pending",
            "a rejected publication must preserve both the destination and the retry input");
    fails(FileCode::NotFound, [&] { (void)File::read(path); });
    const auto remaining = QDir(directory.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    require(remaining == QStringList{".iisacc-temporary.lock"}
            && QFileInfo(directory.filePath(".iisacc-temporary.lock")).size() == 0,
            "no abandoned temporary payloads; only persistent empty lease metadata remains");
    TemporaryLease cleaner(std::filesystem::path(QFileInfo(directory.path()).canonicalFilePath().toStdU16String()), TemporaryLease::Mode::TryExclusive);
    require(cleaner.locked(), "staged file cleanup releases its directory lease");
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
