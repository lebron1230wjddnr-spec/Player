# melonDS Android 개인 수정판 (한국어) — 작업 안내

Claude Code가 이 저장소에서 작업할 때 읽는 문서예요.

이 앱은 melonDS Android(rafaelvcaetano/melonDS-android, GPLv3)를 개인용으로 고친 것이에요.
- 원본 버전: 2.0.1, 커밋 909647b
- 사용자는 한국어로 쉽게 설명해 주기를 원해요.
- 원인과 결과를 이어서 설명하고, 확인하지 않은 내용에는 [추측]이라고 표시해요.

## 위치
- 저장소: GitHub `lebron1230wjddnr-spec/Player` (비공개)
- 브랜치: **`melonds`**
  - `main` 브랜치는 예전에 직접 만들던 에뮬레이터라서 지금은 쓰지 않아요.
- `melonds` 브랜치의 기록: 원본 스냅샷 커밋 1개가 맨 앞에 있고, 그 뒤에 수정 커밋들이 이어져요.

## 받기
```
git clone -b melonds --recurse-submodules https://github.com/lebron1230wjddnr-spec/Player.git melonds-ko
```
서브모듈 4개를 함께 받아요: melonDS-android-lib, oboe, faad2, enet.
- 서브모듈은 원본 커밋을 그대로 가리켜요.
- melonDS 코어(melonDS-android-lib)를 고친 내용은 `patches/melonDS-android-lib/*.patch`에 있어요.
  - 빌드할 때 `app/CMakeLists.txt`가 `git apply`로 자동 적용해요. 이미 적용돼 있으면 건너뛰어요.
  - 그래서 로컬 서브모듈은 "수정됨"으로 보이는 게 정상이에요. 서브모듈 쪽에서 커밋하지 마세요.
  - 코어를 더 고칠 때는 서브모듈에서 고친 뒤 `git -C melonDS-android-lib diff > patches/melonDS-android-lib/0001-homebrew-eeprom.patch`처럼 패치를 다시 만들어요. 새 주제라면 `0002-...patch`로 새 파일을 만들어요.

## 빌드
- **Android Studio**
  - 폴더를 열고 Build Variant를 `gitHubProdRelease`로 고르면 돼요.
  - 디버그 빌드는 `gitHubProdDebug`예요.
- **명령줄**: `./gradlew :app:assembleGitHubProdRelease`
- **필요한 것**: JDK 21, NDK, CMake 3.22.1. compileSdk는 37이고 minSdk는 24예요.
- **서명 설정**: `local.properties`에 아래 4줄을 넣어요.
  ```
  MELONDS_KEYSTORE=<저장소경로>/signing/personal.jks
  MELONDS_KEYSTORE_PASSWORD=melondsko
  MELONDS_KEY_ALIAS=melonds
  MELONDS_KEY_PASSWORD=melondsko
  ```
- **서명 키를 바꾸면 안 되는 이유** (둘 중 하나라도 해당하면 문제가 생겨요):
  1. 이미 설치된 앱 위에 덮어 설치할 수 없게 돼요.
  2. 구글 연동에 쓰는 SHA-1이 바뀌어서 구글 클라우드 설정을 다시 해야 해요.
  - SHA-1 값: `E1:06:AC:45:ED:0B:AE:84:2A:99:EE:4C:17:F4:CD:2E:F2:8D:07:30`
- **applicationId**: `me.magnum.melonds.ko`
  - 원본 앱과 따로 설치돼요.
  - 코드의 namespace와 패키지는 원본 그대로 `me.magnum.melonds`예요.
- **CI**: `.github/workflows/melonds-ko.yml`
  - `melonds` 브랜치에 push하면 APK를 빌드해요.
  - 빌드한 APK는 릴리스 태그 `melonds-latest`에 `melonds-ko.apk`로 올라가요.

## 지금까지 넣은 기능 (커밋 순서)
1. **5b5a472 한국어**
   - `values-ko/strings.xml`에 전체 번역을 넣었어요.
   - 설정 → 일반 → 언어에서 고를 수 있어요. 이 메뉴는 `app_language` 항목이고, `AppCompatDelegate.setApplicationLocales`로 언어를 바꿔요.
   - `locales_config.xml`을 추가했어요.
2. **컨트롤러**
   - 원본에 이미 있는 기능이에요: 설정 → 조작 → 키 설정. 블루투스와 USB 컨트롤러를 모두 써요.
3. **453088f 두 기기 연결** (`ui/duallink/`)
   - `DualScreenHost`: 본체(게임을 실행하는 기기)에서 화면을 보내요.
     - 일시정지 메뉴의 "두 기기 연결"로 켜요.
     - 화면은 `MelonEmulator.takeScreenshot()` 버퍼(256x384 ARGB)를 RGB565로 바꾸고 Deflate로 압축해서 보내요.
   - `RemoteScreenActivity`: 받는 기기에서 화면을 보여 주고, 받는 기기의 터치와 버튼을 본체로 보내요.
   - `DualLinkActivity`: ROM 목록 ⋮ → 두 기기 연결 메뉴예요.
   - `DualLink.kt`: 공통 코드예요. 상대 기기를 UDP 방송으로 찾아요.
   - 사용하는 포트: 화면은 TCP 47800과 UDP 47801, 세이브는 TCP 47802와 UDP 47803이에요.
   - 연결 방식: 핫스팟이나 같은 Wi-Fi예요. 본체 쪽 기기가 핫스팟을 켜는 상황을 기준으로 만들었어요.
   - `SaveTransfer.kt`: 기기끼리 .sav 파일을 직접 옮겨요. 받는 쪽의 원래 파일은 .bak으로 보관해요.
4. **8e1b209 보낼 화면 고르기**
   - 받는 기기에서 고르거나, 위 / 아래 / 두 화면 / 자동 중에서 골라요.
   - 자동은 고른 화면이 60프레임 넘게 비어 있으면 다른 화면을 보내요. 한 화면만 쓰는 게임을 위한 기능이에요.
   - 고른 값은 prefs `dual_link/screen_mode`에 저장돼요.
5. **2b75ef6 DSi 기능 제거**
   - 사용자가 "3DS 기능을 지우자"고 했는데, melonDS에는 3DS 기능이 없어서 DSi 기능으로 해석했어요.
   - 바꾼 내용:
     - `RuntimeConsoleType.DSi`를 DS로 연결했어요.
     - 기본 콘솔을 DS로 바꿨어요.
     - ROM 설정의 콘솔 선택, DSiWare 관리, DSi 펌웨어 부팅 메뉴를 없앴어요.
     - DSi 바이오스와 카메라 설정은 `isPreferenceVisible=false`로 숨겼어요.
     - `DSiFirmwareShortcutSetupActivity`를 `enabled=false`로 막았어요.
   - DSi 코드 자체는 남아 있어요.
6. **2b75ef6 배속**
   - 일시정지 메뉴 → 배속에서 0.1~5.0배를 0.1 단위로 정해요.
   - 0.5, 1.0, 1.5, 2.0, 2.5는 바로 고르는 버튼이 있어요.
   - 고른 값은 prefs `emulation/speed`에 저장돼요.
   - 네이티브 쪽은 `MelonDSAndroidJNI.cpp`의 `baseSpeed`와 `setEmulationSpeed`예요. 목표 fps를 60 × 배속으로 맞춰요. 빨리감기가 꺼져 있을 때만 적용돼요.
7. **9d605f6 구글 계정 동기화** (`ui/cloudsync/`)
   - 구글 드라이브의 `appDataFolder`(앱 전용 공간)를 써요. 라이브러리는 `play-services-auth` 22.0.0의 `AuthorizationClient`이고, 권한 범위는 `drive.appdata`예요.
   - 드라이브는 REST API를 `HttpURLConnection`으로 직접 불러요. 해당 코드는 `DriveApi.kt`에 있어요.
   - 클라우드에 올라가는 파일:
     - `sav/<세이브>`
     - `st/<ROM이름>.ml0~8`: 상태 저장
     - `rom/<ROM 파일>`
     - `library.json`: 플레이 시간, 마지막 플레이 시각
   - 같은 게임 찾기: 파일 이름이 같거나, `appProperties.hash`가 ROM의 retroAchievementsHash와 같으면 같은 게임으로 봐요.
   - 동기화 판단: 마지막 동기화 때의 MD5(prefs `cloud_sync/md5:<이름>`)와 비교해요.
     - 이 기기에서만 바뀌었으면 올려요.
     - 클라우드에서만 바뀌었으면 받아요.
     - 둘 다 바뀌었으면 더 최근 것을 쓰고, 진 쪽은 .bak으로 보관해요.
   - 빈 세이브(전부 0xFF 또는 0x00)는 "없는 것"으로 봐요. 새 기기에서 게임을 먼저 켜서 생긴 빈 세이브가 더 최근이라는 이유로 클라우드의 진짜 세이브를 덮던 문제를 막으려고 넣었어요.
   - [클라우드 세이브 골라서 받기 (되돌리기)] 버튼: 클라우드의 세이브와 상태 저장(밀려난 `.bak` 포함)을 골라 이 기기로 받아요. 이 기기 파일은 `.bak`으로 보관하고, 다음 동기화 때 클라우드에도 올라가요.
   - ROM 목록 화면의 `onResume`에서 자동 동기화가 돌아요. 세이브와 상태 저장만 맞추고, 1분에 한 번까지만 돌아요.
   - 사용자는 Google Cloud 콘솔에 Android OAuth 클라이언트를 등록해야 해요. 설정 방법은 `docs/구글계정-연결-설정방법.md`에 있어요.
   - 2026-12-09에 등록을 마쳤어요. 프로젝트 `melonds-ko`에서 Drive API를 켰고, 동의 화면은 외부 / 테스트 중 상태예요. 테스트 사용자 1명을 넣었고, Android 클라이언트(`me.magnum.melonds.ko` + 위 SHA-1)를 만들었어요.
     - 이 등록 전에는 앱에서 연결하면 코드 10이 나왔어요. 다른 계정으로 연결하려면 그 계정을 테스트 사용자로 추가해야 해요.
8. **홈브루 세이브 칩 (언더테일 DS 한국어판)**
   - 문제: 언더테일 DS(`Undertale_DS_KO.nds`, 홈브루, 게임 코드 `####`)가 부팅 직후 "Error accessing savefile."로 멈춰요.
     - 이 게임은 DSi 모드면 `sd:/Undertale.sav` 파일에 저장하고, DS 모드면 게임카드의 8KB EEPROM 세이브 칩(SPI)에 저장해요.
     - 이 앱은 DSi 모드를 뺐으니 DS 모드로 돌고, 세이브 칩을 찾아요.
     - 그런데 원본 melonDS는 홈브루 카트(`CartHomebrew`)에 세이브 칩을 달지 않아요. 칩 응답이 0xFF(칩 없음)로 나와서 게임이 예외를 던져요.
     - ROM 역어셈블로 확인한 위치: 세이브 초기화 `0x02003944`, 칩 상태 검사 `0x02003a48`, 오류 처리 `0x02003b20`.
   - 고친 내용 (`patches/melonDS-android-lib/0001-homebrew-eeprom.patch`)
     - `CartHomebrew`에 8KB EEPROM을 넣었어요. `CartRetail`의 일반 EEPROM 동작(주소 2바이트)과 같아요.
     - 세이브는 다른 게임처럼 `<ROM이름>.sav`로 저장돼요. 그래서 구글 동기화와 세이브 옮기기도 그대로 써요.
     - 상태 저장에 `NDHB` 섹션을 추가했어요. 이 섹션이 없는 예전 상태 저장도 불러올 수 있어요(`Savestate::HasSection` 추가).
   - 앱 쪽 (`MelonInstance::shouldDirectBoot`)
     - 홈브루는 "부팅 화면 보기"를 켜도 항상 펌웨어를 건너뛰고 바로 시작해요.
     - 이유: 홈브루는 암호화된 보안 영역이 없어서 실제 펌웨어로 부팅하면 실패할 수 있어요 [추측].
   - 게임 데이터(`nitro:/`)는 이 ROM의 NitroFS(BlocksDS 계열)가 argv가 없으면 카드 읽기 명령(0xB7)으로 읽어요. 이 읽기가 막혔던 문제는 9번이에요.
9. **홈브루 카드 읽기 (언더테일 검은 화면)**
   - 문제: 8번을 넣은 APK에서 언더테일이 검은 화면으로 멈췄어요(사용자 폰에서 확인).
     - 이 ROM의 NitroFS 카드 읽기 코드(`0x0201A3E0`)는 ROMCTRL에 고정값 `0xE97F3FFF`를 써요. 여기에 비트 30(WR, 쓰기 방향)이 켜져 있어요.
     - 원본 melonDS의 `NDSCartSlot::ReadROMData()`는 WR 비트가 켜져 있으면 0을 돌려주고 전송을 진행하지 않아요.
     - 그래서 파일 이름 표(FNT, ROM `0x02DF8C00`)의 첫 8바이트를 영원히 기다리고, 화면은 검은색으로 멈춰요.
   - 고친 내용 (`patches/melonDS-android-lib/0002-homebrew-card-read-wr-bit.patch`)
     - WR 비트가 켜져 있어도 카드가 이 명령을 읽기로 처리했으면(`TransferDir == 0`) 데이터를 돌려줘요.
     - 상용 게임은 이렇게 방향이 어긋나는 경우가 없어요. 어긋나면 예전에도 멈췄을 거라 다른 게임에는 영향이 없다고 봐요 [추측].
   - PC에서 확인한 것 (`tools/headless-runner`, 아래 참고)
     - 수정 전: 60초 동안 같은 FNT 섹터만 읽으며 멈춤(재현).
     - 수정 후: 인트로("어느 날, 두 종족 사이에 전쟁이 일어났다.") → 타이틀 → 이름 입력 → 이름 확인 화면까지 진행.
     - 세이브 칩: 상태 응답 0x00, 쓰고 다시 읽기, 쓰기 허용 없이 쓰면 무시, `.sav` 8192바이트 저장까지 확인.
     - 게임 안 세이브 포인트에서 실제로 저장하는 것은 거기까지 가지 못해서 확인하지 못했어요.

## PC에서 ROM 돌려 보기 (`tools/headless-runner`)
- 화면 없이 melonDS 코어(패치 적용된 서브모듈)로 ROM을 돌리고, 화면을 BMP로 저장해요. 폰 없이 원인을 찾을 때 써요.
- 준비: 서브모듈에 패치가 적용돼 있어야 해요(한 번 빌드했거나 `git -C melonDS-android-lib apply ../patches/melonDS-android-lib/0001-...patch` 등).
- 빌드: 컴파일러로 PyPI의 `ziglang`(clang 포함)을 써요. 시스템에 설치하지 않아도 돼요.
  ```
  uv run --with ziglang python -I tools/headless-runner/build.py <출력폴더>
  ```
  - MSVC로는 코어가 빌드되지 않아요(GCC 문법).
- 실행: `harness.exe <ROM> <sav> <프레임수> <화면저장폴더> [-q] [shot=N] [A@300-306 START@400-406 ...]`
  - 환경 변수 `CARDTRACE=N`: N프레임까지 카드 레지스터와 ARM9 레지스터를 매 프레임 찍어요.
  - `DUMPAT=주소 DUMPLEN=길이`: 마지막 프레임에 메모리(DTCM 포함)와 스택을 찍어요.
  - `SPITEST=N`: N프레임에서 세이브 칩에 쓰기/읽기 시험을 하고 끝내요.
- `bmp2png.py`로 BMP를 PNG로 바꿔요.
- JIT 없이 인터프리터로 돌아요. 폰은 JIT를 쓰므로 JIT만의 문제는 여기서 안 보여요.

## 실기기에서 확인 안 된 것 (전부)
지금까지는 CI 빌드만 통과했고, 실제 폰이나 태블릿에서는 한 번도 시험하지 못했어요. 사용자 폰에서 확인해야 할 것은 아래와 같아요. 시험용 게임은 포켓몬 화이트2(512MB)예요.
- 한국어 전환
- 두 기기 연결
  - 핫스팟으로 상대 기기를 자동으로 찾는지
  - 화면 지연
  - 받는 기기의 터치가 제 위치에 들어가는지
- 자동 화면 모드
- 배속을 바꿨을 때 소리가 어떻게 되는지
- 구글 연동
  - 코드 10(설정 오류)이 나오는지
  - 512MB ROM을 나눠서 올리는 기능
  - 새 기기에서 복원
  - .bak 보관
- 언더테일 DS 한국어판
  - 8번만 넣은 APK(ae6ddaa)는 폰에서 검은 화면 → 9번으로 고침.
  - 9번 APK가 폰에서 부팅되는지, 세이브 포인트에서 저장하고 껐다 켰을 때 이어서 되는지
  - PC(`tools/headless-runner`)에서는 이름 확인 화면까지 진행되는 것을 확인했어요.

## 남은 할 일 / 아이디어
- 사용자 실기기 테스트 결과를 반영해서 버그 고치기
- 두 기기 연결에 블루투스나 Wi-Fi Direct 방식 추가하기 (사용자가 "나중에"라고 했어요)
- 배속을 바꿀 때 소리 피치 처리하기 [추측: 지금은 오디오가 늘어지거나 끊길 수 있어요]
- 구글 동기화의 자동 백업 시점을 늘리기 (지금은 ROM 목록으로 돌아올 때만 돌아요)

## 규칙
- ROM, BIOS, 펌웨어는 절대 커밋하지 않아요. 앱은 사용자가 가진 파일만 불러와요.
- 사용자는 GitHub에서 내려받는 것보다 APK 파일을 바로 받는 것을 원해요.
- 커밋 메시지는 한국어로 써요.
