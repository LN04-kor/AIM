# PKOS 통신 규약 (버전 1)

이 문서는 PKOS 부품, broker, init, CLI 사이에서 주고받는 메시지의 **규범 명세**다. 구현(`src/lib/proto.c`)은 이 문서를 따르며, 다른 언어로 작성한 부품도 이 문서만 보고 구현할 수 있어야 한다. 이름·인터페이스·텍스트의 철자 규칙은 `docs/manifest.md` §3과 같다.

## 1. 전송

- `AF_UNIX`, `SOCK_SEQPACKET` 소켓을 쓴다. **패킷 하나가 메시지 하나**다. 메시지를 여러 패킷으로 나누거나 여러 메시지를 한 패킷에 담지 않는다.
- 파일 디스크립터는 `SCM_RIGHTS` 제어 메시지로 **최대 1개** 첨부한다. 다른 제어 메시지(예: `SCM_CREDENTIALS`)는 규약에 없다.
- 길이 0인 패킷은 보내지 않는다. 수신자는 길이 0을 상대의 연결 종료(EOF)와 구별할 수 없으므로 EOF로 처리한다.

## 2. 와이어 형식

모든 정수는 **리틀 엔디언**이다.

```
헤더 (8바이트)
  u16 version     = 1
  u16 type        메시지 종류 (§4)
  u32 body_len    본문 바이트 수 = 패킷 길이 - 8
본문 (body_len 바이트): TLV의 나열
  u16 tag         0이 아닌 값
  u16 len         value 바이트 수
  value           len 바이트
```

| 제한 | 값 |
|---|---|
| 메시지 전체(헤더 + 본문) | 8 이상 4096바이트 이하 |
| TLV 개수 | 0 이상 16 이하 |
| 같은 tag | 한 메시지에 한 번만 |
| TLV 사이 여백, 본문 뒤 남는 바이트 | 없음(본문은 TLV로 정확히 채워진다) |

- `version`이 1이 아니면 잘못된 메시지다.
- `type` 0과 10~99는 예약되어 있어 잘못된 메시지다. 1~9는 시스템 메시지(§4), 100~65535는 응용 메시지(§6)다.
- TLV 순서는 자유다. 송신자는 넣은 순서대로 보내고, 수신자는 순서에 의존하지 않는다.
- 같은 메시지 내용은 같은 바이트열로 인코딩된다(여백·패딩 없음). 구현은 디코딩한 메시지를 다시 인코딩하면 원래 바이트열이 나와야 한다.

## 3. 태그와 값 형식

| tag | 이름 | 값 형식 |
|---|---|---|
| 1 | `NAME` | 부품 이름. `^[a-z][a-z0-9-]*$`, 1~63바이트 |
| 2 | `IFACE` | 인터페이스. `^[a-z][a-z0-9.]*@[1-9][0-9]*$`, 1~63바이트 |
| 3 | `REASON` | u32(정확히 4바이트). 1 = `NOT_DECLARED`, 2 = `NO_PROVIDER`, 3 = `MALFORMED` |
| 4 | `PEER` | 상대 부품 이름. `NAME`과 같은 형식 |
| 5 | `TEXT` | 텍스트. 엄격한 UTF-8(과잉 인코딩, 서로게이트, U+10FFFF 초과 금지), 제어 문자 금지(C0, DEL, C1). 단 LF와 TAB은 허용. CR 금지. 빈 문자열 허용 |

- 문자열 값에는 NUL이 없고, 끝에 NUL을 붙이지 않는다.
- 시스템 메시지에서는 위 형식이 **수신 시 검사된다**. 응용 메시지에서는 tag 번호와 값의 뜻을 응용이 정하며, 수신자가 값을 직접 검사해야 한다(텍스트라면 TEXT 규칙으로 검사한다. `pkos_msg_get_text`).

## 4. 시스템 메시지

| type | 이름 | 방향 | 필수 tag | 선택 tag | fd |
|---|---|---|---|---|---|
| 1 | `REGISTER` | init → broker | `NAME` | | 1개 필수(부품 소켓) |
| 2 | `UNREGISTER` | init → broker | `NAME` | | 없음 |
| 3 | `CONNECT` | 부품 → broker | `IFACE` | | 없음 |
| 4 | `CONNECT_OK` | broker → 요청 부품 | `IFACE` | | 1개 필수(채널 끝) |
| 5 | `DENIED` | broker → 요청 부품 | `REASON` | `IFACE` | 없음 |
| 6 | `INCOMING` | broker → 제공 부품 | `IFACE`, `PEER` | | 1개 필수(채널 끝) |
| 7 | `RECONCILE` | CLI → init | | | 없음 |
| 8 | `RESULT` | init → CLI | `TEXT` | | 없음 |
| 9 | `STATUS` | CLI → init | | | 없음 |

표에 없는 tag가 있거나, 필수 tag가 없거나, fd 개수가 표와 다르면 잘못된 메시지다.

## 5. 수신 규칙

수신자는 패킷 하나를 받을 때마다 다음 중 하나로 판정한다.

1. **정상:** §2~§4를 모두 만족한다. 첨부 fd가 있으면 close-on-exec로 받는다.
2. **연결 종료:** 길이 0 패킷(§1).
3. **잘못된 메시지:** 4096바이트를 넘어 잘린 패킷, 제어 데이터가 잘림, fd가 2개 이상, `SCM_RIGHTS` 이외의 제어 메시지, §2~§4 위반. 이때 수신자는
   - 받은 fd를 **모두 닫는다**(fd 누수 방지).
   - 연결은 유지하고 다음 패킷을 계속 받는다.
   - broker는 `DENIED{REASON=MALFORMED}`로 응답한다(`IFACE`는 넣지 않는다).
4. **소켓 오류:** 수신 자체가 실패. 해당 연결을 정리한다.

송신자는 수신자가 잘못된 메시지로 판정할 메시지를 보내지 않는다. 구현의 송신 함수는 그런 메시지를 보내지 않고 오류(`EINVAL`)를 돌려준다.

## 6. 메시지 흐름

### 6.1 broker (Task 5)

- init은 부품을 띄울 때 broker와 연결된 소켓 쌍을 만들어 한쪽을 부품의 fd 3으로 주고, 다른 쪽을 `REGISTER{NAME}`에 첨부해 broker에 넘긴다. 부품을 멈추면 `UNREGISTER{NAME}`을 보낸다.
- 부품은 fd 3으로 `CONNECT{IFACE}`를 보낸다. broker는 요청자의 매니페스트 `requires`와 실행 중인 제공자를 대조한다.
  - 허용: broker가 `SOCK_SEQPACKET` 소켓 쌍을 만들어 제공자에게 `INCOMING{IFACE, PEER=요청자}` + 한쪽 끝, 요청자에게 `CONNECT_OK{IFACE}` + 다른 쪽 끝을 보내고, 자기 사본을 닫는다. 이후 데이터는 broker를 거치지 않는다.
  - 거부: `DENIED{IFACE, REASON}`. `REASON`은 `NOT_DECLARED`(requires에 없음) 또는 `NO_PROVIDER`(제공자가 실행 중이 아님).
- 부품 소켓에서 연결 종료나 소켓 오류가 나면 broker는 그 부품을 실행 목록에서 뺀다.
- broker는 부품 소켓을 non-blocking으로 다룬다. 응답을 읽지 않는 부품 때문에 broker가 멈추지 않게 하기 위해서다(송신이 `EAGAIN`이면 그 부품을 정리한다).

### 6.2 init 제어 소켓 (Task 7)

- CLI는 `ROOT/run/pkos/init.sock`(`SOCK_SEQPACKET`)에 연결한다.
- `RECONCILE` → init이 현재 세대를 다시 읽고 재조정한 뒤 `RESULT{TEXT="ok generation <n>"}`, 실패하면 `RESULT{TEXT="error: <이유>"}`.
- `STATUS` → `RESULT{TEXT=<부품마다 "<name> running|stopped|failed" 한 줄>}`.

## 7. 응용 메시지 (Task 6)

응용 메시지는 broker가 만든 직통 채널 안에서만 오간다. type은 100 이상, 형식 검사는 §2(구조)까지만 공통이다.

| 인터페이스 | type | 방향 | 내용 |
|---|---|---|---|
| `log.write@1` | 100 `LOG_WRITE` | 클라이언트 → logd | `TEXT`: 기록할 한 줄. 응답 없음. logd는 TEXT 규칙으로 검사하고, 어긋나면 버린다 |
| `time.now@1` | 110 `TIME_GET` | 클라이언트 → clockd | 본문 없음 |
| `time.now@1` | 111 `TIME_VALUE` | clockd → 클라이언트 | `TEXT`: `CLOCK_REALTIME` 초, 10진수 |

## 8. 예

`CONNECT{IFACE="time.now@1"}` (22바이트):

```
01 00  03 00  0e 00 00 00          version 1, type 3, body_len 14
02 00  0a 00  74 69 6d 65 2e 6e 6f 77 40 31    IFACE, len 10, "time.now@1"
```

`DENIED{REASON=NO_PROVIDER}` (16바이트):

```
01 00  05 00  08 00 00 00
03 00  04 00  02 00 00 00
```

## 9. 버전 규칙

- 이 문서의 어떤 규칙이라도 수신 판정을 바꾸는 변경(새 시스템 type, 새 tag, 제한 변경)은 `version`을 올린다.
- 버전 1 수신자는 버전 1이 아닌 메시지를 잘못된 메시지로 처리한다. 버전 협상은 1단계 범위가 아니다.
