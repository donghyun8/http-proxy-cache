# 단계별 구현

2025년 1학기 시스템 프로그래밍 과제의 단계별 C 소스. 각 단계의 작성자·작성일 주석을 포함한 파일을 수록.

| 단계 | 소스 | 주요 구현 |
| --- | --- | --- |
| 1-2 | [proxy_cache.c](1-2/proxy_cache.c) | SHA-1 캐시, HIT/MISS, 파일 로그 |
| 1-3 | [proxy_cache.c](1-3/proxy_cache.c) | 프로세스 생성과 종료 처리 |
| 2-2 | [proxy_cache.c](2-2/proxy_cache.c) | HTTP 요청과 소켓 통신 |
| 2-3 | [proxy_cache.c](2-3/proxy_cache.c) | 웹 서버 중계와 시그널 처리 |
| 2-4 | [proxy_cache.c](2-4/proxy_cache.c) | 응답 캐싱과 로그 통합 |
| 3-1 | [proxy_cache.c](3-1/proxy_cache.c) | 공유 로그의 세마포어 동기화 |
| 3-2 | [proxy_cache.c](3-2/proxy_cache.c) | 스레드 기반 로그 기록 |

1-1·2-1의 요구사항은 [개발 단계](../README.md#개발-단계)에 포함하며, 이 디렉토리에는 해당 단계의 독립 실행본을 수록하지 않음.

기본 `make` 대상은 [`src/`](../src/)의 통합 실행 코드. 과제 소스는 당시 단계별 동작과 설계 변화를 살펴보는 용도.

[1-3 제출 보고서](../docs/reports/proxy-1-3-report.pdf) · [설계 설명](../docs/architecture.md) · [README](../README.md)
