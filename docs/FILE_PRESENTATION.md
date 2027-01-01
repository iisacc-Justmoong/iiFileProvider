# File details and embedded previews

iiFileProvider 0.7 owns the persistent presentation of an iisacc file asset as
well as its filesystem creation and delivery. An asset retains its original
data fork and filename extension. The provider never converts an imported file
to another document format merely to attach a preview. Generated images remain
PNG; a separately saved editor canvas remains IISC.

## Representation

`iiFileProvider.Presentation`, schema 1, embeds the following in one JSON document:

- Source identity/version and a native change token.
- Filename, extension, detected MIME type, byte size, nanosecond modification time
  and format-specific properties. Apple images also expose available camera,
  capture-time, exposure, ISO, orientation and color-model properties.
- Preview kind, MIME type, dimensions, base64 bytes and SHA-256 of those bytes.

The native file additionally carries the document in
`com.iisacc.file.presentation` on Apple, `user.iisacc.file.presentation` on Linux /
Android, or the `iisacc.presentation` NTFS stream on Windows where supported.
`PresentationRecord::embedded` reports the actual result rather than assuming
that every filesystem supports attributes or a document of that size.

The hidden sibling `.<filename>.iisacc-preview` is the portable asset companion.
It contains the preview bytes themselves, not a machine-local cache pathname.
Retain it when transporting an asset through a service that drops file attributes.
The object packager includes it and its existing classification companion in the
ordinary source inventory. User-facing Society trees and native Files projections
hide provider control documents even when public hidden files are requested.

The portable document journals the **resulting** native change token after an
attribute write. This avoids an attribute/ctime invalidation loop and detects
same-size edits that restore mtime, including changes outside the bounded head /
tail fingerprint samples. Missing/corrupt/stale companions are refused as cache
hits and regenerated. Preview checksums detect damaged derived bytes; they are
not signatures or authorization credentials. IISC source versions also account
for the committed WAL when present.
On Apple filesystems, canonically equivalent composed/decomposed Unicode names
share the same verified presentation; the native identity still pins the file.
Per-file publication locks and thumbnail token bookkeeping also use native file
identity, so these alternate path spellings cannot split an enrichment request.
Pinned native readers use `normalizeChangeTime` with their own stat/handle
identity and timestamps. It performs no path lookup, preserves external ctime
changes and normalizes only the provider's recorded attribute publication.
Replication hashing and chunk reads therefore retain content-version checks
without restarting when this process merely embeds a preview.

Windows 파일 변경 순서는 `FSCTL_READ_FILE_USN_DATA`의 버전 2와 3 응답에서
읽는다. 반환 길이와 레코드 길이, 버전, 양수 USN을 확인하며 잘리거나 알 수 없는
응답은 순서 정보 없음으로 처리한다. 파일 시스템이 저널을 제공하지 않는 경우에도
기존 파일 식별자와 변경 시각을 사용한다. 이 응답의 바이트 형식은 Windows SDK
타입 정의의 제공 여부와 무관하게 해석하므로 MSVC와 MinGW에서 같은 계약을 쓴다.

Change-token publication and lookup coordinate by native identity, including
hard links. The bounded lock set may serialize unrelated identities that share a
lock, but an extended-attribute write no longer holds the shared token-map lock
while the filesystem is working. Readers of the same identity still wait until
publication and token bookkeeping finish; source replacement and later external
changes remain subject to the existing identity, timestamp and version checks.

Derived companions are published with owner-only read/write permission so their
embedded content does not broaden filesystem access. The original source bytes
and permission bits are retained. Native metadata
publication can change ctime/change-time. Single-file Catalog creation/import/
registration therefore enriches **before** recording the physical catalog
version. Annotation edits keep the existing strict revision/content checks.
Editable keywords, ratings, labels, collections and custom annotations remain in
the independent `.iisacc.json` classification document and its catalog journal.

## Content support and limits

- Backend: Portable C++23; Content preview: PNG/JPEG/BMP/GIF and supported stb raster inputs, with 16-Mpixel allocation admission; UTF-8 text/JSON; PCM16 and float32 WAVE waveforms
- Backend: Apple native; Content preview: Image I/O aspect-fit thumbnails with orientation; other available system PDF/movie/office thumbnail providers through Quick Look Thumbnailing
- Backend: Swift source-only bridge; Content preview: Native Image I/O thumbnails and UTF-8 text/information cards using the same portable schema
- Backend: iiSocietyHelper domain adapter; Content preview: Bounded, read-only IISC frame-0 composites through the existing iiSharedCanvas renderer and PNG encoder
- Backend: Unsupported, corrupt or over-budget content; Content preview: Explicit `information` card; never labeled as a rendered image/document

Previews fit within 512 × 512, the document is at most 2 MiB and encoded preview
bytes at most 1 MiB. Image/document decoding is admitted only up to 32 MiB source
size; file details and information cards also work for larger ordinary files
without reading the whole payload. Text cards use a bounded leading excerpt.
Waveforms describe whether they cover all samples or only the leading sample
window. Apple Quick Look requests are cancelled after a three-second wait.
Format availability depends on the actual platform codecs; unsupported formats
keep their real original bytes and truthful information-card state.
An information card written by the source-only Swift bridge receives one native
decoder attempt when opened by a C++ consumer; usable previews remain reusable.

## Native API and creation lifecycle

```cpp
#include <iiFileProviderNative.h>
#include <iiFileProviderPresentation.h>
using iiFileProvider::native::File;
using iiFileProvider::native::Presentation;

File::write(destination, encodedBytes);       // atomic save, then automatic enqueue
auto record = Presentation::prepare(destination); // explicit synchronous result
auto cached = Presentation::load(destination);    // read-only, rejects stale data
```

Use `find_package(iiFileProviderNative 0.7 CONFIG REQUIRED)` and link
`iiFileProvider::Native`. The component is compiled C++23, with native Apple/JNI
adapters where applicable, and has no Qt or higher SDK dependency. Its existing
Python worker bridge calls this compiled component; it is not a new application
runtime or an interpreter implementation of presentation.

Completed `File::write`/publication, native output-stream close/destruction,
copy/rename, Qt `File`/`StagedFile`, `FileDevice::close`, `SaveFile::commit`, C
staging/copy/publication, and Python buffered-stream close notify the owner.
Swift write/create/copy/exclusive-document creation and descriptor finalization
do the same through the compiled Swift source adapter. Android output stream,
writable ParcelFileDescriptor close and AtomicFile completion notify the native
JNI component. The Android adapter exposes the same `isControlFile` rule without loading JNI for
read-only name queries. The native library is loaded on the first completed write.
Granted content URIs remain subject to their document provider; Society's local
backing-file close callback supplies the native source path.

Low-level borrowed descriptors/`FILE*` cannot signal a caller's arbitrary later
close automatically. Their consumer calls `Presentation::enqueue` /
`iifp_present_later` after finalization, or uses a monitored Society root.
Private staging, provider control state, hidden internal trees, logs and database
bookkeeping do not create recursive previews through generic stream hooks.
Explicit prepare and managed Society intake can still describe user `.log` and
database files as assets. An encoder failure before publication queues no final
asset and preserves an existing destination.

The C++ worker coalesces pending paths, bounds its queue at 4096 with producer
backpressure, and drains accepted writes at normal shutdown. Use
`waitForIdle(timeout)` / Python `wait_for_presentations()` for a deterministic
completion boundary. `cancelPending(path)` is the lifecycle barrier before
deleting an owned temporary tree. Provider temporary directories and Python
temporary-directory cleanup use it. `File::remove` removes its owned preview
companion after cancelling work. Unrelated companion files are never overwritten
or removed. Swift callers have `waitForPresentations()` for an explicit completion
boundary before disposing of externally managed fixture/output directories.

비동기 미리보기 작업에서 원본이 읽기·렌더링·게시 중 바뀐 사실을 감지하면
같은 요청을 최대 세 번까지 다시 시도한다. 계속 바뀌는 원본과 그 밖의 입출력
오류는 무한 반복하지 않으며 유효하지 않은 미리보기를 반환하지 않는다. 이후
저장이 완료되어 새 요청이 들어오면 다시 처리한다. `waitForIdle`은 대기열의
처리가 끝났음을 뜻하며, 모든 파일의 미리보기가 생성되었다는 보장은 아니다.
명시적인 동기 `prepare`는 기존처럼 오류를 호출자에게 전달한다.
Windows 공유 구성의 재시도 검사는 실제 로드한 제공자 DLL이 지정된 경로와
일치하는지 확인하며, 잘못된 DLL 경로를 거부하는 검사도 함께 실행한다.

`FileCatalog::presentationDocument(key)` and the compiled CLI's
`presentation KEY` command expose verified detail/preview JSON. The metadata-only
`registerFiles()` batch retains its no-payload-read contract; use native intake or
enqueue completed assets when combining batch indexing with presentation.
Core writable file Channels notify on successful final close, and native
ServerHost uploads notify after publishing the complete destination. Atomic
Core publication already uses the notifying provider rename operation.

## Society intake and consumers

Opening a verified SocietyDrive registers the public sections, excluding Deleted,
with the native presentation monitor. It keeps the original native directory
identity and the expected manifest identity, rejects redirected roots and skips
private/control subtrees. Two stable observations precede external enrichment.
Traversal is sliced into 128-entry inspections with at most one decoder per slice.
Unfinished traversals continue promptly. After a pass, the default Society
interval is two seconds. Windows checks section notifications at that interval
and rechecks unchanged sections after 30 seconds. The monitor uses one native worker, at most 128 roots and a bounded
observation table. It does not require an open Society window when a storage
consumer or daemon owns the selected drive.

The native Apple Files and FSKit bridges also notify the Swift provider after
content replacement and descriptor write/close, including publication by rename.
The Qt preview cache consumes provider-generated PNGs. Its thumbnail key uses a
native change token normalized across the same process's own attribute writes,
so a newly embedded thumbnail does not invalidate the other queued requests for
the same file. A later external edit still changes the key.

iiSocietyHelper registers its actual IISC decoder through
`Presentation::setRenderer(".iisc", renderer)`. The provider never imports or links
iiSharedCanvas upward. The callback reads a detached bounded preview and supplies
PNG bytes. The existing Helper preview URL remains a private runtime cache URL,
now populated from the provider's embedded result. Canvas edits enqueue a fresh
projection after closing their working file.

Native 0.8.3 exposes `SourceAccess`, a standard-C++ token keyed by the existing
file's native identity. A scoped lock coordinates in-place transactions with
actual native/GUI reads and descriptor closure; an idle stream holds no lock.
Presentation intake releases this access across a domain renderer callback. The
callback acquires access for copying/reading its source, releases it before
rendering detached data, and never writes the source. Presentation reacquires
access and validates the original source version before publishing. If editing
changed the source meanwhile, the obsolete result is rejected. Unrelated files
and hard links are covered by the source-access regression; a paused renderer
must allow a scoped writer and must not publish its old snapshot.
Concurrent renderers may reuse a current validated projection. Only this
provider's normalized attribute publications are accepted as unchanged source
metadata; external changes still invalidate the in-flight result.

Society's file inspector reads these details asynchronously. In the file list or
grid, Space opens/closes the LVRS preview surface; Escape closes it and Open
retains normal file activation. Only a validated selected local child is read;
inspection does not download a remote original, and late results from an older
selection cannot replace the current details. This keyboard interaction is in
Society. System Finder support for custom document types additionally requires a
registered Quick Look extension; the common presentation document alone does not
register one.

## Read-only classification

`FileCatalog::classificationDocument(absoluteAssetPath)` exposes the published
classification without opening or creating a catalog database and without
reading the original payload. The bounded companion is parsed and validated by
iiFileProvider itself. The result includes the persistent file key, annotation
revision, title, description, keywords, rating, color, custom fields and collection
keys/names. Catalog-local paths and unknown document fields are omitted. An empty
string means unclassified; malformed, oversized, redirected or concurrently
changed data throws. Pending annotation writes still belong to the author's
catalog journal; this read-only API reports the portable, published copy.

Society's `SharedStorage::fileInformation` combines this projection with the
verified presentation. Its explicit `ready` / `absent` / `invalid` classification
state prevents a damaged annotation from hiding an otherwise readable preview.
Details of the native, application and authenticated host interfaces are in
[Society's file-information contract](../../iiSocietyContainer/docs/FilePresentation.md).

## Verification

Native tests cover actual raster-to-PNG conversion, float32 PCM details/waveform,
domain renderer registration, external recursive intake, XML escaping, Unicode,
same-size/restored-mtime edits, portable embedding, source-byte preservation and
invalid-preview rejection. Catalog integration tests cover annotation edits,
strict content versions and rollback of derived companions. Source ownership,
package consumers, Python, Swift, platform bridges, Society regressions and their
exact evidence boundaries are recorded in `FILE_PRESENTATION_VALIDATION.md`.

## 파일 감시의 재시도와 Windows 변경 알림

- 5ms 대기는 처리 중인 디렉터리나 다음 구역이 남은 정상 탐색 조각에만 적용한다. 루트에 접근할 수 없거나 경로가 우회되거나 루트의 파일 식별자가 달라지면 열거 위치와 감시 핸들을 버린다. 다음 검사는 해당 감시의 설정 간격을 적용한다. 탐색 예외도 5ms 반복으로 이어지지 않는다.
- Windows에서는 공개 구역별로 [하위 디렉터리 변경 알림](https://learn.microsoft.com/en-us/windows/win32/fileio/obtaining-directory-change-notifications)을 등록한다. 컨테이너 최상위의 상태 파일, 잠금과 데이터베이스 저널 쓰기는 감시하지 않는다. 구역을 열거하기 전에 다음 알림을 등록하여 열거 중의 편집도 감지한다.
- 조용한 구역은 알림 확인만 수행한다. 두 번째 안정성 확인, 실패한 작업의 재시도, 렌더러 버전 변경과 미완료 탐색은 별도로 처리한다. 알림 등록이 불가능하면 원래 주기에 따라 탐색한다. 알림이 없더라도 등록 후 30초가 지난 첫 검사에서 해당 구역을 다시 탐색한다. 실제 접근 전에는 루트와 대상 디렉터리를 다시 검증한다.
- `iiFileProvider.Native.Presentation`은 150ms 간격에서 사용 거부 후 첫 390ms 동안 확인이 세 번을 넘지 않는지 검사한다. 접근이 복구되면 외부 파일의 미리보기가 생성되어야 한다. Windows에서는 변경 없는 구역을 계속 열거하지 않는지, 다른 구역의 새 파일과 중첩 경로의 외부 편집을 발견하는지도 확인한다.

## Windows에서 읽기 핸들이 늦게 닫히는 경우

- NTFS에서 프로그램이 원본 파일을 읽는 동안 미리보기의 대체 데이터 스트림을 쓸 수 있다. 다른 읽기 핸들이 나중에 닫히면 변경 저널 번호인 USN이 뒤늦게 바뀌기도 한다. 파일의 변경 시각과 저널 번호를 같은 정보로 취급하면 두 번째 미리보기 기록부터 같은 원본의 동기화 상태가 달라진다.
- `normalizeChangeTime`은 호출자가 고정한 핸들에서 얻은 식별자와 변경 시각을 사용한다. 직전 미리보기 게시 직후에 관측한 변경 시각과 다음 게시 직전에 읽은 변경 시각이 일치하고 파일 크기와 수정 시각도 유지된 경우에만 기존 변경 시각을 이어 쓴다. 게시 도중 파일 식별자나 크기, 수정 시각이 달라지면 해당 연결을 제거한다.
- `cacheChangeToken`은 파일 경로에서 확인한 USN을 별도로 대조한다. 저널 번호의 변화는 계속 캐시에 반영한다. 이 보정은 파일 내용에 대한 증명이 아니며 원본을 게시할 때 사용하는 원시 버전과 전체 해시 검사를 대체하지 않는다.
- Windows의 `directory_metadata_index` 검사는 원본을 연 상태에서 한 픽셀짜리 실제 미리보기를 세 번 게시한다. 매번 읽기 핸들을 닫은 뒤 기존 해시를 확인한다. 이어서 동시에 미리보기를 쓰는 경우와 같은 길이의 다른 본문으로 덮어쓰고 수정 시각을 복원한 경우를 검사한다.

---
수정: Codex (GPT-6) · 2027-01-01 07:45 KST · Windows에서 늦게 닫힌 핸들의 저널 번호와 미리보기 변경 시각의 관리 기준을 구분한다.
수정: Codex (GPT-6) · 2027-01-01 20:20 KST · 접근이 거부된 감시 루트의 재시도와 Windows 구역별 알림, 안정성 재확인 및 복구 검사를 기록한다.

## 작성·변경 기록

- 변경: Codex | 2027-01-01T07:45:09+09:00 | Windows에서 늦게 닫힌 핸들의 저널 번호와 미리보기 변경 시각의 관리 기준을 구분한다.
- 변경: Codex | 2027-01-01T20:20:51+09:00 | 접근이 거부된 감시 루트의 재시도와 Windows 구역별 알림, 안정성 재확인 및 복구 검사를 기록한다.
