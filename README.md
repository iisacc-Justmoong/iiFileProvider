# iiFileProvider

[Build layout and test isolation](docs/BuildLayout.md) explains where generated
outputs, temporary test data and recovered files belong.

`iiFileProvider::Catalog` also owns `FileSearchIndex`, a thread-safe,
process-local FTS snapshot for caller-supplied file metadata. It performs no
filesystem access and does not modify the persistent catalog. See
[the snapshot index contract](docs/FILE_SEARCH_INDEX.md).

`DirectoryMetadataIndex` also provides recoverable replica drafts, host metadata
proposals and crash-recoverable replica rebinds. The C and Python interfaces
expose those operations, proposal validation and a binding-presence hint. The
caller authenticates the account and coordinates the host journal; the local
API does not establish a network session or prove that a proposal synchronized.
Publication fails closed when the platform or volume cannot provide the required
atomic exchange. See [directory metadata](docs/DIRECTORY_METADATA_PATHS.md).

File I/O and atomic saving are now owned by the native C++23 provider.
`FileDevice`, `SaveFile` and `TemporaryFile` no longer inherit or call Qt file
engines. Qt codecs retain a QIODevice adapter; Native 0.10.0 exposes `Device`,
`AtomicSave` and exclusive publication/rename. The Qt adapter has a new 0.8 ABI,
so consumers must rebuild. See [owned file I/O](docs/OWNED_FILE_IO.md).

`ObjectStore::importDocument()` atomically connects an immutable RAW original to
a mutable working object while sharing stored chunks. `original(workingKey)`
retains original recovery after edits, moves and deletion. See
[object storage](docs/OBJECT_STORE.md) for the native C++23 integration contract.
`ObjectStore::snapshot()` also captures a bounded committed SQLite view,
including WAL content, in a caller-owned temporary workspace. C and Python
expose the same local snapshot lifetime. It is not an authenticated transfer or
a merge of different devices' histories, and it requires temporary disk space.
`ObjectStore::logicalSnapshot()` separately rebuilds the retained logical
records without copying deleted SQLite free-page content. It needs schema 4 or
5 and additional temporary space; it does not itself transfer or merge data.
When extension tables exist, capture checks their values and row identities,
as well as provider row identities they may reference. A changed or
unverifiable extension, including an unknown virtual table, fails capture.

[Windows build and execution](docs/WindowsBuildAndRun.md)

Android, iOS and WebAssembly builds compile pinned public-domain SQLite 3.55.0
with FTS5 from the verified official amalgamation. Apple and Windows shared-library
builds that select bundled SQLite use one shared SQLite runtime for the provider
components. Every other library
that exchanges SQLite connections or opens the same database in one process
must be configured to use that same runtime; already-built products, system
SQLite and other linkage modes require their own verification, including a Qt
SQLite driver packaged separately from the provider. Host builds retain system
SQLite by default; `IIFILEPROVIDER_USE_BUNDLED_SQLITE=ON` exercises the portable
path. `IIFILEPROVIDER_SQLITE_QT_FEATURES=ON` additionally enables Qt's bundled
full-text, spatial and math query features in the selected bundled SQLite;
dynamic extension loading remains disabled. Installed Native, Catalog and
Objects packages export the same SQLite
target after relocation. iOS and WebAssembly use static file-adapter libraries.
The `iiFileProvider.portable_sqlite` regression builds and relocates a Qt-free
installation, then runs metadata, search, collections and persistence through
an independent installed-package consumer.
`IIFILEPROVIDER_BUILD_TOOLS` defaults to ON for desktop hosts and OFF for
iOS, Android and WASM library packages. The catalog and object-store libraries
remain available on these targets; the desktop command-line tools are not
installed as unsigned mobile application bundles.
WebAssembly uses Emscripten pthreads and exports the flag to consumers for the
native worker and standard cancellation types. Use a multithread Qt WASM kit
and cross-origin-isolated browser hosting. Android requires an NDK whose libc++
ships the standard stop-token header; NDK r30 was validated for this release.
The LLVM libc++ bundled with the Qt-compatible Emscripten release exposes stop
tokens through `-fexperimental-library`; the WASM exports carry this C++ flag.
A compiled WebAssembly cancellation callback was executed successfully with
that toolchain before validating the complete provider libraries.
C and Python adapters expose `normalize_change_time` over pinned stat values.
Consumers can keep hash/cache identities stable across provider-owned preview
attributes while still detecting external edits with restored modification time.
Private object batches use standard threads with a scope join guard because the
Qt-compatible Emscripten libc++ has stop tokens but no jthread implementation.
All workers still join on success, cancellation and thread-creation failure;
the caller's standard stop token and batch concurrency/memory limits are retained.
When the Qt WASM kit omits its timezone database, author metadata validates IANA
zones through the browser's native Intl API; UTC and bounded fixed offsets are
validated directly. Invalid zones are rejected. Desktop timezone validation
continues to use its platform-backed Qt timezone provider.

Package release: **0.8.0** (2026-10-27). The GUI read adapter coordinates actual
source reads and descriptor closure with Native 0.10.0 source access. Idle open
devices do not retain access. Earlier versioned feature notes remain historical.


The optional [Core I/O consumer adapter](example/CoreIO/README.md) composes iiSDKCore 0.13 with
Native file creation, atomic saves and post-close details/previews. Build it
as the separately configured `example/CoreIO/` project after finding both
independent libraries. `IIFILEPROVIDER_BUILD_CORE_IO=ON` no longer embeds the
adapter in the provider build and reports an explicit migration error. The
application chooses and links `iiFileProvider::CoreIO`; the provider has no
Core dependency.

Version 0.7.0 is the common iisacc file creation/provision module. Native
`iiFileProvider::Catalog` adds editable titles/descriptions, Unicode keywords,
0–5 ratings, color labels, custom fields, virtual collections, saved filters,
indexed search and bounded file provision. UTF-8 companions preserve metadata
without changing original media bytes, with a SQLite pending-publication journal.

Use `find_package(iiFileProviderCatalog 0.6.0 CONFIG REQUIRED)` and link
`iiFileProvider::Catalog` for the Qt-free C++23 API. The compiled
`ii-file-provider` CLI exposes creation/import, metadata edits and queries to
other callers. See [the catalog contract](docs/FILE_CATALOG.md) and
[the common file ownership policy](docs/FILE_OWNERSHIP.md).

Complete app saves and external Society intake now generate persistent file
details and bounded content previews. The native presentation component embeds
the document in file attributes/streams and a portable hidden companion while
preserving the source data fork. See [file presentation](docs/FILE_PRESENTATION.md)
for supported formats, lifecycle hooks, native platform adapters and verification.

Catalog can register an `.iiproject` directory as one package item without enumerating its assets. See [project packages](docs/PROJECT_PACKAGES.md).

## C++23 Society object store

`iiFileProvider::Objects` provides a Qt-independent transactional object package:
stable object/index keys, directory-path projections, SHA-256, attribution,
versioned binary diffs, mutation journals and work sessions. See
[the object-store contract and integration boundaries](docs/OBJECT_STORE.md).
The existing Qt APIs below are preserved; this new target does not depend on them.

RAW envelopes now retain exact original bytes alongside versioned `FileMetadata`
annotations. `wrapRaw()` captures a stable source snapshot; `reviseMetadata()`
changes annotations without reading or copying the original payload, and
`metadataDiff()` exposes JSON Pointer changes. `journal()` provides persistent
keyset pagination across imports, edits, moves and tombstones, with object/session
filters. Work sessions additionally record application/version, project, document
and caller-defined context through `ObjectSessionContext` and `workSession()`.
These APIs require database schema 4 or later; writer migration preserves existing payloads
and revision hashes. Camera RAW decoding remains a separate concern. See
[RAW envelopes, file journals and work sessions](docs/FILE_JOURNAL.md) for the
API example, migration rules and verification procedure.

`OntologyFileSystem` adds a native semantic filesystem to the same package:
editable class hierarchies, file and domain entities, typed properties, directed
relations, persistent query directories and bounded forward/reverse traversal.
Files keep their existing object keys and payloads when moved or classified.
Atomic ontology batches use revision checks and work-session journals. Queries
use indexed candidates and reject stale cursors after file or graph changes.
The current database schema is 5; writers migrate schemas 1–4 without rewriting
file revisions. Read-only file access still supports schemas 3–5, while ontology
access requires schema 5. Link the existing `iiFileProvider::Objects` target and
include `<OntologyFileSystem.h>`. See [the ontology filesystem contract](docs/ONTOLOGY_FILESYSTEM.md).

`iiFileProvider::Temporary` is a separate Qt-independent C++23 target, available
through `find_package(iiFileProviderTemporary CONFIG REQUIRED)`. Its move-only
`TemporaryLease(directory, Mode::Shared)` protects managed temporary files before
creation until after removal. `Mode::TryExclusive` gives a cleaner a nonblocking
exclusive lease; `locked() == false` means that active writers or another cleaner
must be left alone. Invalid, missing, symbolic-link or reparse-point directories
and redirected lock files throw standard exceptions. The directory must be an
absolute normalized existing path. `StagedFile`, `ObjectSource`, and
`ObjectStore::extract()` hold writer leases for their complete staging lifetimes. The zero-byte
`.iisacc-temporary.lock` sentinel remains in each participating directory so that
concurrent processes always lock the same file. It is metadata, not a temporary
payload to delete. The lease uses `flock` on POSIX and `LockFileEx` on Windows;
cleanup policy and ownership of user files remain the caller's responsibility.

A dynamic library, version 0.5.0, using C++20 and Qt 6.8.3 Core. `File` handles format-independent file CRUD, and `Database` handles SQLite storage transactions. `FileAuthor` extends the iisacc.com account model and records a file author's identity, detailed profile, contributions, and authoring device. `Authorship` keeps one initial editor and the subsequent editing-participant list as persistent metadata. `FileLink` represents an optional file link as a name/URL pair, while `AuthenticationToken` holds a separate runtime authentication token. Metadata value objects do not perform file I/O directly. Login HTTP requests and JWT signature verification are outside this SDK's role.

The public repository is [iisacc-Justmoong/iiFileProvider](https://github.com/iisacc-Justmoong/iiFileProvider). On 2026-09-07, SDK identifiers in headers, namespaces, the CMake package, shared library, and installation paths were unified as `iiFileProvider`. Consumers must use the new headers and CMake target below and reconfigure their existing build caches.

<a id="공개-api"></a>

## Public API

Using `<iiFileProvider.h>`, the author model, file links, and authentication tokens can be used. The public headers are `src/Identity/FileAuthor.h`, `src/Identity/AuthenticationToken.h`, `src/Identity/Authorship.h`, and `src/Identity/FileLink.h`. `Authorship` stores the distinction between the first editor and participants, the first and recent contribution times per author, file links, and change numbers, and updates the JSON dump immediately after changes. Classes are C++ value objects, not QObject, and do not depend on the lifespan of Qt Network or account managers.

```cpp
#include <iiFileProvider.h>

QString error;
auto author = iiFileProvider::FileAuthor::fromIisaccAccount(
    accountJson, QUrl("https://iisacc.com"), QDateTime::currentDateTimeUtc(), &error);
if (author) {
    auto metadata = author->metadata();
    metadata.details.organization = "Example Studio";
    metadata.attribution.roles = {"creator", "editor"};
    // Specify the actual file creation time known to the host.
    metadata.attribution.createdAt = actualFileCreationTime;
    if (author->setMetadata(metadata, &error)) {
        const QJsonObject fileMetadata = author->toJson(); // Excludes tokens and login sessions
    }
}
```

`fromIisaccAccount()` receives the account object, and `fromIisaccAppSession()` receives the `{account, session, ...}` app response. The latter also checks the app device and session time. `fromJson()` reads file author metadata with a specified version. All return errors with `std::nullopt` and value not included.

Specify token type, account subject, service origin, issue/expiration time, and token raw text at `AuthenticationToken::create()`. The created token is linked to the author object at `setAuthenticationToken()`. Only `secret()` returns the raw text, and `toJson()` and debug output do not include the raw text. `isWithinValidityWindow(at)` is a time range check and does not prove authentication success or access rights. iisacc .com app's token is in HttpOnly cookie, not JSON response, so the host's authentication layer must manage it separately.

Field list, observed server files, validation conditions, and examples are in [file author contract](docs/FILE_AUTHOR_CONTRACT.md).

<a id="최초-편집자와-편집-참여자"></a>

### First editor and editing participants

The first successful `setAuthor()` fixes one first editor. Subsequently, the first appearing account is added once at the end of the participant list. Account distinction is a combination of service origin and `sub`, and changing display name or email does not create a new participant. The first editor is not duplicated in the participant list.

```cpp
iiFileProvider::Authorship history;
history.setAuthor(firstAuthor, firstEditTime); // Host-provided FileAuthor and actual recording time
history.setAuthor(collaborator, nextEditTime);

const std::optional<iiFileProvider::FileAuthor> original = history.firstEditor();
const QList<iiFileProvider::FileAuthor> participants = history.participants();
history.clearActiveAuthor(); // Clears only the current editing context and retains the participant list.

const QByteArray metadata = history.dump(); // The host stores this in the file metadata.
auto restored = iiFileProvider::Authorship::fromDump(metadata);
```

Query results are copies without authentication tokens. APIs for deleting, resetting, or swapping roles in the list do not exist, and profile updates for the same account also preserve the first editor and participant order and initial contribution time. Up to 256 entries (including the first editor) and full metadata 2 MiB limit are reached, existing records are not deleted, and new registrations are atomically rejected. Lists filling up to the existing limit of schema 1 · 2 are also transformed while preserving full records. Files with only unspecified author changes have no first editor and an empty participant list.

Save schema 3 stores the first editor key or null at `firstEditor`, subsequent participant key list at `participants`, each key's profile and contribution time at `authors`, and optional name and URL list at `links`. Schema 1 · 2 input reads preserving the existing list and revision and adding an empty link list. Consumers must rebuild with iiFileProvider 0.4.0 or higher headers and libraries. Shared library ABI identifier also changed to `0.4` as per link save member addition. Preservation contract applies to APIs using the same file's `Authorship` and save/restore paths, and is not a function to prevent external file tampering or replacement with separate empty values.

<a id="이름과-url-파일-메타데이터"></a>

### Name and URL file metadata

Create links with `FileLink::fromString("[Name|URL]")` or `FileLink::create(name, QString/QUrl)` and pass as an additional argument during author registration. HTTP (S) specific restrictions do not exist, and Society address, local files, SMB · IPFS · URN ·app scheme, and relative URLs can be received. URLs received as strings preserve case and encoding original text and are queried with `urlText()`.

```cpp
auto address = iiFileProvider::FileLink::fromString("[Society original|society:document-1]");
if (address) {
    history.setAuthor(author, {*address}, actualEditTime);
}
// The entire file-link list can also be updated separately from author registration.
history.setLinksFromStrings({"[Original|file:///files/original.png]", "[Reference|../reference.svg]"});
const auto fileLinks = history.links();
const auto metadata = history.dump();
```

Existing `setAuthor(author, at)` with omitted additional arguments maintains the link. Explicit empty link lists empty only URL metadata while maintaining the permanent editor list. Links do not automatically execute or query registered URLs. Supported formats, encodings, atomic updates, and version contracts are in the [file link document](docs/FILE_LINKS.md).

The following bootstrap API is also maintained for compatibility with existing consumers.

```cpp
#include <iiFileProvider.h>

const QString message = iiFileProvider::helloWorld();
```

`[[nodiscard]] QString iiFileProvider::helloWorld()` returns `Hello world!` on every call. Public headers and implementation are placed together in the source root. The existing adapter uses Qt 6.8.3 Core. Native APIs use SQLite; Catalog also reuses the pinned JSON/utf8proc sources under `Native/third_party`. Qt usage and distribution conditions follow the installed Qt license.

<a id="빌드-테스트-설치"></a>

## Build, test, install

CMake 3.24+, a C++23 compiler and SQLite 3.27+ with FTS5 are required. The default legacy adapter additionally requires Qt 6.8.3 Core. Set `IIFILEPROVIDER_BUILD_QT_API=OFF` to build Catalog, Objects, Temporary and their native tools without Qt. Use `QT_PREFIX_PATH` to select Qt when running the installer.

```sh
./install.sh
```

When configured as a standalone project, the default installation path is set, so the installation path of the parent project included via `add_subdirectory()` is maintained.

The script executes Release build and CTest from `build/`, installs to the default path `~/.local/SDK/iiFileProvider`, and builds and tests a separate executable that uses only the installed CMake package from `build/consumer/build/`. The bootstrap test checks return strings, C++23 compile settings, Qt 6.8.3 header version, and runtime version. The author contract test checks account mapping, detailed metadata round-trip, Unicode, invalid formats, session expiration, token binding, original exclusion, and atomic updates from both source and installed consumers. The `Authorship` test checks initial editor fixation, participant order, duplicate prevention, profile update, query copy, file restore after save, schema 1, 2 compatibility, invalid role reference, and record preservation on failure and limit exceedance from both sides. `FileLink` tests verify atomic recording of various schemes, relative addresses, string/JSON/file round-trips, encoding, additional arguments, link omission, clearing, and list preservation. Tests include native C++ contract executables and Python CLI/dependency checks registered with CTest. The installer also verifies separate Catalog and Objects consumers without loading Qt.

The installer consumer configuration explicitly specifies the package directory of the current installation path, so changing `INSTALL_PREFIX` and re-running does not reuse the previous package cache.

Settings are passed as environment variables instead of command-line arguments. `INSTALL_PREFIX` must be an absolute path, and `CMAKE_PREFIX_PATH` receives additional search paths separated by semicolons or colons. The number of parallel builds is specified as `CMAKE_BUILD_PARALLEL_LEVEL`, with a default of 2.

```sh
QT_PREFIX_PATH="/Volumes/Storage/Qt/6.8.3/macos" \
INSTALL_PREFIX="$HOME/.local/SDK/iiFileProvider" \
./install.sh
```

Even in manual execution, the build directory uses `build/`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DCMAKE_PREFIX_PATH="/Volumes/Storage/Qt/6.8.3/macos"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release
cmake -S tests/consumer -B build/consumer/build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$HOME/.local/SDK/iiFileProvider;/Volumes/Storage/Qt/6.8.3/macos"
cmake --build build/consumer/build --config Release
ctest --test-dir build/consumer/build -C Release --output-on-failure
```

<a id="설치-결과와-소비"></a>

## Installation results and consumption

The default installation path generates `include/` umbrella, author, file link, authentication token, and export header, `lib/` shared libraries, `lib/cmake/iiFileProvider/` CMake package, and `share/iiFileProvider/` README and contract documents. Private `src/API/JsonContract.h` is not installed. The Windows shared library executable is installed to `bin/`. Consumers are informed of C++20 and `Qt6::Core` link requirements. Qt is not bundled and copied, and the installed Qt runtime is required. The shared library installation RPATH includes the external library paths used in the link.

```cmake
find_package(iiFileProvider 0.5.0 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE iiFileProvider::iiFileProvider)
```

Includes `CMAKE_PREFIX_PATH` installation path and SDK path at Qt. Provides only build, test, and installation, with no commit, remote upload, or deployment stages.

## License

SPDX-License-Identifier: Apache-2.0

Self-written code and documents of iiFileProvider are distributed under the Apache License 2.0. The full terms follow [LICENSE](LICENSE).

External libraries including Qt and third-party code with separate notices maintain their own licenses. This project's license declaration does not replace the corresponding third-party license.

<a id="계정-프로필-동기화"></a>

## Account profile synchronization

`fromIisaccAccount()` and `fromIisaccAppSession()` reflect iisacc.com's `account.authorDetails` to the file author's `metadata().details`. `toIisaccProfileUpdate()` explicitly exports only the display name allowed by the web service and the author profile. Authentication tokens and per-file ownership information are not included in the account update.

```cpp
const auto update = author->toIisaccProfileUpdate();
// The host authenticates and sends update as variables.input of the updateAccountAuthor GraphQL mutation.
```

The account-side model and API are the service's `docs/ACCOUNT_AUTHORS.md`, and the file model is
Defined in [FILE_AUTHOR_CONTRACT.md](docs/FILE_AUTHOR_CONTRACT.md).

<a id="파일-crud"></a>

## File CRUD

Since 0.5, this SDK owns file creation, reading, updating, deletion, and SQLite storage transactions. It does not reference other iisacc SDKs and takes bytes, streams, and schemas as input. It follows the [complete contract](docs/FILE_CRUD.md). The ABI of the existing 0.4 value types is retained.

## Source layout

Implementation files and their headers live together under `src/`. Existing feature and platform subdirectories retain their responsibilities. Build configuration, tests, documentation, resources, and maintenance scripts remain at the project root. Configure and build using the repository-local `build/` directory.


## Standard C++23 native component

`Native/` provides the independent `iiFileProviderNative` package and
`iiFileProvider::Native` target for standard strings/maps, file access, staged
publication, scoped temporary directories and compatible author metadata.
It can be configured directly into `build/native` without loading Qt or the
legacy provider package. See [the Native component](Native/README.md).

## Workspace file creation ownership

Application and SDK file factories, including AI model workers, use the native,
Qt-device, Python C ABI, Swift and Android adapters described in
[FILE_OWNERSHIP.md](docs/FILE_OWNERSHIP.md). Native consumers use
`find_package(iiFileProviderNative 0.6 CONFIG REQUIRED)` and
`iiFileProvider::Native`; they import no Qt runtime. The workspace audit is
`python3 tools/audit_file_creation.py --check`.
The [migration validation](docs/FILE_CREATION_VALIDATION.md) records source,
installed-package, AI worker and platform compilation evidence and its limits.
## Coordinated GUI file reads

The 0.8.0 Qt value/device adapter requires Native 0.10.0. `File::read` and
`readPrefix` hold one native source access scope for each complete payload read.
`openRead` retains the same `QIODevice` API and uses a provider-owned native device that
coordinates actual open/read/seek/close operations with native document writers.
Idle open devices retain identity without retaining an access lock. Public file
and device layouts are unchanged. Source access supplements the file format's
operating-system locks; the native implementation has no Qt dependency.

`iiFileProvider.source_access` verifies blocked reads and descriptor closure while
another thread owns the source, retained prefix/content behavior, and presentation
completion while an idle device remains open.

## Source header layout

The native file compatibility API headers live next to their implementation in `Compatibility/src/`.
There is no separate authored `include/` tree. Existing public `#include` names
and exported CMake targets are unchanged; installation still places only public
headers in the package include directory. Generated export headers belong to
`build/`, not to the authored source tree.

Validate this layout from the SDK workspace with
`python3 -B tests/test_source_header_layout.py`. Reconfigure, build, run CTest,
and verify a staged installed consumer after changing source/header paths.

Source and adjacent headers are grouped by responsibility under `src/` and `Native/src/`; installed header names and targets remain stable. See [source layout](docs/SourceLayout.md).

<!-- workspace-docs:readme:start -->
## Documentation entry points

- Human overview: this English `README.md`.
- Agent instructions: [AGENT.md](AGENT.md).
- Human documentation: [documentation index](docs/README.md).
- Structured agent documentation: [agent index](docs/agent-index.json).

### Child projects

- [`SDK/iiFileProvider/Compatibility`](Compatibility/README.md)
- [`SDK/iiFileProvider/example/CoreIO`](example/CoreIO/README.md)
- [`SDK/iiFileProvider/Native`](Native/README.md)
<!-- workspace-docs:readme:end -->

## Explicit document workflows

The optional native document workflow API provides separate save/export naming,
scoped document access and cooperative locks, chunked writes, atomic commits,
linked-asset probes and raw or versioned preset storage. C++ and Python callers
supply paths, handles, limits and a native library explicitly. See
[document workflow contracts](docs/DOCUMENT_WORKFLOWS.md).

---
<!-- 수정: Codex (GPT-6) · 2026-12-17 00:57 KST · Update the bundled SQLite and shared-runtime contract. -->
<!-- ## 작성·변경 기록 -->
<!-- - 변경: Codex | 2026-12-17T00:57:28+09:00 | Update bundled SQLite provenance and Apple shared-runtime behavior. -->

---
수정: Codex (GPT-6) · 2026-12-17 02:50 KST · Windows 공유 SQLite와 별도 Qt 드라이버 확인 조건을 반영한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-17T02:50:33+09:00 | Windows 공유 SQLite와 별도 Qt 드라이버 확인 조건을 반영한다.

---
수정: Codex (GPT-6) · 2026-12-17 03:42 KST · 선택형 Qt SQLite 질의 기능과 확장 로딩 정책을 설명한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-17T03:42:00+09:00 | 선택형 Qt SQLite 질의 기능과 확장 로딩 정책을 설명한다.

---
수정: Codex (GPT-6) · 2026-12-17 17:53 KST · 디렉터리 분류의 로컬 복구 API와 인증 경계를 연결한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-17T17:53:07+09:00 | 공개 진입점에서 로컬 제안, 상위 인증과 플랫폼 제한을 설명한다.

---
수정: Codex (GPT-6) · 2026-12-17 19:22 KST · 중단 복구 재연결과 검증 API의 공개 범위를 갱신한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-17T19:22:26+09:00 | 복제 재연결, 사전 검증 및 상위 계층의 인증 책임을 명시한다.

---
수정: Codex (GPT-6) · 2026-12-18 05:48 KST · 객체 저장소의 로컬 일관 스냅샷과 네트워크 경계를 추가한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-18T05:48:00+09:00 | Add the bounded object snapshot API and its integration limits.

---
수정: Codex (GPT-6) · 2026-12-18 12:07 KST · 논리 스냅샷 API와 미전송 범위 추가

## 작성·변경 기록

- 변경: Codex | 2026-12-18T12:07:15+09:00 | Describe the logical snapshot and its integration limits.

---
수정: Codex (GPT-6) · 2026-12-18 13:13 KST · 확장 테이블 보존 검증과 실패 조건 추가

## 작성·변경 기록

- 변경: Codex | 2026-12-18T13:13:14+09:00 | Describe extension identity checks and safe snapshot failure.
