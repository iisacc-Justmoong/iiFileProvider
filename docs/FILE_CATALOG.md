# Native file catalog and classification

Repeated registration of an unchanged file and annotation preserves its revision
and search cursor. Registration can reconnect a native file identity after its
old path disappears, preserving the catalog key and rebuilding its search path.
A copied portable companion forks its key when the source key is already known
to this catalog; metadata stays intact. Unknown or newer companion ownership
continues to reject publication. Existing matching companions with a current or
newer revision can refresh external annotations. `catalog_reconciliation` covers
no-op registration, native rename and a copied companion.

Version 0.6.0 adds `iiFileProvider::Catalog`: native C++23 file creation, streaming
import, bounded provision, editable metadata, collections and persistent search.
It depends on SQLite 3.27+ with FTS5, the standard library, provider TemporaryLease,
and the JSON/utf8proc sources already vendored under `Native/third_party`. Their
pinned hashes and licenses are verified during configuration. No Qt, upper iisacc
SDK, renderer, account, network service or interpreter runtime is required.

## 이동식 SQLite와 같은 프로세스의 연결

Android, iOS와 WebAssembly용 내장 원본은 공식 SQLite 3.55.0이다.
기존 3.49.1은 여러 연결의 드문 동시 기록·체크포인트 상황에서 데이터베이스
손상이 가능한 [WAL 재설정 결함](https://www.sqlite.org/wal.html#the_wal_reset_bug)의
수정 이전 버전이다. 해당 조건의 존재는 실제 사용자 데이터가 손상되었다는
증거가 아니다. 공식 배포 압축본과 `sqlite3.c`의 SHA3-256을 상류 공개값과
비교한 뒤 출처 및 파일 해시를 함께 갱신했다.

Apple 또는 Windows 대상에서 `BUILD_SHARED_LIBS=ON`과 내장 SQLite를 함께
선택하면 Native, Catalog, Objects는 별도 정적 복사본 대신 공통 SQLite 동적
라이브러리 또는 iOS 프레임워크에 연결한다. Windows 공유 대상은 SQLite의 함수와
데이터 심벌을 내보내고 CMake 대상 소비자에게 가져오기 정의를 전달한다. 다른 모듈도 같은 프로세스에서 동일 데이터베이스를
열거나 SQLite 연결을 전달받는다면 빌드 구성에서 동일한 런타임을 선택해야 한다.
CMake 대상 이름이 같다는 사실만으로 모든 실행 이미지가 같은 구현에 연결되었다고
가정하지 않는다. Android, WebAssembly, 정적 빌드 및 별도 시스템 SQLite의 런타임
구성은 이번 검증 범위가 아니다.

내장 SQLite를 Qt의 SQLite 드라이버와 함께 사용할 때는
`IIFILEPROVIDER_SQLITE_QT_FEATURES=ON`을 명시할 수 있다. 기본값은 `OFF`이며
시스템 SQLite에는 이 설정을 적용할 수 없다. 선택하면 FTS3·FTS4·FTS5,
괄호가 있는 FTS3 검색, RTree, Geopoly와 수학 함수 등 기존 Qt 내장 구성의
질의 기능을 포함한다. JSON 함수는 선택된 SQLite 버전의 기본 기능이다.
동적 확장 로딩은 기존 제공 모듈 정책대로 비활성 상태이므로 Qt의 모든 빌드
기능과 완전히 같다는 의미는 아니다. 설치한 `iiFileProviderSQLite3` 패키지는
`iiFileProviderSQLite3_QT_FEATURES`에 이 빌드 선택을 기록한다. 이 표식만으로
소비 드라이버의 실제 연결이나 실행을 증명하지 않는다.

해당 설정의 macOS 빌드에서 메모리 내 질의 검사와 설치 경로를 옮긴 소비자
검사가 통과했다. 별도의 Qt 드라이버 자동 검사에서도 같은 원본 ID와 질의 기능을
확인했고, 로더 기록에서 선택한 드라이버와 SQLite 라이브러리를 확인했다.
Windows와 iOS 산출물은 교차 빌드와 정적 표식 대조만 수행했다.
[제공 모듈 시험](../build/qt-features-macos-ctest-20261217.log),
[Qt 드라이버 시험](../../../Product/Society/build/qt-sqlite-driver-test-ctest-20261217.log),
[Windows 연결](../../../Product/Society/build/qt-features-driver-windows-bindings-20261217.json)을 보존한다.

공유 런타임의 macOS 모듈 회귀 75건과 별도의 설치 경로 이동 소비자 검사가
통과했다. 이동 소비자 검사는 링크된 버전, WAL 읽기와 체크포인트, 객체 교체 및
기존 저장 기능을 확인하며 드문 WAL 경쟁을 재현한 것은 아니다. 앞선 전체
Workspace 소스 경계 검사는 600초 제한으로 종료되어 미완료로 남아 있다.
[Society 제품 정적 대조와 검사 기록](../../../Product/Society/build/sqlite-wal-shared-consistency-evidence-20261217.json)을
참고한다. 기존 설치본이나 사용자 데이터베이스는 변경하지 않았다.

Windows 교차 빌드의 파일 제공 모듈, Job, ProjectManager, Container와 별도로
준비한 Qt 드라이버 등 선택된 PE 이미지 9개에서 같은 SQLite 3.55 DLL의 이름을
가져오는 것을 확인했다. 설치 경로를 옮긴 뒤 CMake 대상이 함수와 데이터 심벌을
가져오는 소비자도 교차 빌드했다. 이 검사는 가져오기 이름과 보이는 원본 식별자를
대조하며, 다른 이름으로 동적 로드된 구현이나 실제 Windows 실행을 증명하지 않는다.
서로 다른 SQLite DLL 이름의 동시 참조를 거부하는 검사에는 합성 회귀 3개를 추가했다.
[PE 대조](../build/windows-shared-sqlite-all-consumers-final-20261217.json)와
[검사 회귀](../build/windows-shared-sqlite-binding-ctest-20261217.log)를 보존한다.

호스트의 파일 제공 모듈 빌드와 객체 저장 회귀 3건이 통과했다. 이동식 SQLite
소비자 검사의 첫 실행은 상속된 라이브러리 검색 경로가 이전 Native 라이브러리를
선택하여 실패했고, 그 경로를 제거한 재실행은 통과했다. 첫 실패를 재실행의
성공으로 지우지 않는다. [첫 시험](../build/windows-shared-sqlite-host-tests-20261217.log)과
[재시험](../build/windows-shared-sqlite-host-portable-retry-20261217.log)을 보존한다.

Society에서 별도로 패키지하는 Qt SQLite 드라이버는 이 제공 모듈을 갱신한다고
자동으로 바뀌지 않는다. 기존 macOS·Windows 드라이버의 이전 SQLite 식별자와
공유 런타임용 별도 드라이버의 정적 대조, 기능 차이 및 미배포 상태는
[Society 빌드 기록](../../../Product/Society/docs/SingleAppBuild.md)을 따른다.

## Storage contract

Open an absolute local directory with `FileCatalog(root)`. `Access::Create`
creates missing storage, `ReadWrite` requires an existing catalog, and `ReadOnly`
rejects provider mutations and never creates a missing root. SQLite may use its
ordinary WAL/shared-memory coordination files for an existing read-only connection.

- Original payload bytes remain unchanged by annotation.
- `<filename>.iisacc.json` holds UTF-8 portable metadata: stable file key, revision,
  title, description, keywords, rating, color, custom fields, collection keys/names.
- `.iisacc-file-provider/catalog.sqlite3` holds the transactional index, saved
  filters, collections, filesystem versions and pending-publication journal.
  Its schema is independent of Society object packages.
- `.iisacc-temporary.lock` coordinates provider-owned staging and cleanup.

ObjectPackager excludes the reserved `.iisacc-file-provider` directory,
`.iisacc-temporary.lock`, `.iifile-stage-*` and `.society-extract-*` control names
at every tree depth. Public payloads and `.iisacc.json` companions are packaged
together. Reserved controls and companion suffixes are compared without ASCII
case sensitivity. Other hidden files retain the ordinary inventory policy.

Keep companions with originals when transporting files. An arbitrary image,
video, archive or model cannot safely accept generic metadata inserted into its
payload. This schema is not automatically recognized as EXIF, IPTC, XMP, ID3 or
an OS filesystem tag. Format-specific embedding stays in a codec supplied with
a provider-owned stream or staging path. Classification does not authenticate
authors; existing `Authorship`, `FileAuthor` and `FileLink` contracts are preserved.

## Build and consume

```sh
cmake -S . -B build -DIIFILEPROVIDER_BUILD_QT_API=OFF \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD/build/install"
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
cmake --install build
```

```cmake
find_package(iiFileProviderCatalog 0.6.0 CONFIG REQUIRED)
target_link_libraries(application PRIVATE iiFileProvider::Catalog)
```

The public header is `<FileCatalog.h>`. No vendored dependency type appears in
its interface. The existing Qt package re-exports the Catalog target. The native
CLI installs as `bin/ii-file-provider`.

## Creation and editing

For a caller-controlled atomic replacement of a legacy classified file, a
replacement guard pins the current catalog revision, native identity and exact
portable companion before the write. A separately observed candidate can then
be rebound without ingesting its bytes or changing the classification key. The
caller must serialize the write and perform the replacement itself; these
checks cannot identify an uncooperative external writer. Catalog and companion
publication use the existing pending-publication recovery contract. A crash
between the native replacement and catalog commit can still require explicit
reconciliation; it must never silently adopt another file.

```cpp
#include <FileCatalog.h>
#include <ostream>

iiFileProvider::FileCatalog files(absoluteLibraryDirectory);
auto campaign = files.createCollection("Autumn campaign");
iiFileProvider::FileMetadata metadata;
metadata.title = "Seoul portrait";
metadata.description = "Approved original";
metadata.keywords = {"Portrait", "Seoul"};
metadata.rating = 5;
metadata.color = iiFileProvider::ColorLabel::Purple;
metadata.fields = {{"project", "Campaign 2026"}};
metadata.collections = {campaign.key};

auto created = files.createFileWith("originals/portrait.bin",
    [&](std::ostream &output) { encodeOriginal(output); }, metadata);
// Inspect created.metadataWritten and metadataError before reporting export complete.
auto edit = created.file.metadata;
edit.rating = 4;
auto updated = files.updateMetadata(created.file.key, created.file.revision, edit);
auto chunk = files.read(updated.file.key, 0, 256 * 1024);
auto next = files.read(updated.file.key, chunk.bytes.size(), 256 * 1024,
                       chunk.contentVersion);
```

`createFile` accepts a byte span. `createFileWith` streams an encoder into staging
and publishes after successful completion/flush. An encoder exception publishes
nothing. Creation/import reject an existing payload or companion without replacing
it, before running an expensive encoder/copy, then recheck before publication.
Metadata updates replace classification, never payload content.

`importFile(source, relativeDestination)` copies with a 1 MiB maximum buffer and
checks the source version before/after copying. A recognized source companion
supplies metadata and collections, while the copy receives a new file key.
Explicit metadata replaces inherited classification. An unknown companion is an
error, never permission to overwrite it.

`registerFile(relativePath)` reads filesystem metadata, not payload content.
Existing indexed paths retain classification; new paths import a recognized
companion and stable key. Index rebuilding can therefore recover file-owned
metadata/memberships. Saved filters and empty collections remain catalog-owned
and require an index backup. `registerFiles` commits up to 1,024 entries and
16 MiB of annotations atomically; a failure rolls back the complete batch.
Batch registration defers companion writes to `publishMetadata(limit)`.

Do not copy only the SQLite main file while WAL writers are active. Back up a
consistent SQLite snapshot, or close all catalog connections before copying the
index and before any explicit rebuild. Do not discard a pending journal before
its companions have been published.

Each instance serializes calls. Independent instances/processes use SQLite WAL
and writer transactions, with up to 30 seconds of writer contention waiting for
durable external-storage flushes. Encoders run inside their instance's operation;
use a separate catalog connection for reads made by an encoder callback.
`updateMetadata` requires the caller's last-read revision;
stale edits fail without replacing the current data. Metadata arguments are complete
replacements: load the current record, edit desired fields, submit its revision.

Ratings range from 0 (unrated) to 5. Colors are None, Red, Orange, Yellow, Green,
Blue, Purple and Gray. Keywords use NFC normalization and Unicode case folding
for duplicate detection/exact filtering, preserving the first display spelling.
Custom fields use NFC and exact matching. Collections are virtual memberships;
they never move or duplicate a payload.

## Search and saved filters

```cpp
iiFileProvider::FileFilter filter;
filter.text = "서울 por";
filter.pathPrefix = "originals";
filter.allKeywords = {"Portrait"};
filter.minimumRating = 4;
filter.colors = {iiFileProvider::ColorLabel::Purple};
filter.collections = {campaign.key};
filter.fields = {{"project", "Campaign 2026"}};
auto saved = files.saveFilter("Approved portraits", filter);
auto page = files.searchSaved(saved.key, {}, 128);
if (page.next) page = files.searchSaved(saved.key, page.next, 128);
```

Text consists of Unicode word prefixes with AND semantics across path, title,
description, keywords and custom fields. It is never raw SQL/FTS syntax. FTS5
uses `unicode61` and 2/3/4-character prefix indexes. This is token-prefix search,
not arbitrary substring matching or morphological analysis. See
[SQLite FTS5](https://www.sqlite.org/fts5.html).
The minimum SQLite version follows the `remove_diacritics=2` option added in
[SQLite 3.27.0](https://www.sqlite.org/releaselog/3_27_0.html).

Filter groups combine with AND. `allKeywords` requires every keyword;
`anyKeywords`, `colors` and `collections` use OR within their own group.
Rating/size ranges are inclusive. Path prefixes match the path and descendants,
not unrelated names sharing initial letters. A deleted collection is an empty
match in saved filters; removing it never broadens a filter to all files.

Pages contain up to 1,024 `CatalogFileSummary` values: key, index, revision, path,
64-bit size, modification time, content version, title, rating, color and pending
status. Search does not load full descriptions, fields, memberships or original
contents. `lookup(key)` retrieves full metadata. Keyset cursors bind catalog ID,
index revision and normalized filter. Classification/index mutations expire earlier cursors;
restart search instead of silently skipping/duplicating results.

Saved filters upsert by normalized name and keep stable keys. Collection names
are unique after normalization/case folding. Renaming a collection queues member
companions; publish the updates in bounded batches.

## Recovery and boundaries

The index and pending journal commit together before companion publication.
Single-file methods return `MetadataWrite` with the committed file,
`metadataWritten` and `metadataError`. A blocked companion leaves durable metadata
and a retry entry. Correct the blockage, then call `publishMetadata`; it throws
on the first failure and leaves unprocessed entries pending. Check
`pendingMetadata()` for remaining work. Repeating a publication after a crash
between atomic replacement and journal acknowledgement is safe at the same revision.

Staging resides on the destination filesystem. Native exclusive publication
preserves existing payloads. Companion replacements use atomic native rename,
file flush and directory flush where supported. SQLite uses `synchronous=FULL`.
Payload publication and SQLite are separate commits; a power failure between them
can leave an unindexed original. Register that original to recover it.

Managed paths are canonical root-relative UTF-8. Absolute/parent paths,
backslashes, colons, reserved provider control names, companion names, Windows-reserved
characters/device names, control characters and trailing spaces/dots are rejected.
The device/character rules follow [Microsoft's filename conventions](https://learn.microsoft.com/en-us/windows/win32/fileio/naming-a-file).
Ordinary hidden files such as `.config/app.json` are supported; hidden names are
not excluded as a category.
Components have a 220-byte limit to reserve suffix
space. Existing symbolic links/reparse points and replaced root/state/database
identities are rejected. The same hard-linked file cannot be registered twice.
This is coordination for cooperating local applications, not authorization
against a hostile process racing path replacement. Remote access must retain its
transport's confinement and authority checks.

There is no recursive disk scan, background watcher, network server or automatic
mount. The owner decides which files to register. Externally changed files require
explicit registration refresh. External file relocation requires owner-managed
index maintenance; this release adds no catalog move/delete operation.

Limits: 256 KiB encoded companion, 4 KiB title, 64 KiB description, 128 keywords,
128 memberships, 64 custom fields, 4,096 collections/saved filters per catalog,
1 MiB provision chunks, 32 text-search prefixes.

## Native CLI

Use an absolute `ROOT`. Metadata requests/results use UTF-8 JSON stdin/stdout.
Failures return JSON stderr and a nonzero exit code. `create` consumes binary
stdin; `read` emits binary stdout. Commands:
JSON requests are bounded to 1 MiB, including serialized continuation cursors.

```text
ii-file-provider ROOT init
ii-file-provider ROOT create RELATIVE
ii-file-provider ROOT import SOURCE RELATIVE
ii-file-provider ROOT annotate KEY EXPECTED_REVISION
ii-file-provider ROOT metadata KEY
ii-file-provider ROOT query
ii-file-provider ROOT collection NAME
ii-file-provider ROOT collections
ii-file-provider ROOT save-filter NAME
ii-file-provider ROOT search-filter KEY
ii-file-provider ROOT recover
ii-file-provider ROOT read KEY OFFSET LENGTH
```

`annotate` consumes a full metadata object. `save-filter` consumes a filter.
`query` consumes `{filter, limit, cursor}`; pass its returned `next` object as the
next cursor. `search-filter` currently exposes the first page; use the C++ API
or `query` with the same conditions for subsequent pages. Unknown request fields
and fractional/negative/overflowing integer values are rejected.

Native tests cover payload preservation, Unicode, conflicts, restart, filters,
pagination, 513-file batches, rollback, sparse multi-gigabyte provision, portable
import, independent concurrent connections, encoder failure, foreign state,
redirected roots, recovery, CLI and installed consumers. Qt adapters and Society
export have separate tests. Host execution evidence includes macOS and Windows x64; other targets
require native toolchains and target execution. Browser storage requires an
explicit filesystem/SQLite adapter; this release does not provide it.

On macOS, packaging fixtures prime their first native snapshot, then establish
one second of stable native metadata before capturing their asserted inventory.
New-file provenance attributes can
otherwise arrive asynchronously and change ctime during an unrelated test phase.
Production source identity/conflict checks remain unchanged and include ctime.
The quiet-fixture helper is confined to the new catalog/object integration test;
existing packaging regression fixtures retain their original behavior. Their
metadata-change failures are recorded separately from classification validation.
Packaging and audit hold a shared staging lease across the complete operation,
including intervals between individual snapshots, so cleanup cannot enter a gap.
Native temporary admission retries a transient concurrent-first-create ENOENT
at most eight times, only while the pinned parent still matches the live path.
Invalid, redirected, replaced or removed parents retain their failure behavior.
The regression exercises eight simultaneous writers in 32 fresh directories.


# 격리된 분류 문서 저장 계약

iiFileProvider 카탈로그는 기본적으로 기존의 파일 옆 이동식 분류 문서를 유지한다.
호스트가 별도의 절대 경로를 명시한 경우에는 그 경로 아래에 자원 주소별 분류 문서를
보관한다. 문서의 `fileKey`는 논리 식별자이고 주소나 내용 해시와 같지 않다.
기존 파일이나 문서를 덮어쓰지 않고 형식·식별자·판본을 검증하며, 기록은 임시 파일과
원자적 게시를 이용한다. 기존 인접 문서는 새 문서가 안전하게 게시된 후 전용 보존
영역으로 옮긴다. 원본을 식별할 수 없거나 충돌하는 문서는 임의로 병합하지 않는다.

카탈로그의 주소 조회와 분류 문서 조회는 모두 선택한 저장 경로를 따른다. 동일 파일의
이름 변경·이동, 다른 자원으로서의 복제, 삭제·복원은 호스트가 파일과 해당 분류
문서의 주소 갱신을 함께 조정한다. 일반 JSON 자원은 분류 문서가 아니다.
`classificationOwnerAt()`은 검증된 문서의 소유 키를 반환하고,
`matchesIdentity(key, relativePath)`는 카탈로그의 파일시스템 식별자와 후보 경로의
실제 식별자를 비교한다. 이 비교는 파일 내용이나 콘텐츠 해시를 읽지 않는다.

Windows에서 분류 문서를 원자적으로 게시할 때 임시 파일명 또는 대상 경로가
기존 Win32 경로 길이 제한을 넘을 수 있다. 이 게시와 기존 분류 문서의 교체는
긴 경로 네임스페이스를 이용하며, 유니코드 경로와 원본 파일은 그대로 보존한다.
Windows의 Python 디렉터리 분류 시험은 빌드 트리에서 분리된 네이티브 DLL
디렉터리를 보안 DLL 검색 경로에 명시한다. 설치 패키지에서는 DLL이 같은
실행 파일 디렉터리에 배치된다.

---
수정: Codex (GPT-6) · 2026-12-17 00:57 KST · 내장 SQLite 갱신과 Apple 공유 런타임의 검증 범위 기록

## 작성·변경 기록

- 변경: Codex | 2026-12-17T00:57:28+09:00 | WAL 결함 수정 버전, 공통 연결 계약과 검증 한계를 기록한다.

---
수정: Codex (GPT-6) · 2026-12-17 02:50 KST · Windows 공유 SQLite와 정적 검사, 시험 실패 및 재실행 범위를 기록한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-17T02:50:33+09:00 | Windows 공유 SQLite와 정적 검사, 시험 실패 및 재실행 범위를 기록한다.

---
수정: Codex (GPT-6) · 2026-12-17 03:42 KST · Qt 질의 기능 선택과 플랫폼별 검증 범위를 기록한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-17T03:42:00+09:00 | Qt 질의 기능 선택과 플랫폼별 검증 범위를 기록한다.
