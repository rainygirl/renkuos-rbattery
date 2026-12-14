# R Battery

[English](README.md) | [한국어](README.ko.md)

Haiku용 Deskbar 트레이 배터리 표시기입니다. 트레이에는 작은 배터리 아이콘만
표시되고, 마우스를 올리면 퍼센트와 충전 상태가 나옵니다.

![Deskbar 트레이의 R Battery 항목](docs/deskbar-tray.png)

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

## AI 사용 고지

R Battery의 일부는 AI 코딩 도구(Anthropic Claude)의 도움을 받아 개발했습니다.
모든 코드는 작성자가 검토하고 테스트했습니다.

## 라이선스

MIT
