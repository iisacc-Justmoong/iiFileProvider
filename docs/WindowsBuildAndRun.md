# iiFileProvider: Windows 빌드 및 실행

## Windows x64 설치

`SDK`를 포함하는 디렉터리의 PowerShell에서 `.\SDK\Windows\Install.ps1 --only iiFileProvider`을 실행한다. `--plan`을 추가하면 버전과 순서만 확인한다. [공통 설치 안내](../../Windows/README.md)에 외부 의존성, 설치 위치와 보고서 형식이 있다.

Windows에서 파일 이름 변경에 실패하면 이동 작업의 오류 코드를 별도 값으로 유지한다. 대상이 이미 존재하는 경우의 실패 처리에서 원본과 기존 대상의 내용이 보존되는지 `tests/file_crud.cpp`로 검사한다. 이 모듈은 iiSDKBuilder를 준비하기 전에 구축하며 Compatibility를 같은 위치에 설치한다. 전체 설치에서는 별도 Core I/O 어댑터도 같은 위치에 설치한 후 그 소비자를 빌드한다.

아래의 날짜별 실행 기록은 해당 시점의 결과이다. 현재 설치 결과의 근거는 이번 실행의 `installation.json`이며, 실행 검증은 별도 `verification.json`에서 확인한다.

> 아래 실행 결과는 Core I/O 어댑터 분리 이전 기록이다. 현재 Core I/O는 `example/CoreIO`를 별도로 구성하고 iiSDKCore와 iiFileProvider Native를 소비자에서 연결한다.

파일 I/O, 임시 파일·카탈로그·미리보기와 Native/C/Python/Qt 어댑터를 제공하는 저장소 SDK이다.

검증 기록 갱신: `2026-10-20T02:45:37+09:00`. 변경 전 소스 기준 commit: `ae5463a2bad7d811e402fe3fb68cb50351566b7a`. 아래 결과는 이번 변경을 포함한 작업 트리의 검증이다.

## 당시 검증 상태

Release 빌드·실행 검사·설치를 완료하였다. 등록 검사 37개 중 37개 통과, 0개 실패, 0개 skip이다.

## 이 프로젝트의 의존성과 실행 범위

선행 workspace SDK는 다음과 같다. 각각의 Windows 지침에 따라 실행 검증과 설치를 완료한 뒤 진행한다.

- [iiSDKCore](../../../SDK/iiSDKCore/docs/WindowsBuildAndRun.md)

- Core I/O 구성을 위해 iiSDKCore Runtime이 필요하다. Qt 어댑터에는 Qt Core/Gui/Test 6.8.3이 필요하다.
- vcpkg SQLite는 FTS5와 JSON1을 포함한다. 실행 시 vcpkg의 완전한 sqlite3.dll이 LibreOffice의 축소 DLL보다 먼저 검색되어야 한다.

프로젝트별 Windows 조건은 다음과 같다.

- 현재 Native 0.8.2의 `cache_change_token`은 미리보기 메타데이터 발행과 같은 native 잠금으로 파일 변경 시각을 읽는다. Python 어댑터와 DLL을 같은 설치에서 사용한다.
- 실행 중인 소비자가 설치 DLL을 사용하면 Windows가 덮어쓰기를 막을 수 있다. 해당 소비자를 종료한 뒤 설치를 다시 수행한다.

## 환경 준비

PowerShell에서 이 프로젝트 루트로 이동한 뒤 순서대로 실행한다. workspace 배치는 `Workspace/SDK/<이름>`을 전제로 한다.

검증 도구는 MSVC 19.51 x64, Windows SDK 10.0.28000, CMake 4.4.4, Ninja 1.13.2이다. 개발 shell은 빌드 재현을 위해 Python 3.14.8을 선택하며 시스템 기본 Python 3.15.0과 구분한다.

```powershell
$ErrorActionPreference = 'Stop'
$project = (Get-Location).Path
$workspace = (Resolve-Path -LiteralPath '../..').Path
. (Join-Path $workspace 'SDK/Windows/Enter-DevEnvironment.ps1')
Set-Location -LiteralPath $project
$python = (Join-Path $workspace 'Tools/Python314/tools/python.exe').Replace('\', '/')
$compiler = (Get-Command cl.exe -ErrorAction Stop).Source.Replace('\', '/')
$toolchain = (Join-Path $workspace 'Tools/vcpkg/scripts/buildsystems/vcpkg.cmake').Replace('\', '/')
$msvcInclude = (Join-Path $workspace 'SDK/Windows/WindowsMsvcPrefix.cmake').Replace('\', '/')
$prefix = (Join-Path $env:USERPROFILE '.local/SDK/iiFileProvider').Replace('\', '/')
```

`Enter-DevEnvironment.ps1`은 Qt MSVC kit, vcpkg, 설치된 SDK의 검색 경로와 UTF-8 설정을 준비한다. `CMAKE_PREFIX_PATH`의 디렉터리 존재만으로 의존성 검증을 대신하지 않는다. 선행 SDK의 실행 검사와 설치를 먼저 완료해야 한다.

## 구성과 빌드

```powershell
$configure = @(
    '-S', '.', '-B', 'build', '-G', 'Ninja'
    '-DCMAKE_BUILD_TYPE=Release'
    "-DCMAKE_C_COMPILER=$compiler"
    "-DCMAKE_CXX_COMPILER=$compiler"
    "-DCMAKE_INSTALL_PREFIX=$prefix"
    "-DCMAKE_PREFIX_PATH=$env:CMAKE_PREFIX_PATH"
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain"
    '-DVCPKG_TARGET_TRIPLET=x64-windows'
    "-DCMAKE_PROJECT_INCLUDE=$msvcInclude"
    "-DPython3_EXECUTABLE=$python"
    "-DPython_EXECUTABLE=$python"
    '-DQt6_DIR=C:/Qt/6.8.3/msvc2022_64/lib/cmake/Qt6'
    '-DBUILD_TESTING=ON'
    '-DIIFILEPROVIDER_BUILD_CORE_IO=OFF'
    '-DIIFILEPROVIDER_BUILD_NATIVE_API=ON'
    '-DIIFILEPROVIDER_BUILD_QT_API=ON'
    '-DIIFILEPROVIDER_BUILD_TOOLS=ON'
    '-DIIFILEPROVIDER_USE_BUNDLED_SQLITE=OFF'
)
& cmake @configure
if ($LASTEXITCODE -ne 0) { throw 'CMake 구성 실패' }
$cache = Get-Content -LiteralPath 'build/CMakeCache.txt' -Raw
if ($cache -notmatch '(?m)^CMAKE_BUILD_TYPE:STRING=Release\r?$') {
    throw 'Release 구성이 유실되었음. 같은 구성 인수에 --fresh를 추가하여 다시 구성할 것'
}
& $python (Join-Path $workspace 'SDK/Windows/Configure-WindowsNinja.py') (Join-Path $project 'build')
if ($LASTEXITCODE -ne 0) { throw 'Ninja MSVC 의존성 설정 실패' }
cmake --build build --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { throw '빌드 실패' }
```

모든 생성 파일은 이 프로젝트의 `build/` 아래에 둔다. 컴파일러는 위에서 확인한 절대 경로를 사용한다. 기존 캐시가 다른 compiler 또는 generator를 사용한다면 같은 구성 인수에 `--fresh`를 추가하여 다시 구성한다. MSVC 키트와 MinGW 또는 Debug/Release 라이브러리를 혼합하지 않는다.

`WindowsMsvcPrefix.cmake`와 `Configure-WindowsNinja.py`는 MSVC include 출력 언어를 Ninja에 맞추고 UTF-8 실행 manifest를 적용한다. 빌드 병렬도는 4로 제한하며 실행 검사는 직렬로 수행한다.

## 실행과 확인

원자적 발행·rename, 캐시 토큰, SQLite 카탈로그, Python 어댑터 및 설치 DLL 실행을 검증한다.

```powershell
$dllDirectories = @(Get-ChildItem -LiteralPath build -Recurse -Filter '*.dll' -File |
    Select-Object -ExpandProperty DirectoryName | Sort-Object -Unique)
$env:PATH = (@($dllDirectories) + @($env:PATH)) -join ';'
$env:QSG_RENDER_LOOP = 'basic'
ctest --test-dir build -C Release --output-on-failure --parallel 1 --no-tests=error
if ($LASTEXITCODE -ne 0) { throw '전체 실행 검사 실패' }
```

현재 빌드에 실제 등록된 실행 경로의 예는 `iiFileProvider.portable_sqlite`, `iiFileProvider.presentation_catalog`, `iiFileProvider.file_catalog`이다. 전체 목록은 `ctest --test-dir build -N`으로 확인한다.

## 설치와 배포 범위

전체 테스트가 통과한 구성만 설치한다. skip된 선택 기능은 지원·실행 범위를 별도 기록한다.

```powershell
cmake --install build --config Release --prefix "$prefix"
if ($LASTEXITCODE -ne 0) { throw '설치 실패' }
```

설치 파일은 `build/install_manifest.txt`와 실제 prefix의 파일을 대조한다. 소비자 실행 시 prefix의 `bin`과 필요한 vcpkg DLL을 검색할 수 있어야 한다.

## 검증 근거

- 빌드 정의: [CMakeLists.txt](../CMakeLists.txt)와 프로젝트 테스트 등록이다.
- 이번 실행 결과: [Windows SDK 전체 검증 기록](https://github.com/iisacc-Justmoong/SDK/blob/main/Windows/Verification-20261020.md)이다.
- 프로젝트별 실행 로그와 JUnit은 같은 검증 디렉터리에 보관한다. 로그의 종료 코드, 실패·skip 목록과 실제 실행 범위를 함께 확인한다.

전체 SDK의 실행·설치와 커밋 조건은 [공통 Windows 검증 도구](https://github.com/iisacc-Justmoong/SDK/blob/main/Windows/README.md)에서 재현한다. 원본 JSON·JUnit·상세 로그는 로컬 `Workspace/build/maintenance/20261019-221920-sdk-recovery/final/`에 보관하며 Git에는 포함하지 않는다. 이 프로젝트의 성공은 제품·다른 플랫폼·별도 계정 및 물리 장치의 실연동을 대신하지 않는다.

---
수정: Codex (GPT-6) · 2026-12-27 12:21 KST · Windows x64 일괄 설치 경로와 iiFileProvider의 패키지 검증 조건을 기록한다.

## 작성·변경 기록

- 변경: Codex | 2026-12-27T12:21:25+09:00 | Windows x64 일괄 설치 경로와 iiFileProvider의 패키지 검증 조건을 기록한다.
