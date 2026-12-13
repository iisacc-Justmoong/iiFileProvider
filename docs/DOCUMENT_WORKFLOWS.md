# 문서 접근과 파일 게시

## 계약

이 문서는 iiFileProvider 네이티브 문서 작업과 Python 바인딩의 계약을 정의한다.
경로 선택 UI, 앱별 직렬화, 암묵적인 저장 위치 탐색은 포함하지 않는다. 호출자는
절대 정규화 경로와 필요한 접근 권한을 제공하고 호출 순서와 동시성을 관리한다.

- `NamedSaveDestination`과 `NamedExportDestination`은 구분된 요청으로 디렉터리,
  파일명, 형식과 교체 정책을 검증한다. 파일을 열거나 생성하지 않는다.
- `ScopedDocumentAccessLease`는 선택된 파일의 운영체제 접근 권한과 별도로 지정된
  잠금 파일을 보유한다. 잠금은 참여자들이 같은 잠금 파일을 사용할 때에만 유효하다.
  잠금과 권한은 수명 종료 시 해제한다. 지원하지 않는 권한 유형은 오류로 반환한다.
- `StreamedFilePublication`은 호출자가 소유한 열린 파일 기술자에 제공된 청크를
  쓴다. 기술자는 닫거나 확정하지 않는다. 부분 쓰기와 실패를 반환한다.
  Windows에서 음수·닫힌 기술자나 범위를 벗어난 기술자는 프로세스를 종료하지 않고
  `invalid_descriptor`로 반환하며, 호출자의 스레드별 CRT 오류 처리기를 복원한다.
  설치 소비자 검사는 제공자와 같은 빌드 구성으로 실행한다.
- `AtomicOutputCommit`은 호출자가 완성하고 닫은 임시 파일을 지정된 목적지에
  원자적으로 게시한다. 실패 시 임시 파일을 유지한다. 서로 다른 파일시스템으로의
  복사 대체는 하지 않는다.
- `LinkedAssetFileProbe`는 명시된 일반 파일의 크기와 SHA-256을 제한된 메모리로
  검사한다. 최종 심볼릭 링크를 거부하고 선택적 기대 해시와 비교한다.
- `PresetFileStore`는 호출자가 제공한 이름, 형식과 바이트를 원본 그대로 저장하거나
  `iisacc.preset` 버전 1 공통 봉투로 저장하고 다시 읽는다. 봉투는 바이트 길이와
  SHA-256을 검증한다. 앱별 페이로드의 내용은 해석하지 않는다. 저장 시 호출자가
  사용할 임시 경로와 목적지를 모두 전달한다.

모든 연산은 성공 여부와 진단을 명시적으로 반환한다. 절대 경로 검증은 보안 샌드박스가
아니며 부모 디렉터리를 변경하는 다른 프로세스를 차단하지 않는다. 호출자는 안전한
디렉터리와 권한, 잠금 일관성 및 동시 변경 방지를 제공해야 한다.

## 소유권과 플랫폼

대상 디렉터리와 임시 파일은 호출자가 선택한다. 이름 확인은 파일의 존재 여부나
내용을 바꾸지 않는다. 파일명은 유효한 UTF-8 단일 구성 요소이며 경로 구분자, Windows 금지 문자와
예약 장치명, 마지막 공백·마침표를 허용하지 않는다. 스트림 작업은 호출자가 연 파일이나
파이프·소켓 등의 비디렉터리 기술자의 현재 위치에
청크를 기록하며 부분 쓰기 뒤 실패하면 기록한 바이트 수를 함께 돌려준다. 호출자는
성공한 모든 청크를 쓴 뒤 기술자를 동기화하고 닫아야 한다. `AtomicOutputCommit`은
이 완성된 임시 파일을 지정된 위치로 이동한다. 교체 금지 충돌이나 이동 실패 시
원본 목적지와 임시 파일을 남긴다. 디렉터리 동기화와 정전 후 내구성은 보장하지
않으며 임시 파일의 권한을 목적지 권한으로 자동 변환하지 않는다.

리스에는 기존 일반 잠금 파일과 정확히 하나의 문서 접근 원본이 필요하다. 경로 기반
문서와 잠금 파일은 서로 다른 일반 파일이어야 하며 최종 심볼릭 링크를 거부한다.
이미 열린 기술자를 전달하면 이를 복제해 리스가 소유한다. Linux 문서 포털이나 Android
제공자가 부여한 파일·파이프 기술자도 이 경로로 사용할 수 있다. 공유 또는 배타 잠금을
기다리지 않고 획득하며 충돌하면 `lock_unavailable`을 반환한다. 잠금은 같은 잠금
파일을 사용하는 참여자 사이에서만 유효하며 Windows에서는 해당 파일의 쓰기 권한도
필요하다. 문서를 교체할 때도 잠금 파일은 같은 객체를 가리켜야 한다.

macOS와 iOS 14.2 이상에서는 호출자가 전달한 보안 범위 북마크를 UI 없이 해석하고
경로와 일치하는지 확인한 뒤 접근을 시작한다. 접근은 리스 파괴 시 해제한다. 오래된
북마크는 `stale_bookmark`로 반환하며 갱신은 앱이 수행한다. iOS 파일 제공자의 읽기·쓰기
조정은 앱의 `NSFileCoordinator` 책임이다. 북마크를 생략한 경로 접근은 앱이 이미 가진
운영체제 권한을 사용한다.

Android에서는 현재 스레드의 `JNIEnv`, 유효한 `ContentResolver`와 이미 선택된
`content://` URI를 명시적으로 전달한다. 저장소는 제공자의 파일 기술자를 열어 리스가
소유하며 파이프도 받을 수 있다. `writeAccess`로 쓰기 권한의 필요 여부를 명시한다.
필요하면 `androidMode`로 `r`, `w`, `wa`, `wt`, `rw`, `rwt`를 명시한다. 제공자에 따라
`w`, `wt`, `rwt`는 열 때 내용을 잘라낼 수 있으므로 호출자의 명시적 선택일 때만 사용한다.
이러한 모드로 연 후 후속 확인이 실패해도 이미 발생한 변경은 되돌릴 수 없다.
잠금은 제공자를 열기 전에 획득한다. URI는 퍼센트 인코딩되어야 한다. 제공자의 하위 파일 구간을 나타내는 URI는 Android의
`openFileDescriptor` 계약상 지원하지 않는다. 앱이 이미 가진 영구 URI 권한을 취소하지
않으며 권한의 장기 보존과 갱신은 앱이 제어한다. 리스는 `ParcelFileDescriptor`를 분리하지
않고 보유하므로 정상 종료는 `close`, 오류를 전달한 종료는 `closeWithError`를 사용한다.
제공자가 오류 신호를 지원하지 않으면 파일은 닫되 `error_signal_unavailable`을 반환한다.
읽기에서 EOF를 확인한 뒤 `releaseCheckPeer` 또는 Python의 `close(check_peer_error=True)`로
제공자의 원격 오류 검사를 요청할 수 있다. 제공자가 감지를 지원하지 않으면
`peer_check_unavailable`, 오류가 발견되면 `peer_error`를 반환한다. 검사는 EOF 전에는
대기할 수 있으므로 자동 실행하지 않는다. Java VM은 리스가 종료될 때까지 살아 있어야 한다.

Windows에서는 앱이 전달한 `IStorageItemAccessList` ABI 포인터와 토큰으로 `StorageFile`을
조회하고 네이티브 핸들을 연다. 호출자는 COM을 초기화한 작업 스레드에서 호출해야 한다.
리스 종료는 열린 핸들을
닫되 앱이 소유한 토큰을 삭제하지 않는다. C++/WinRT 및 Windows SDK 지원이 없는 빌드는
`unsupported_scope`를 반환한다. 읽기 전용 기술자를 쓰기 권한으로 승격하지 않는다.
리스 결과의 `descriptor`는 리스가 살아 있는 동안만 빌려 쓰며 호출자가 닫지 않는다.
복제된 기술자는 원래 기술자와 파일 위치 및 원래 접근 권한을 공유한다. 실제 운영체제와 파일시스템의
잠금·권한 동작은 각 플랫폼에 의존한다.

Python에서도 같은 접근 원본을 선택할 수 있다. Linux 문서 포털이 돌려준 파일 기술자는
`execute(None, lock_file, "shared", descriptor=portal_fd)`로 전달한다. Android에서는
`document=None`, `android_uri=uri`, 해당 호출 스레드의 `android_environment`와
`android_resolver` 포인터 값을 전달한다. Windows에서는 `document=None`,
`windows_token=token`, `windows_access_list=access_list_pointer`를 전달한다.
포인터의 유효 기간과 JNI·COM 스레드 조건은 앱이 보장한다. 포털 선택이나 영구 권한
발급 UI를 호출하지 않으며, 앱이 취득한 접근 원본을 리스가 열린 동안 유지한다.

WebAssembly의 libc 잠금 함수는 성공을 가장하는 스텁이므로 문서 리스는
`unsupported_lock`을 반환한다. 이 구성의 원자적 파일 게시는 `unsupported_operation`을
반환하며 브라우저 파일 핸들 권한 관리도 구현하지 않는다. 브라우저에서 실제 잠금과
게시를 제공하려면 앱이 별도 호스트 인터페이스를 연결해야 한다.

자산 검사는 최종 심볼릭 링크를 거부하고 최대 바이트 수를 넘기지 않으며 SHA-256을
계산한다. 검사 중 크기 또는 수정 시간이 달라지면 실패한다. 같은 크기와 수정 시간으로
변경된 경우까지 감지하는 잠금이나 보안 경계는 아니다. 결과는 그 시점의 관측값이다.

## 공통 프리셋 봉투 버전 1

원본 방식은 전달한 바이트를 그대로 저장하며 이름과 형식은 호출자가 관리한다. 공통
봉투는 ASCII 매직 `iifp.preset/1`과 줄바꿈, UTF-8 JSON 헤더의 바이트 길이를 나타내는
10진수와 줄바꿈, 그 길이만큼의 JSON, 이후 페이로드 원본 바이트 순서이다. JSON의
필수 필드는 `schema: "iisacc.preset"`, 정수 `version: 1`, 문자열 `name`과 `format`,
페이로드 바이트 수 `size`, 소문자 16진 SHA-256 `sha256`이다. 최대 헤더는 65,536
바이트이며 페이로드 상한은 호출자가 정한다. 읽기는 스키마, 길이 및 해시를 검증한다.
알 수 없는 메타데이터는 조용히 버리지 않고 `unsupported_preset`으로 거부하며 원본
파일을 보존한다.

쓰기 요청에는 존재하지 않는 별도 임시 경로가 필요하다. 저장소는 임시 파일을 배타적
생성하고 동기화한 후 목적지에 원자적으로 게시한다. 실패하면 자신이 생성한 임시
파일을 정리한다. 부모 디렉터리는 만들지 않으며 기존 임시 파일을 덮어쓰지 않는다.
페이로드 형식 자체의 유효성과 앱별 스키마는 호출자의 책임이다.

## 사용 및 진단

C++ 소비자는 `iiFileProvider::Native`에 연결하여 `<iiFileProvider>` 또는
`<DocumentWorkflows.h>`를 포함한다. `IIFILEPROVIDER_BUILD_DOCUMENT_WORKFLOWS=OFF`로
해당 기능을 제외할 수 있다. Python은 `ii_file_provider`에서 같은 객체를 가져오며
각 생성자에 사용할 네이티브 라이브러리의 명시적 경로를 전달한다. `execute` 결과의
`ok`, `code`, `message`를 확인한다. C++ 리스는 `execute`에 `DocumentLeaseAction::Release`를
넘겨 종료 진단을 확인한다. Python `close()`도 종료 결과를 반환하고, `with`에서 종료에
실패하면 예외로 알린다. 소멸자는 예외 없는 최종 해제 수단이며 종료 진단을 반환할 수 없다.
호출자 제공 경로, 기술자, 잠금 파일과 바이트의 소유권은 호출자에게 남는다.

다음 Python 함수는 앱이 제공한 문서와 잠금을 획득한 뒤 버전형 프리셋을 저장한다.
각 경로, 이름, 형식, 바이트 상한은 앱에서 전달한다.

```python
from ii_file_provider import PresetFileStore, ScopedDocumentAccessLease

def save_preset(library, document, lock_file, destination, stage,
                name, format_name, payload, limit):
    with ScopedDocumentAccessLease(library) as lease:
        access = lease.execute(document, lock_file, "exclusive")
        if not access["ok"]:
            return access
        return PresetFileStore(library).execute(
            "write", destination, encoding="versioned", stage=stage,
            name=name, format=format_name, data=payload,
            limit=limit, overwrite=True)
```

주요 실패 코드는 `invalid_path`, `invalid_name`, `invalid_source`,
`lock_unavailable`, `unsupported_scope`, `already_exists`, `limit_exceeded`,
`hash_mismatch`, `invalid_preset`, `unsupported_preset`이다. 모든 실패가 이 목록에
한정되지는 않으며 원래 메시지와 부분 쓰기량도 결과에서 확인한다.

운영체제 권한과 잠금의 원래 계약은 [Apple의 보안 범위 URL 설명](https://developer.apple.com/documentation/foundation/nsurl?changes=_2)과
[Microsoft의 파일 범위 잠금 설명](https://learn.microsoft.com/en-us/windows/win32/fileio/locking-and-unlocking-byte-ranges-in-files)을
참고한다. 특히 운영체제와 파일시스템별 잠금 동작을 같은 강도의 보안 격리로 취급하지 않는다.
[Android ContentResolver 문서](https://developer.android.com/reference/android/content/ContentResolver#openFileDescriptor(android.net.Uri,%20java.lang.String))와
[Windows 저장소 핸들 문서](https://learn.microsoft.com/en-us/windows/win32/api/windowsstoragecom/nf-windowsstoragecom-istorageitemhandleaccess-create)는
제공자별 파일 기술자 생성과 제약을 설명한다.

## 검증과 미확인 범위

프로젝트를 iiSDKBuilder로 구성할 때 `IIFILEPROVIDER_BUILD_DOCUMENT_WORKFLOWS`는
기본적으로 켜져 있다. 호스트 JVM을 이용한 Android JNI 모의 검사까지 포함하려면
JDK와 JNI 헤더를 준비하고 `IIFILEPROVIDER_TEST_ANDROID_JNI_HOST=ON`을 지정한다.
구성한 빌드 디렉터리에 대해 다음 명령으로 문서 작업 전용 검사를 다시 실행할 수 있다.
선택한 빌드에 JNI 검사가 등록되지 않았다면 해당 항목은 실행되지 않는다.

```sh
ctest --test-dir "$IIFILEPROVIDER_CONFIGURED_BUILD" \
  -R 'iiFileProvider.Native.(DocumentWorkflows|AndroidJniHost)' --output-on-failure
```

2026-11-26에 iiSDKBuilder로 macOS 네이티브 구성, iOS arm64 정적 구성,
Android arm64-v8a 구성과 WebAssembly 정적 구성을 빌드했다. Android의 사용 가능한
NDK 28은 기존 `std::stop_token` 구현에 `-fexperimental-library` 옵션이 필요했다.
macOS에서는 C++ 계약, Python 계약 18건, 설치된 C++·Python 소비자 및 모의 Android
JNI 제공자를 자동 검사했다. JNI 검사는 다른 스레드의 해제, Unicode 오류 전달,
원격 오류와 오류 채널 부재를 포함한다. WebAssembly는 Node 테스트에서 잠금과 원자적
게시 미지원 결과 및 게시 실패 시 임시 파일 보존을 확인했다.

첫 전체 회귀 64건 중 63건은 통과했고 `iiFileProvider.workspace_creation`은
워크스페이스 전체 복구·의존성 트리 검색 중 600초 제한으로 종료됐다. 이후 최종
구성에서 문서 작업 및 JNI 전용 CTest 4건은 모두 통과했다. 이 4건과 위 워크스페이스
검사를 제외한 나머지 회귀는 61건 중 57건이 통과했다. 실패한 기존 검사 중
`object_package_cli`는 임시 디렉터리 정리 단계에서 실패했으나 단독 재실행은 통과했고,
`Native.SourceAccess`도 지연 조건 실패 후 단독 재실행은 통과했다.
`object_store`는 CTest의 60초 제한을 두 번 넘겼으며 같은 테스트 실행 파일을 시간
제한 없이 실행했을 때 계약 검사는 통과했다. `portable_sqlite`는 CTest의 360초
제한을 두 번 넘겼다. 두 번째 시도에서 생성된 설치본의 소비자 검사 5건은 따로
모두 통과했지만, 이는 전체 시간 제한 내 통과를 뜻하지 않는다.

Windows MinGW 전체 교차 빌드는 기존 `Presentation.cpp`가 요구하는 USN 선언이
해당 헤더에 없어 실패했다. 새 Windows 토큰 어댑터는 C++/WinRT 헤더와 검증용 호환
선언을 사용해 별도 교차 컴파일·링크했으며 이는 Windows SDK 전체 빌드나 실행 검증을
뜻하지 않는다.

실제 macOS 샌드박스 북마크 발급, iOS·Android 기기의 문서 제공자, Windows의 실제
FutureAccessList와 Linux 포털, 브라우저 권한 UI에서는 실행하지 않았다. 해당 권한은
앱과 운영체제의 발급·설정 상태에 따라 실패할 수 있으며, 위 빌드와 모의 테스트를
실기기 동작의 증거로 사용해서는 안 된다.
