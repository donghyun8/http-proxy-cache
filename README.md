# HTTP Proxy & Cache Server

**C로 구현한 다중 프로세스 HTTP 캐시 프록시 서버**

URL을 파일 캐시로 관리하는 프로그램에서 출발해, 브라우저의 HTTP 요청 중계와 응답 저장, 프로세스 간 동기화, 스레드 기반 로그 기록까지 단계적으로 확장한 시스템 프로그래밍 프로젝트.

`C11` · `Linux` · `POSIX Socket` · `fork` · `pthread` · `System V Semaphore` · `OpenSSL`

| 항목 | 내용 |
| --- | --- |
| 프로젝트 시기 | 2025.03 ~ 2025.06 |
| 개발 환경 | Ubuntu · GCC · Make |
| 주요 주제 | 네트워크 I/O, 프로세스·스레드의 수명, 파일 캐시, 공유 자원 동기화 |

[실행 방법](#빠른-시작) · [요청 처리 구조](#요청-처리-구조) · [개발 단계](#개발-단계) · [코드 구성](#코드-구성) · [설계 설명](docs/architecture.md)

## 주요 구현

- **HTTP 요청 중계:** 연결마다 자식 프로세스를 생성하고, GET 요청을 웹 서버에 전달해 응답을 클라이언트로 중계.
- **SHA-1 파일 캐시:** URL 해시의 앞 3자리를 디렉토리, 나머지 37자리를 파일명으로 사용. HIT 시 저장된 응답을 그대로 반환.
- **완료된 응답 저장:** 임시 파일에 응답을 기록하고, 전송 완료 후 이름을 변경해 캐시에 반영. 오류·타임아웃·불완전 응답은 캐시에서 제외.
- **로그 동기화:** 자식 프로세스가 생성한 로그 스레드에서 HIT/MISS 기록. System V 세마포어의 P/V 연산으로 프로세스 간 파일 접근 조정.
- **자원 정리:** SIGCHLD로 자식 프로세스 회수. 종료 시 처리 중인 요청을 기다린 뒤 로그·소켓·세마포어 정리.

## 요청 처리 구조

```mermaid
flowchart LR
    Browser[클라이언트] -->|HTTP GET| Parent[부모 프로세스<br/>accept · fork]
    Parent --> Worker[자식 프로세스<br/>요청 파싱 · URL 해싱]
    Worker --> Lookup{캐시 조회}
    Lookup -->|HIT| Cache[파일 캐시]
    Cache -->|저장된 응답| Browser
    Lookup -->|MISS| Origin[웹 서버]
    Origin --> Relay[자식 프로세스<br/>응답 중계 · 저장]
    Relay -->|응답 전달| Browser
    Relay -->|전송 완료 후 반영| Cache
    Worker --> LogThread[로그 스레드]
    LogThread --> Semaphore[세마포어 P/V]
    Semaphore --> Log[공유 로그 파일]
```

로그 스레드는 응답 처리와 함께 실행하고, 자식 프로세스가 종료되기 전에 합류. 네트워크 전송 버퍼는 문자열이 아닌 **바이트 배열**로 처리해 HTML과 바이너리 응답을 동일한 경로로 전달.

## 빠른 시작

Ubuntu 또는 Windows의 WSL Ubuntu 터미널에서 실행.

### 1. 빌드

```bash
sudo apt-get update
sudo apt-get install -y build-essential libssl-dev python3 curl
make
```

### 2. 프록시 실행

```bash
./build/proxy_cache
```

기본 주소는 `127.0.0.1:39999`. 캐시와 로그는 현재 디렉토리의 `.proxy-cache/`에 생성.

```bash
./build/proxy_cache --port 39999 --data-dir .proxy-cache --timeout 10
```

| 옵션 | 기본값 | 설명 |
| --- | --- | --- |
| `--port` | `39999` | 프록시가 수신할 로컬 포트 |
| `--data-dir` | `.proxy-cache` | 캐시·로그 저장 디렉토리 |
| `--timeout` | `10` | 소켓 송수신 및 연결 대기 제한 시간(초) |

### 3. 로컬 서버로 HIT/MISS 확인

다른 터미널에서 테스트용 웹 서버 실행.

```bash
mkdir -p /tmp/proxy-origin
printf '<h1>Hello, proxy cache</h1>\n' > /tmp/proxy-origin/index.html
python3 -m http.server 8080 --bind 127.0.0.1 --directory /tmp/proxy-origin
```

같은 URL로 두 번 요청.

```bash
curl --noproxy "" -i -x http://127.0.0.1:39999 http://127.0.0.1:8080/index.html
curl --noproxy "" -i -x http://127.0.0.1:39999 http://127.0.0.1:8080/index.html
```

프록시 터미널에서 첫 요청은 MISS, 다음 요청은 HIT로 표시.

```text
MISS http://127.0.0.1:8080/index.html
HIT  http://127.0.0.1:8080/index.html
```

두 번째 요청부터는 웹 서버를 종료해도 캐시된 응답을 받을 수 있음. 프록시는 `Ctrl+C`로 종료.

### 4. 통합 테스트

```bash
make test
```

Python 표준 라이브러리의 로컬 HTTP 서버와 임시 디렉토리를 사용하는 **11개 통합 테스트**. 외부 웹 사이트나 별도 Python 패키지 없이 실행.

| 검증 항목 | 확인 내용 |
| --- | --- |
| 캐시 MISS → HIT | 웹 서버 종료 후에도 동일 응답 반환, SHA-1 저장 경로 확인 |
| HTML·바이너리 전송 | 로그 스레드 실행 중에도 응답 전체를 바이트 단위로 전달 |
| 동시 요청 | 20개 요청의 응답과 로그 행 확인 |
| 시간 초과·불완전 응답 | 504 응답, 임시 파일 정리, 불완전 응답 재사용 방지 |
| 요청·응답 경계 | 분할 수신된 요청 헤더, Content-Length 없는 응답 처리 |
| 종료·재시작 | 세마포어 해제, 같은 포트 재사용, 캐시 유지 |

## 개발 단계

| 단계 | 구현 주제 |
| --- | --- |
| 1-1 | URL 해싱과 캐시 디렉토리·파일 생성 |
| 1-2 | HIT/MISS 판별과 로그 기록 |
| 1-3 | `fork`·`waitpid`로 프로세스 생성·회수 |
| 2-1 | 소켓 기반 서버·클라이언트 통신 |
| 2-2 | 브라우저의 HTTP 요청 처리 |
| 2-3 | 웹 서버 요청 전달과 시그널·타임아웃 처리 |
| 2-4 | HTTP 응답 캐싱과 로그 통합 |
| 3-1 | 세마포어를 이용한 공유 로그 동기화 |
| 3-2 | 스레드를 이용한 로그 기록 |

[단계별 코드](coursework/README.md) · [1-3 제출 보고서와 흐름도](docs/reports/proxy-1-3-report.pdf)

## 코드 구성

단계별 제출 코드는 `coursework/`에 보관. `src/`는 최종 구현을 기능별로 분리하고, 응답 I/O와 종료 처리를 보완한 코드.

| 파일 | 역할 |
| --- | --- |
| [main.c](src/main.c) | 옵션, 리스닝 소켓, 자식 프로세스·시그널 관리 |
| [connection.c](src/connection.c) | 요청 하나의 HIT/MISS 분기와 처리 순서 |
| [request.c](src/request.c) | 요청 헤더 수신, URL 파싱, 웹 서버 요청 구성 |
| [network.c](src/network.c) | 웹 서버 연결, 응답 중계, 응답 길이 확인 |
| [cache.c](src/cache.c) | SHA-1 경로, 캐시 조회·저장·반영 |
| [log.c](src/log.c) | 로그 스레드, 프로세스 간 세마포어 동기화 |
| [io.c](src/io.c) | 부분 쓰기·인터럽트 처리, 파일 복사, 오류 응답 |
| [proxy.h](include/proxy.h) | 구성·요청·캐시·로그 구조체와 모듈 인터페이스 |

## 구현 범위

IPv4의 HTTP GET 요청과 URL 기반 파일 캐시를 다룸. 웹 서버 요청은 URL·Host·Connection·Accept를 사용한 HTTP/1.0 GET으로 구성하며, 캐시에는 완료된 `200` 응답의 헤더와 본문을 함께 저장.

HTTPS CONNECT, 인증·쿠키 전달, 캐시 유효기간·재검증은 구현 범위에 포함하지 않음. Transfer-Encoding 응답은 중계하되 캐시하지 않음.

## 배운 점

- **동시 실행과 공유 자원은 별도 문제:** `fork`로 요청을 나눠도 로그 파일은 공유되므로, 프로세스 간 동기화가 필요.
- **작업 분리와 수명 관리의 연결:** 로그를 스레드로 옮기는 것에 더해, 응답 처리가 끝나기 전에 프로세스가 종료되지 않도록 합류 시점을 설계.
- **네트워크 I/O의 경계:** 한 번의 `read`·`write`가 요청 또는 응답 전체를 의미하지 않으므로, 수신 누적·부분 쓰기·종료 조건을 함께 고려.
- **캐시의 완성 시점:** 파일이 존재하는 것과 응답이 완전하게 저장된 것은 다르므로, 기록 중인 파일과 읽을 수 있는 캐시를 구분.
