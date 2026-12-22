# 파일 입출력과 안전 저장의 직접 소유

`iiFileProvider::FileDevice`와 `SaveFile`은 QFile/QSaveFile 파일 엔진을 호출하거나
상속하지 않는다. `TemporaryFile`도 QTemporaryFile을 상속하지 않는다.
C++23 `iiFileProvider::native::Device`, `AtomicSave`, `publishFile`,
`renameFileExclusive`가 운영체제 파일 동작을 소유한다. Native는 Qt와 다른 iiSDK
기능 모듈에 의존하지 않는다. 기존 Qt 코덱용 계층은 QIODevice/QString 호환 어댑터이다.
QtCore 전체의 제거와 이번 파일 엔진 제거는 별개의 변경이다.

## 네이티브 API

`<iiFileProviderNativeDevice.h>`를 포함하고 `iiFileProvider::Native`에 링크한다.

```cpp
namespace fp = iiFileProvider::native;
fp::Device file;
file.open(path, {.read=true, .write=true, .existing=true});
file.seek(0);
file.write("data", 4);
file.flush();
file.close();

fp::AtomicSave save;
save.open(path);
save.device().write("complete", 8);
const auto published = save.commit();
if (!published.succeeded) throw std::runtime_error(published.message);
```

- Device는 Windows의 네이티브 핸들과 CRT descriptor, POSIX descriptor를 소유한다.
  append, 기존 파일 요구, 배타적 생성, truncate, seek, resize와 권한을 제공한다.
- read/write/open/seek/close는 기존 SourceAccess 계약과 조정한다. 새 파일은 생성 후
  식별자를 연결한다. 열려 있으나 읽지 않는 장치가 잠금을 계속 점유하지 않는다.
  Windows 확장 길이 경로를 정규화할 때도 실제 파일 식별자에 따라 같은 잠금을 공유한다.
  Windows의 긴 일반 로컬·UNC 경로도 파일 열기와 임시 파일·디렉터리 생성 및
  원자적 게시 시 내부적으로 확장 경로로 변환한다. 짧은 경로와 이미 지정된
  장치 경로는 그대로 유지한다. SourceAccess는 정규화 전에 같은 변환을 적용하고
  실제 파일 식별자를 기준으로 일반 경로와 별칭 사이에서도 잠금을 공유한다.
- Windows 공유 라이브러리는 기존 스트림 클래스의 내보내기를 유지한다. 새 소비자는
  제공자 멤버만 가져와 정적 라이브러리의 표준 스트림 구현과 중복 연결하지 않는다.
- Qt 호환 `FileDevice::moveToTrash()`는 Windows에서 Shell 휴지통 작업을 별도 STA로
  실행하고 항목별 성공과 휴지통 항목 생성을 확인한다. 실패 시 오류를 반환하며,
  다른 플랫폼에서는 지원하지 않는다는 오류를 반환한다. 휴지통이 없는 파일 시스템에
  대해 제공자가 영구 삭제로 대체하지 않는다.
- int descriptor와 FILE*는 기본적으로 빌려 쓴다. 명시한 takeOwnership만 닫는다.
  빌린 핸들의 경로 기반 조정이 필요하면 호출자가 SourceAccess 범위를 소유한다.
- map/unmap은 정렬되지 않은 파일 내 구간과 private copy를 지원한다. 매핑은 닫을 때
  해제된다. 매핑 주소에 직접 접근하는 기간의 스레드·문서 조정은 호출자의 책임이다.
- 일반 flush는 라이브러리 버퍼를 처리한다. flush(true)는 파일의 디스크 동기화를
  요청한다. AtomicSave는 파일 동기화와 descriptor 닫기에 성공한 뒤 게시한다.

`native::sha256Stream`은 열린 `Device`의 현재 위치부터 지정된 최대 바이트 또는
끝까지 작은 고정 크기 버퍼로 읽어 SHA-256을 계산한다. 취소되면 해시를 반환하지 않으며 원본의 복사본이나
청크를 파일에 기록하지 않는다. 파일이 읽는 동안 교체되거나 변경되지 않았는지의
검증과 장치 위치 관리는 호출자가 담당한다.

## 안전 저장 계약

AtomicSave는 부모 디렉터리를 임의로 생성하지 않는다. 같은 디렉터리에 배타적으로
0600 임시 파일을 확보하며 TemporaryLease로 활성 스테이지를 정리 작업에서 보호한다.
Windows 확장 길이 로컬·UNC 경로도 루트부터 각 디렉터리의 재분석 지점을 검사한 뒤
같은 공유·배타 잠금 규칙을 적용한다. 지원하지 않는 확장 루트는 거부한다.
미리보기에서도 확장 경로의 각 구성 요소를 검사하고 리디렉션된 상위 경로를 거부한다.
격리 테스트 작업 경로는 플랫폼별 구분자를 경로 객체로 비교한다.
임시 경로에는 최종 파일 확장자를 보존한다. 성공한 commit만 대상 경로를 교체한다.
취소, 미완료 객체 소멸, 쓰기·flush·close 실패, 닫힌 출력의 commit은 스테이지를
폐기하고 기존 파일을 유지한다. 중복 commit은 실패한다. 심볼릭 링크와 디렉터리를
저장 대상으로 허용하지 않는다. Native AtomicSave에는 직접 쓰기 fallback이 없다.

기존 파일 권한은 기본으로 보존하고 명시적인 setPermissions를 우선한다. 새 파일은
0666과 실제 umask로 정해지는 보통 파일 권한을 사용한다. 이를 위해 프로세스 umask를
변경하지 않고 짧게 생성한 전용 probe에서 결과를 읽는다. 대상이 이미 있으면
commit(false)는 교체하지 않는다. 운영체제의 rename/no-replace 또는 독점 link 게시를
사용하며 원자적 게시 실패를 일반 copy로 숨기지 않는다. 디렉터리 fsync를 포함한
전원 장애 후의 영속성 보증까지 이 API가 추가로 주장하지 않는다.

파일 rename은 별도 계약이다. 같은 파일시스템에서 배타적 rename을 사용하고,
파일시스템이 다른 경우 완전한 복사와 배타적 게시 후 원본을 제거한다. 이 이동은
원자적 단일 rename이 아니다. 게시 후 원본 정리 실패는 명시적으로 실패를 반환하고
다른 프로세스가 변경했을 수 있는 대상 파일을 임의로 삭제하지 않는다.

## Qt 소비자

FileDevice는 QIODevice를 직접 상속한다. 오류 코드·권한 플래그·파일 이름,
추가 쓰기·배타적 생성·기존 파일 열기·위치 이동·크기 변경·메모리 매핑을 제공한다.
QResource의 읽기 전용 `:/` 데이터도 파일 엔진 없이 어댑터에서 처리한다.
QImage, QCryptographicHash, QDataStream 등 QIODevice 소비자는 이 장치를 사용할 수 있다.

SaveFile은 네이티브 AtomicSave에 연결하고 close/destructor로 게시하지 않는다.
commit을 명시해야 한다. cancelWriting과 닫힌 저장 장치의 resize는 기존 파일을
변경하지 않는다. `setDirectWriteFallback(true)`를 명시한 호환 소비자만 임시 파일을
만들 수 없는 경우 직접 쓰기를 허용한다. 이 경우 취소가 원본을 복구하지 않는다는
계약도 유지한다. 기본값은 false이다.

Android content URI는 명시적으로 허용된 직접 쓰기에서만 ContentResolver의
ParcelFileDescriptor를 받아 provider-owned descriptor로 처리한다. Qt 파일 엔진이나
가짜 로컬 경로로 우회하지 않는다. URI의 최종 원자성·저장 완료 의미는 해당 문서
제공자의 계약을 따른다. 실제 Android 실행은 이번 검증에 포함하지 않는다.

Qt 값 타입, QIODevice, QResource, QLockFile, 기존 디렉터리 호환 클래스는 남아 있다.
QFile/QSaveFile로의 포인터 변환과 Qt 파일 엔진 플러그인 호환성을 제공하지 않는다.
권한 플래그는 소유자·그룹·기타 POSIX 모드에 대응하며 ACL 권한 확인의 대체물이 아니다.

## 패키지와 검증

Qt 어댑터는 0.8.0 / SONAME 0.8이다. 상속과 객체 배치가 바뀌므로 기존 SONAME 0.4
바이너리와 혼용하지 않으며 소비자는 새 헤더로 다시 빌드해야 한다. Native는 0.10.0이며
기존 Native API는 유지하고 새 API를 추가한다. Qt 패키지는 Native 0.10.0 이상을 요구한다.
검증 설치는 build/qfile-removal-20261027 아래의 prefix에서 진행하며 실제 사용자
컨테이너나 전역 설치본을 마이그레이션하지 않는다.

Native Device 테스트는 이진·Unicode 경로, append/seek, 배타적 생성, 크기 변경,
private map, 취소·소멸·실패 저장, no-replace 게시·rename, 빌린 stream 소유권을
검사한다. Qt 장치 테스트는 실제 QResource, 이미지 인코더, 읽기 후 쓰기 위치,
임시 파일 재열기와 QIODevice 호환성을 검사한다. 기존 저널·RAW·온톨로지·DB·목록
검사를 유지한다. dependency_direction은 생산 소스에 QFile/QSaveFile/QTemporaryFile
참조가 재도입되거나 Native가 Qt를 포함하는 경우 실패한다. 설치 소비자와 타겟 교차
컴파일은 실제 타겟 실행과 구분한다. 최종 결과는 같은 build 폴더의 verification.json에
기록한다.

### 2026-10-27 검증 결과

최종 소스로 macOS arm64의 Qt 어댑터와 Native를 다시 빌드했다. 아래 검사는 서로
겹치는 항목을 포함하므로 합산한 고유 테스트 수로 해석하지 않는다.

- 검사: 최종 변경 관련 Qt·Native 회귀 검사; 결과: 12/12 통과; 증거: `qt-verified-tests.xml`
- 검사: Qt 없이 구성한 Native 전체 검사; 결과: 6/6 통과; 증거: `native-verified-tests.xml`
- 검사: AddressSanitizer·UndefinedBehaviorSanitizer 장치·접근 조정 검사; 결과: 2/2 통과; 증거: `sanitized-verified-tests.xml`
- 검사: 설치 위치를 옮긴 Native 소비자; 결과: 2/2 통과; 증거: `native-consumer-verified-tests.xml`
- 검사: 설치 위치를 옮긴 Qt 소비자; 결과: 8/8 통과; 증거: `qt-consumer-verified-tests.xml`
- 검사: 전체 회귀 검사 체크포인트; 결과: 47/48 통과; 증거: `qt-tests.xml`

전체 검사에서 실패한 `iiFileProvider.workspace_creation`은 워크스페이스 파일 생성
감사이다. iiActorObject의 예제 네 파일과 iiVisualCodec의 예제·USD 구현 두 파일에서
provider 밖의 생성·복사 경로 12건을 보고했다. 해당 외부 모듈을 이번 파일 엔진
교체에 포함하지 않았으며 감사의 조건·제한 시간·허용 목록도 완화하지 않았다.
상세 경로는 `workspace-audit.json`에 있다. 전체 검사 이후의 최종 변경에는 위의
변경 관련 12개와 Native·sanitizer·설치 소비자 검사를 다시 수행했다.

Windows x86_64, Linux aarch64, Android arm64, iOS arm64, Web/WASM에 대해
`Device.cpp`와 `AtomicSave.cpp`의 오브젝트 10개를 교차 컴파일했다.
Android Qt 어댑터의 실제 JNI/content URI 분기도 NDK와 Qt Android 헤더로 컴파일했다.
교차 컴파일 기록은 최종 소스 해시와 일치한다. 이는 해당 소스의 타겟 컴파일 증거이며
전체 SDK의 타겟 링크나 타겟 운영체제에서의 실행 검증을 의미하지 않는다.

설치된 Qt 어댑터의 미해결 심볼에는 QFile/QSaveFile/QTemporaryFile/QFileDevice
메서드가 없고 Native의 동적 링크에는 Qt가 없다. 설치 소비자는 저작 소스 디렉터리의
헤더를 포함하지 않았으며, 동적 로더 기록에서도 `relocated/lib`의 새 라이브러리를
실제로 사용했다. 전역 `~/.local` 설치본은 교체하지 않았고 실제 Society 데이터나
컨테이너는 수정하지 않았다. 이번 검증에서 GUI 앱을 실행하지 않았다.

참조 계약: [Qt 파일 장치](https://doc.qt.io/qt-6.8/qfile.html),
[Qt 안전 저장](https://doc.qt.io/qt-6.8/qsavefile.html),
[Qt QIODevice](https://doc.qt.io/qt-6.8/qiodevice.html).

### 2026-12-13 병합 검증

macOS arm64에서 병합 소스를 iiSDKBuilder로 빌드했다. 전체 79개 검사 중
77개가 최초 통과했고, 이동 설치 SQLite 소비자는 라이브러리 검색 환경을 분리해
재실행했을 때 통과했다. Workspace 전체 파일 생성 경계 검사는 600초에 시간
초과되었으며, 제한 없이 재실행한 결과 1,269건의 위반과 읽지 못한 항목 5건을
보고했다. 이 작업은 보고된 항목을 일괄 수정하거나 검사 성공으로 간주하지 않는다.
Windows x86-64 MinGW GCC 16.2로 AtomicSave와 SourceAccess 검사 소스를 각각
컴파일했지만 Windows에서 링크하거나 실행하지 않았다.


## 2026-12-14 MinGW Windows 휴지통 관찰자

LLVM-MinGW의 Windows 헤더에는 기존 WRL 구현 헤더가 없어 Qt 파일 장치 전체가
컴파일되지 않았다. MinGW 구성에서만 `IFileOperationProgressSink`의 COM 참조와
항목별 결과 관찰을 직접 제공하고, 기존 MSVC의 WRL 경로는 유지한다. 관찰자는
`IUnknown`과 해당 sink의 동일한 객체 식별을 제공하고 각 성공 질의에 참조를
추가한다. 마지막 참조가 해제될 때 소멸하며, 항목 알림과 결과는 원래 Shell
작업을 수행하는 STA 스레드에서만 접근한다. 휴지통 이동, 오류 처리와 실패 시
영구 삭제를 하지 않는 기존 계약은 변경하지 않는다.

MinGW 전용 `iiFileProvider.windows_recycle_observer`는 인터페이스 질의,
동시 참조, 실패·항목 누락·성공 경로 알림을 검사하도록 작성했다. LLVM-MinGW
23과 Windows Qt 6.8.3을 사용한 iiSDKBuilder 전체 라이브러리 빌드에서 이 시험의
Windows 실행 파일과 Qt 어댑터 DLL이 컴파일·링크되었다. 해당 실행 파일은
Windows에서 실행하지 않았고 실제 Shell 휴지통의 동작도 아직 확인하지 않았다.

macOS의 iiSDKBuilder 전체 빌드는 통과했다. 관련 검사 중 파일 장치와 소스 접근은
첫 실행에서 기존 설치본의 호환되지 않는 Native DLL을 로드해 시작하지 못했다.
현재 빌드의 Native 라이브러리 경로를 지정해 각각 재실행하면 통과했고 의존 방향과
CTest 의존 관계 검사는 첫 실행에 통과했다. 이 검사는 MinGW 전용 COM 코드를
실행하지 않는다.


iOS에서는 Qt 파일 어댑터를 정적으로 연결해 각 프레임워크가 별도 Qt 런타임을 포함하지 않도록 한다. Qt 없는 Native 파일 경계는 공유 프레임워크로 유지한다. iiSDKBuilder 기기용 빌드와 설치된 타깃 형식 검사가 통과했으며, 이는 실기기 파일 전송 검증과 별개이다.


번들 SQLite는 `SQLITE_ENABLE_COLUMN_METADATA`를 제공한다. iOS에서 정적 Qt SQLite 드라이버가 요구하는 열의 원본 테이블 정보가 동일한 SQLite 구현에서 해결되도록 하기 위함이다. 고정 버전 SQLite의 FTS5와 확장 로딩 비활성 설정은 유지한다. 이식 소비자 시험은 준비된 질의의 UTF-16 원본 테이블 이름 조회를 실제로 실행한다. 라이브러리 검색 환경을 격리한 전체 이식 시험과 iOS iiSDKBuilder 빌드가 통과했다.

---
수정: Codex (GPT-6) · 2026-12-13 21:31 KST · Windows 긴 경로 병합 계약을 통합

수정: Codex (GPT-6) · 2026-12-13 22:10 KST · 병합 빌드·시험과 미해결 Workspace 감사 결과 기록

수정: Codex (GPT-6) · 2026-12-14 14:41 KST · MinGW 휴지통 관찰자와 플랫폼별 검증 범위 기록

수정: Codex (GPT-6) · 2026-12-15 17:56 KST · iOS Qt 파일 어댑터의 정적 연결 경계를 기록

수정: Codex (GPT-6) · 2026-12-15 19:29 KST · 번들 SQLite 열 메타데이터와 이식 소비자 검증 기록

## 작성·변경 기록

- 변경: Codex | 2026-12-13T21:31:43+09:00 | 일반 경로의 정규화와 파일 별칭 잠금 계약을 통합한다.
- 변경: Codex | 2026-12-13T22:10:25+09:00 | 운영체제별 컴파일과 자동 검사 결과 및 제한을 구분한다.
- 변경: Codex | 2026-12-14T14:41:05+09:00 | MinGW COM 관찰자와 Windows 교차 빌드, macOS 재검증을 기록.
- 변경: Codex | 2026-12-15T17:56:51+09:00 | iOS Qt 파일 어댑터의 정적 연결 경계를 기록.
- 변경: Codex | 2026-12-15T19:29:12+09:00 | 정적 Qt 소비자가 하나의 SQLite에서 열 메타데이터를 얻도록 구성하고 실제 질의로 검증한다.

## Workspace 생성 경계 감사의 외부 소스 범위

`tools/audit_file_creation.py`는 제품과 SDK의 자체 런타임을 검사하며 외부
의존성 구현을 검사 대상에서 제외한다. `SDK/iiVisualCodec/resources/dependencies/sources`는
해당 프로젝트의 출처 기록으로 확인되는 OCCT 등 외부 프로젝트의 압축 해제
원본이므로 순회하지 않는다. 그 이웃의 소스 디렉터리와 다른 프로젝트의 같은
이름을 가진 경로는 계속 검사하며, 픽스처로 이 경계를 확인한다. Workspace
전체 감사의 완료 여부는 실제 실행 결과로 별도 판단한다. Virtual Devices의
`resources/guest-build`, `resources/payloads`, `resources/dependencies`는 문서에
기록된 게스트 빌드 산출물, 동결 소스 복사본과 외부 패키지이므로 같은 방식으로
제외한다. Browser Tools의 배포용 브라우저 엔진과 iiSocietyHelper의 명시된
의존성 스테이지·Windows Qt 도구체인도 원본이 아닌 산출물이다. 해당 앱과
SDK의 현재 소스, 인접 리소스와 다른 프로젝트의 같은 이름은 계속 검사한다.
2026-12-21 macOS의 경계 픽스처 9개는 통과했다. 같은 최종 코드의
`iiFileProvider.workspace_creation`은 600초 제한을 초과했으므로 Workspace
전체 감사 통과는 확인되지 않았다.

---
수정: Codex (GPT-6) · 2026-12-21 15:10 KST · Workspace 감사의 외부 의존성 탐색 범위를 명시한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-21T15:10:00+09:00 | 확인된 추출 원본만 제외하고 인접 자체 소스는 검사하는 계약을 기록한다.
- 변경: Codex | 2026-12-21T15:31:01+09:00 | 확인된 게스트·브라우저·도구체인 산출물 경계를 추가한다.
- 변경: Codex | 2026-12-21T15:50:34+09:00 | 최종 경계 픽스처 결과와 전체 감사 시간 초과를 구분한다.
