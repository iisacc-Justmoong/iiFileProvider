# Windows 검증

Native 0.8.2 exposes `cache_change_token(path)` in the Python adapter and
`iifp_cache_change_token` in its C ABI. Identity and change time are read under
the same lock as preview metadata publication, avoiding intermediate NTFS change
times and mismatched Win32/Python volume identifiers. The adapter regression
preserves tokens across a preview and invalidates them after a restored-mtime edit.

Windows에서 Unicode 경로의 패키지 생성은 `_wsopen_s`의 `_O_EXCL`로 원자적으로 수행한다. 기존 패키지 덮어쓰기는 거부하며 `object_store` 런타임 테스트가 이를 검증한다.
# 소스 경로 검사

Windows에서는 파일과 모든 상위 경로의 reparse point를 네이티브 속성 조회로 검사한다. MinGW의 `canonical()` 결과만으로 디렉터리 심볼릭 링크를 판별하지 않는다. 패키징 테스트는 파일 링크와 상위 디렉터리 링크를 각각 생성하여 거부 동작을 검증한다.
# Directory publication

Preview sampling and NTFS alternate-stream publication share read, write and
delete access. A Windows regression holds DELETE access to a source while its
portable preview and embedded document are regenerated.

The Python `replace`/`rename` bridge uses native storage rename. On Windows it
drains presentation work for both paths, including children of a renamed
directory, before publication or rollback. The Python adapter regression moves
a directory with queued child previews and restores all of its original files.


최신 구성·실행 결과와 복구 조치는 [Windows 빌드 및 실행](WindowsBuildAndRun.md)에 기록한다.

## 임시 작업 잠금과 긴 경로

- Windows에서 `TemporaryLease`는 호출자가 넘긴 절대 경로의 정규형을 검증한 후 기존 `extendedForIo`로 긴 드라이브 경로와 UNC 경로를 처리한다. 경로 구성 요소 검사, 상위 디렉터리 핸들, `.iisacc-temporary.lock` 파일 모두 같은 경로 표기를 쓴다.
- Society의 파일 작업에서는 디렉터리 이름이 길이 제한 안에 들어와도 작업 ID와 잠금 파일 이름 때문에 전체 경로가 260자 이상일 수 있다. 호출 프로세스에 `longPathAware` 매니페스트가 없어도 일반 경로와 확장 경로로 연 잠금이 서로를 배제해야 한다.
- `iiFileProvider.temporary_lease`는 긴 디렉터리와 잠금 파일을 추가한 뒤에만 한계에 이르는 디렉터리를 각각 검사한다. 경로 재지정, 상대 경로와 비어 있지 않은 잠금 파일은 계속 거부한다.

---
수정: Codex (GPT-6) · 2027-01-01 05:52 KST · Windows의 일반 경로와 확장 경로에서 임시 작업 잠금이 일치해야 하는 조건과 회귀 시험을 기록한다.

## 작성·변경 기록

- 변경: Codex | 2027-01-01T05:52:07+09:00 | Windows의 일반 경로와 확장 경로에서 임시 작업 잠금이 일치해야 하는 조건과 회귀 시험을 기록한다.
