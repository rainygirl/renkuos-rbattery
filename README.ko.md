# R Battery

[English](README.md) | [한국어](README.ko.md)

Haiku용 Deskbar 트레이 배터리 표시기입니다. 트레이에는 작은 배터리 아이콘만
표시되고, 마우스를 올리면 퍼센트, 충전 상태, 남은 시간, 배터리 성능이 나옵니다.

![Deskbar 트레이의 R Battery 항목](docs/deskbar-tray.png)

## 보여 주는 것

- **남은 시간**: 배터리로 쓸 때는 다 닳을 때까지, 충전 중에는 완충까지 걸리는
  시간입니다. 소비율을 최근 몇 분에 걸쳐 평균(지수 이동 평균)하고, 충전기를
  꽂거나 뺀 직후 30초는 건너뛰므로 값이 크게 흔들리지 않습니다. 1분 동안
  측정하기 전에는 "계산 중…"으로 표시합니다. 배터리가 소비율을 알려 주지
  않으면 충전량이 줄어드는 속도로 계산합니다.
- **배터리 성능**: 마지막 완충 용량을 설계 용량에 대한 퍼센트로 나타냅니다.
- **배터리 정보**(아이콘 클릭): 충전량, 평균 소비율, 배터리 성능, 충전 사이클,
  전압, 종류, 제조사, 모델, 일련번호를 펌웨어가 알려 주는 만큼 보여 줍니다.
  ACPI 4.0 이전 펌웨어는 충전 사이클을 알려 주지 않습니다. 예를 들어 Sony
  VAIO P는 "Lion"과 "Sony Corporation"만 알려 주고 충전 사이클, 모델,
  일련번호는 알려 주지 않습니다.
- **배터리 성능 기록**(아이콘 메뉴의 "배터리 성능 기록…"): 현재 배터리 성능과
  그 변화를 그래프로 보여 줍니다. 트레이 항목이 실행 중일 때 하루에 한 번
  날짜, 완충 용량, 설계 용량, 배터리 성능, 충전 사이클을 작은 텍스트 파일
  `~/config/settings/rbattery_health`에 기록합니다. R Battery가 실행되지 않은
  날은 기록이 없고, 1년쯤 지난 기록은 한 달에 하나만 남깁니다. 설계 용량을
  알려 주지 않는 배터리는 성능을 기록할 수 없고, 충전 사이클이 없으면 없다고
  표시합니다.
- **알림**: 배터리 부족(기본 15%)과 배터리 위험(기본 7%) 알림을 방전할 때마다
  한 번씩 보내고, 충전기를 꽂으면 다시 준비합니다. 충전이 끝났을 때 알림도
  켤 수 있습니다. 아이콘 메뉴나 명령줄(아래)에서 설정합니다.

문구는 로케일 환경설정의 선호 언어에 따라 영어나 한국어로 나옵니다.

## pkgman으로 설치

| Haiku | 저장소 추가 |
| --- | --- |
| 32비트 x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64` |
| arm64 | `pkgman add-repo http://pkgman.rainygirl.com/arm64` |

```sh
pkgman install rbattery
rbattery            # 트레이에 추가합니다. 재부팅 후에도 유지됩니다
```

트레이에서 빼려면: `rbattery --remove`

명령줄에서도 볼 수 있습니다(트레이 항목이 없어도 됩니다):

```sh
rbattery --print        # 한 줄: 충전량, 상태, 배터리 성능
rbattery --info         # 배터리가 알려 주는 모든 값(원시 값 포함)
rbattery --health       # 배터리 성능 기록 창
rbattery --history      # 기록된 배터리 성능 출력
rbattery --watch 5      # 5초마다 측정값, 평균 소비율, 남은 시간 추정,
                        # 보낼 알림을 출력
rbattery --settings     # 알림 설정 보기
rbattery --set warning=20 critical=5 full=on    # 0이면 그 알림을 끕니다
```

설정은 `~/config/settings/rbattery_settings`에 저장되며, 실행 중인 트레이
항목은 `--set`으로 바꾼 값을 바로 반영합니다.

배터리가 없는 환경(가상 머신 등)에서 시험할 때는 `RBATTERY_FAKE_BATTERY`에
파일 경로를 주거나 `~/config/settings/rbattery_fake_battery` 파일을 만들면
드라이버 대신 그 파일에서 배터리 값을 읽습니다. 파일 내용은
`cat /dev/power/acpi_battery/0`이 출력하는 드라이버의 텍스트 보고서와 같고,
`Cycle Count N` 줄을 더할 수 있습니다. `RBATTERY_TODAY=YYYY-MM-DD`는 기록할
날짜를 정합니다.

`pkgman add-repo`가 `Operation not supported`로 실패하면 그 이미지의 네트워크
킷에 TLS가 없는 것입니다. `https://` 대신 `http://`를 사용하세요.

또는 명령 한 줄로 설치할 수도 있습니다. 아키텍처에 맞는 저장소를 알아서 고릅니다([설명](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ko.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rbattery
```

## 소스에서 설치

Haiku 머신에서:

```sh
make deploy         # 빌드 후 ~/config/non-packaged/bin 에 복사하고 트레이에 추가
```

32비트 x86 하이브리드에서는 기본 `g++`(gcc2)로 빌드하세요. Deskbar는 자신과
같은 아키텍처의 리플리컨트만 로드합니다.

`make test`는 남은 시간 추정, 알림 규칙, 번역을 합성한 배터리 데이터로
시험합니다(아무 C++ 컴파일러로 되며 Haiku가 필요 없습니다).
`tools/cross-build.sh <arch>`와 `tools/make-hpkg.sh <arch>`는 Docker와 RenkuOS
빌드 트리가 있는 다른 컴퓨터에서 x86_gcc2, x86_64, arm64용 바이너리와 패키지를
만듭니다.

## AI 사용 고지

R Battery의 일부는 AI 코딩 도구(Anthropic Claude)의 도움을 받아 개발했습니다.
모든 코드는 작성자가 검토하고 테스트했습니다.

## 라이선스

MIT
