# PKOS 1단계(CLI 시제품) 구현 계획

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Linux LTS 커널 위에서 OS 기능을 격리된 부품으로 실행하고, 선언된 통로만 연결하며, CLI로 기능을 넣고 빼고 롤백하는 시제품을 QEMU에서 부팅되는 상태로 만든다.

**Architecture:** `pkos-init`(PID 1)이 활성 구성 세대를 읽어 부품을 샌드박스 안에서 의존성 순서대로 띄운다. 부품마다 broker와 연결된 소켓 하나(fd 3)를 주고, `pkos-broker`가 매니페스트에 선언된 연결만 허용해 직통 소켓을 넘긴 뒤 빠진다. `pkos` CLI는 기능 카탈로그와 세대 저장소를 조작하고 init에 재조정(reconcile)을 요청한다. 공통 로직(매니페스트, 카탈로그, 의존성 그래프, 세대, 메시지 코덱, 정책, 클라이언트)은 정적 라이브러리 `libpkos`에 둔다.

**Tech Stack:** C11(clang, glibc 정적 링크), GNU make, Linux 커널 API(네임스페이스, seccomp BPF, Landlock, cgroup v2), Python 3 표준 라이브러리(테스트 전용), QEMU(x86_64), busybox(테스트 이미지의 콘솔 셸 전용).

**Spec:** `docs/superpowers/specs/2026-12-14-pkos-design.md`

## Global Constraints

- 배포 코드는 전부 C11이다. 컴파일 플래그는 `-std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror`.
- 단위 테스트는 `-fsanitize=address,undefined`로 실행한다. 매니페스트 파서와 메시지 디코더는 libFuzzer 대상이 있어야 한다.
- 외부 라이브러리는 libc만 쓴다. seccomp 필터는 libseccomp 없이 `<linux/filter.h>`로 직접 만든다. 의존성을 줄이고 LGPL 정적 링크 조건을 피하기 위해서다.
- 개발 도구는 Python 3 표준 라이브러리와 sh만 쓴다. pytest, pexpect는 쓰지 않는다.
- 라이선스는 MIT다. 새 소스 파일 첫 줄에 `/* SPDX-License-Identifier: MIT */`를 넣는다.
- 고정 경로(모두 `--root` 접두사 적용):
  - 카탈로그: `/pkos/system`
  - 세대 저장소: `/pkos/state`
  - 바이너리: `/pkos/bin`
  - init 제어 소켓: `/run/pkos/init.sock`
- 부품 실행 환경: fd 3은 broker 소켓이고, 환경 변수 `PKOS_COMPONENT=<이름>`이 설정된다.
- 인터페이스 이름 형식은 정규식 `^[a-z][a-z0-9.]*@[1-9][0-9]*$`이고 최대 63바이트다. 부품과 기능 이름은 `^[a-z][a-z0-9-]*$`이고 최대 63바이트다.
- 메시지 최대 크기는 4096바이트, 메시지당 TLV는 최대 16개, 프로토콜 버전은 1이다.
- 1단계 단순화: 하나의 인터페이스는 카탈로그 전체에서 한 부품만 제공한다(카탈로그 검증 오류로 강제). 기능 수는 최대 64개, 부품 수도 최대 64개다.
- CLI의 사용자 메시지는 한국어이고, 각 태스크에 적힌 문자열을 그대로 쓴다. 데몬 로그는 영어 `<프로그램>: <메시지>` 형식이다.
- 모든 커밋은 `lino/zealous-albattani-fdg994` 브랜치에 한다.
- 이 계획에서 다루지 않는 설계 항목: memfd 기반 대용량 데이터 경로(8절), 부팅 시 이전 세대 선택(10절), microVM(9절), 호환 구역과 GUI. 설계 문서 12절의 1단계 범위에 들어 있지 않기 때문이다.

## Review Focus

1. **잘못되거나 적대적인 매니페스트:** CR 문자, 255바이트를 넘는 줄(256바이트부터), 중복 키, 알 수 없는 키, 4096바이트를 넘는 파일(4097바이트부터), 잘못된 UTF-8, 제어 문자가 들어오면 줄 번호가 담긴 오류로 거부해야 하고 크래시는 없어야 한다. 마지막 줄의 줄바꿈이 없는 파일은 정상으로 받아들여야 한다. → Task 1 테스트
2. **broker에 들어오는 망가진 메시지:** 잘린 헤더, 잘못된 버전, 본문 끝을 넘는 TLV 길이, 17개 이상의 TLV, 예상치 못한 첨부 fd가 오면 `DENIED(MALFORMED)`로 응답하거나 무시하고, 첨부 fd는 닫고, 계속 서비스해야 한다. → Task 4, Task 5 테스트
3. **세대 저장소 손상:** 커밋 도중 실패하거나, 세대 파일이 카탈로그에 없는 기능을 담고 있으면 `current`는 마지막 유효 세대를 유지해야 한다. init은 유효하지 않은 현재 세대 대신 가장 최근의 유효 세대로 부팅해야 한다. → Task 3, Task 7 테스트
4. **즉시 죽는 부품(크래시 루프):** 실행 파일이 없거나 바로 종료하면 10초 안에 최대 3회 재시작한 뒤 `failed`로 표시해야 하고, init은 계속 동작해야 한다. → Task 7 테스트
5. **비대화형 CLI:** stdin이 tty가 아니고 `-y`도 없으면, 확인이 필요한 변경은 멈춤 없이 `취소됨`을 출력하고 종료 코드 1로 끝나야 하며 세대는 그대로여야 한다. → Task 8 테스트

---

## 파일 구조

```
Makefile                         빌드/테스트 진입점
docs/manifest.md                 매니페스트 명세 (Task 1)
docs/protocol.md                 통신 규약 명세 (Task 4)
docs/benchmarks.md               측정 결과 (Task 11)
src/lib/manifest.{h,c}           매니페스트 파서
src/lib/catalog.{h,c}            카탈로그 로드/검증/조회
src/lib/graph.{h,c}              기능 의존성: 추가 닫힘, 제거 영향, 검사, 부품 순서
src/lib/generation.{h,c}         세대 저장소
src/lib/proto.{h,c}              메시지 코덱 + fd 전달 송수신
src/lib/policy.{h,c}             broker 연결 허용 판단
src/lib/client.{h,c}             부품용 클라이언트 API
src/broker/broker.{h,c}, main.c  pkos-broker
src/init/supervisor.{h,c}        부품 테이블, 시작/정지/재시작/재조정
src/init/sandbox.{h,c}           네임스페이스, UID, seccomp, Landlock, cgroup
src/init/main.c                  pkos-init (PID 1 설정, 이벤트 루프, 제어 소켓)
src/cli/pkos.c                   pkos CLI
components/{logd,clockd,probe}.c 데모 부품
system/components/*.comp         데모 부품 매니페스트
system/features/*.feat           데모 기능 매니페스트
system/default-features          첫 부팅 기능 목록
tests/unit/check.h               단위 테스트 매크로
tests/unit/test_*.c              단위 테스트 (파일당 실행 파일 하나)
tests/fixtures/...               테스트용 카탈로그
tests/fuzz/fuzz_{manifest,proto}.c
tests/integration/test_host.py   호스트 모드 통합 테스트
tests/integration/test_qemu.py   QEMU 통합 테스트
tests/bench/bench.c              IPC 벤치마크
scripts/fetch-kernel.sh, scripts/mkimage.sh
```

---

### Task 1: 빌드 골격, 테스트 하네스, 매니페스트 명세와 파서

**Files:**
- Create: `Makefile`, `.gitignore`(`build/`), `tests/unit/check.h`, `docs/manifest.md`, `src/lib/manifest.h`, `src/lib/manifest.c`, `tests/unit/test_manifest.c`, `tests/fuzz/fuzz_manifest.c`

**Interfaces:**
- Produces:
```c
#define PKOS_NAME_MAX 64
#define PKOS_PATH_MAX 256
#define PKOS_LIST_MAX 16
enum pkos_kind { PKOS_KIND_COMPONENT = 1, PKOS_KIND_FEATURE = 2 };
struct pkos_manifest {
    enum pkos_kind kind;
    char name[PKOS_NAME_MAX];
    char title[128];                 /* feature 전용 */
    unsigned version;                /* component 전용, >= 1 */
    char exec[PKOS_PATH_MAX];        /* component 전용, 절대 경로 */
    int locked;                      /* feature 전용 */
    int n_provides; char provides[PKOS_LIST_MAX][PKOS_NAME_MAX];
    int n_requires; char requires[PKOS_LIST_MAX][PKOS_NAME_MAX];
    int n_components; char components[PKOS_LIST_MAX][PKOS_NAME_MAX]; /* feature 전용 */
    int n_ro_paths; char ro_paths[PKOS_LIST_MAX][PKOS_PATH_MAX];
    int net;                         /* 0/1, 기본 0 */
    unsigned long long memory_max;   /* 바이트. 0 = 키 생략 = 제한 없음(명시적 0은 오류) */
};
int pkos_manifest_parse(const char *buf, size_t len, struct pkos_manifest *out, char *err, size_t errlen);
int pkos_manifest_load(const char *path, struct pkos_manifest *out, char *err, size_t errlen);
/* 0 = 성공, -1 = 실패. err에는 "line N: <이유>" 형식 */
```
- `check.h`: `CHECK(cond)`, `CHECK_EQ(a,b)`, `CHECK_STREQ(a,b)` 매크로를 제공한다. 실패하면 파일, 줄, 식을 stderr에 찍고 실패 카운터를 올린다. `CHECK_DONE()`은 실패가 있으면 1을 반환한다.
- Makefile 타깃: `all`, `test-unit`, `fuzz`. 이후 태스크가 `test-host`, `image`, `test-qemu`, `bench`를 추가한다. 라이브러리 소스는 `src/lib/*.c`이고 `build/libpkos.a`로 묶는다. 단위 테스트는 새니타이저 빌드인 `build/asan/libpkos.a`에 링크한다. `test-unit`은 `tests/unit/test_*.c`를 각각 실행 파일로 빌드해 모두 실행한다.

**매니페스트 문법 (`docs/manifest.md`에 명세로 기록):**
- UTF-8 텍스트, 줄 단위 `key = value`. 빈 줄과 `#`로 시작하는 줄은 무시한다. key와 value 앞뒤 공백은 잘라낸다.
- 줄 안의 위치와 관계없이 `\r`은 거부한다(오류 `CR not allowed`). 마지막 줄의 줄바꿈은 없어도 된다.
- 줄 최대 255바이트, 파일 최대 4096바이트. 키 중복은 오류다.
- 목록 값은 공백으로 구분하며 최대 16개다.
- 키(`kind`별로 허용 집합이 다르며, 허용되지 않은 키는 오류):
  - 공통: `kind`(`component`|`feature`, 첫 번째 유효 줄이어야 함), `name`
  - component: `version`, `exec`, `provides`, `requires`, `sandbox.ro_paths`, `sandbox.net`(`yes`|`no`), `limits.memory`(1 이상 정수 + 선택 접미사 `K`/`M`/`G`, 생략하면 제한 없음)
  - feature: `title`, `components`, `locked`(`yes`|`no`)
- 필수 키: component는 `name`, `version`, `exec`. feature는 `name`, `title`, `components`(값이 빈 목록이어도 됨).

- [ ] **Step 1: 실패하는 테스트 작성** — `tests/unit/test_manifest.c`
  - `test_component_ok`: 아래 입력을 파싱하면 `kind==PKOS_KIND_COMPONENT`, `name=="clockd"`, `version==1`, `n_provides==1 && provides[0]=="time.now@1"`, `n_requires==1`, `memory_max==8*1024*1024`, `net==0`이어야 한다.
    ```
    kind = component
    name = clockd
    version = 1
    exec = /pkos/bin/clockd
    provides = time.now@1
    requires = log.write@1
    limits.memory = 8M
    ```
  - `test_feature_ok`: `kind = feature\nname = core\ntitle = 시스템 핵심\ncomponents =\nlocked = yes` → `locked==1`, `n_components==0`, `title=="시스템 핵심"`
  - Review Focus 1번 항목에 대한 테스트들. 각각 반환값 -1과 err 접두사를 확인한다.
    - `test_reject_crlf`: 2번째 줄에 `\r` → err가 `"line 2:"`로 시작
    - `test_reject_long_line`: 300바이트 줄 → `"line 1:"`
    - `test_reject_duplicate_key`: `name` 두 번 → `"line 3:"`
    - `test_reject_unknown_key`: `colour = red`
    - `test_reject_feature_key_in_component`: component에 `locked = yes`
    - `test_reject_oversized`: 5000바이트 입력
    - `test_reject_bad_iface`: `provides = Time@0`
    - `test_reject_missing_required`: component에서 `exec` 누락 → err에 `exec` 포함
  - `test_no_trailing_newline_ok`: 마지막 줄에 `\n`이 없어도 성공
- [ ] **Step 2: 실패 확인** — Run: `make test-unit` / Expected: 링크 실패(`pkos_manifest_parse` 정의 없음)
- [ ] **Step 3: `docs/manifest.md` 작성** — 위 문법을 명세 문서로 기록한다(구현과 무관한 언어 중립 명세).
- [ ] **Step 4: `pkos_manifest_parse`, `pkos_manifest_load` 구현** — 입력을 복사하지 않고 길이 기반으로 한 줄씩 스캔한다. `strtok`처럼 입력을 변경하는 함수는 쓰지 않는다. load는 파일을 4097바이트까지 읽어 초과 여부를 판정한다.
- [ ] **Step 5: 통과 확인** — Run: `make test-unit` / Expected: 모든 테스트 PASS, 새니타이저 경고 없음
- [ ] **Step 6: 퍼저 추가와 실행** — `tests/fuzz/fuzz_manifest.c`(`LLVMFuzzerTestOneInput`이 `pkos_manifest_parse` 호출). Run: `make fuzz && build/fuzz/fuzz_manifest -max_total_time=60` / Expected: 크래시 없이 종료
- [ ] **Step 7: Commit** — `git add Makefile .gitignore docs/manifest.md src/lib/manifest.* tests/unit tests/fuzz && git commit -m "Add build skeleton and manifest parser"`

---

### Task 2: 카탈로그와 기능 의존성 그래프

**Files:**
- Create: `src/lib/catalog.{h,c}`, `src/lib/graph.{h,c}`, `tests/unit/test_graph.c`, `tests/fixtures/catalog-basic/...`(아래 데모 카탈로그와 동일 내용), `system/components/{logd,clockd,probe}.comp`, `system/features/{core,logging,time,diagnostics}.feat`, `system/default-features`

**Interfaces:**
- Consumes: Task 1 `struct pkos_manifest`, `pkos_manifest_load`
- Produces:
```c
#define PKOS_CATALOG_MAX 64
struct pkos_catalog {
    int n_comp; struct pkos_manifest comp[PKOS_CATALOG_MAX];  /* name 오름차순 */
    int n_feat; struct pkos_manifest feat[PKOS_CATALOG_MAX];  /* name 오름차순 */
};
typedef unsigned long long pkos_set;   /* 비트 i = 카탈로그 인덱스 i */
int pkos_catalog_load(const char *system_dir, struct pkos_catalog *cat, char *err, size_t errlen);
    /* system_dir/components/*.comp 와 system_dir/features/*.feat 를 읽는다. 검증:
       이름 중복 없음, feature의 components가 존재, 모든 component는 정확히 한 feature에 속함,
       인터페이스 제공자는 카탈로그 전체에서 유일 */
int pkos_catalog_comp_index(const struct pkos_catalog *, const char *name);   /* 없으면 -1 */
int pkos_catalog_feat_index(const struct pkos_catalog *, const char *name);
int pkos_catalog_feature_of(const struct pkos_catalog *, int comp_index);     /* feature 인덱스 */
int pkos_catalog_provider(const struct pkos_catalog *, const char *iface);    /* comp 인덱스 또는 -1 */

int pkos_graph_add(const struct pkos_catalog *, pkos_set enabled, const char *feature,
                   pkos_set *out_new, pkos_set *out_added, char *err, size_t errlen);
    /* out_added = 요청 기능 외에 의존성 때문에 함께 추가되는 기능.
       오류: 알 수 없는 기능, 이미 활성, 어떤 requires의 제공자가 없음 */
int pkos_graph_remove(const struct pkos_catalog *, pkos_set enabled, const char *feature,
                      pkos_set *out_new, pkos_set *out_impacted, char *err, size_t errlen);
    /* out_impacted = 요청 기능 외에 함께 제거되는 기능(전이적).
       오류: 알 수 없음, 비활성, 요청 기능이나 영향받는 기능 중 locked가 있음 */
int pkos_graph_check(const struct pkos_catalog *, pkos_set enabled, char *err, size_t errlen);
pkos_set pkos_graph_components(const struct pkos_catalog *, pkos_set features);
int pkos_graph_start_order(const struct pkos_catalog *, pkos_set comps, int *order, int *level, int max);
    /* 단계식(사용자 결정, 2026-12-14). level(i) = 집합 안 제공자가 없으면 0, 있으면
       1 + 제공자 level의 최댓값(최장 경로). order는 (level, 이름) 순. level은 NULL 가능.
       같은 level은 병렬 시작 가능, 정지는 order의 역순. 등록 순서만 보장하고 준비 완료는
       보장하지 않음. 집합 밖 제공자는 실행 중으로 간주(확인은 pkos_graph_check 책임).
       반환값은 개수, 순환·max 부족·범위 밖 비트면 -1 */
```
- graph 함수의 err 문자열은 CLI가 그대로 출력하므로 한국어로 쓴다.
  - 잠긴 기능: `'<이름>' 기능은 잠겨 있어 제거할 수 없습니다`
  - 잠긴 기능이 영향받는 경우: `잠긴 기능 '<이름>'이(가) 이 기능에 의존합니다`
  - 알 수 없는 기능: `알 수 없는 기능: <이름>`

**데모 카탈로그:**
- features:
  - `core`: title `시스템 핵심`, components 비어 있음, locked `yes`
  - `logging`: title `로그 수집`, components `logd`
  - `time`: title `시계`, components `clockd`
  - `diagnostics`: title `진단 도구`, components `probe`
- components:
  - `logd`: provides `log.write@1`
  - `clockd`: provides `time.now@1`, requires `log.write@1`
  - `probe`: requires `time.now@1`
  - 모든 component는 `version = 1`, `exec = /pkos/bin/<이름>`, `sandbox.ro_paths = /pkos/bin`, `limits.memory = 16M`
- `system/default-features`: 한 줄에 하나씩 `core`, `logging`, `time`, `diagnostics`

- [ ] **Step 1: 실패하는 테스트 작성** — `tests/unit/test_graph.c` (fixture `tests/fixtures/catalog-basic` 로드)
  - `test_load_sorted`: `n_feat==4`, `feat[0].name=="core"`, `n_comp==3`, `pkos_catalog_provider(cat,"time.now@1")==comp_index("clockd")`
  - `test_remove_transitive`: 전체 활성 상태에서 `logging` 제거 → `out_impacted == {time, diagnostics}`, `out_new == {core}`
  - `test_remove_leaf`: `diagnostics` 제거 → `out_impacted == 0`
  - `test_remove_locked`: `core` 제거 → -1, err에 `잠겨 있어` 포함
  - `test_add_closure`: `{core}`에서 `diagnostics` 추가 → `out_added == {logging, time}`
  - `test_check_unsatisfied`: `{core, time}` → `pkos_graph_check` -1
  - `test_start_order`: 전체 부품 → 순서가 `logd, clockd, probe`, level `0, 1, 2`
  - 단계식 고정 테스트: `a, c | b` 반례(탐욕식과 구별), 최장 경로 다이아몬드, 무작위 의존 그래프 500개에 대한 성질 검사
  - `test_catalog_rejects_duplicate_provider`: 임시 디렉터리에 두 부품이 같은 iface를 제공하도록 만들고 load → -1
  - `test_catalog_rejects_orphan_component`: 어떤 feature에도 속하지 않은 부품 → -1
- [ ] **Step 2: 실패 확인** — Run: `make test-unit` / Expected: 링크 실패
- [ ] **Step 3: 카탈로그와 그래프 구현** — 디렉터리는 `opendir`로 읽고 정렬한다. 제거 영향은 고정점 반복으로 계산한다. 남은 집합에서 requires 제공자가 사라진 부품의 기능을 더 이상 변화가 없을 때까지 제거한다. 추가 닫힘도 같은 방식으로, 제공자 부품의 기능을 반복해서 넣는다.
- [ ] **Step 4: 통과 확인** — Run: `make test-unit` / Expected: PASS
- [ ] **Step 5: Commit** — `git commit -m "Add catalog, dependency graph and demo catalog"` (해당 파일만 add)

---

### Task 3: 세대 저장소

**Files:**
- Create: `src/lib/generation.{h,c}`, `tests/unit/test_generation.c`
- Modify: `Makefile`(`LDFLAGS_test_generation := -Wl,--wrap=write,--wrap=fsync,--wrap=renameat,--wrap=readdir,--wrap=read,--wrap=openat,--wrap=readlinkat,--wrap=fstatat`)

**Interfaces:**
- Consumes: `struct pkos_catalog`, `pkos_set`, `pkos_catalog_feat_index`, `pkos_graph_check`
- Produces (반환 규약: 0 성공, 1 "쓸 수 있는 것이 없음"(current 링크 없음, 유효 세대 없음, read/valid에서는 "세대는 있지만 무효"), -1 오류 + err(I/O 오류, 없는 세대, id 0). 오류 시 출력 인자는 건드리지 않고 current도 바뀌지 않는다. 단 하나의 예외는 아래 "fsync 예외"):
- **무효와 오류는 섞지 않는다.** 무효(1)는 저장된 데이터의 성질이라 rollback·latest_valid가 건너뛴다. 오류(-1)는 건너뛰지 않고 그대로 돌려준다. 일시적인 I/O 오류 때문에 더 오래된 세대로 조용히 넘어가거나 "유효 세대 없음"으로 판정하지 않기 위해서다.
```c
#define PKOS_GEN_FILE_MAX 8192
int pkos_gen_current(const char *state_dir, unsigned *out_id, char *err, size_t errlen);
    /* current 항목이 없으면 1. 손상(링크가 아님, 대상이 정확히 "generations/<정규 id>"가 아님, 대상이 존재하는 디렉터리가 아님)이면 2.
       readlink·stat I/O 오류면 -1. current를 고쳐 써도 되는 것은 2뿐이다 */
int pkos_gen_read(const char *state_dir, unsigned id, const struct pkos_catalog *, pkos_set *out,
                  char *err, size_t errlen);
    /* 1(무효): 형식 오류, 카탈로그에 없는 기능, 8192바이트 초과, 정규 파일 아님, features 없음, 세대 항목이 디렉터리 아님.
       -1: id 0, 없는 세대, I/O 오류. 의존성 검사는 안 함 */
int pkos_gen_valid(const char *state_dir, unsigned id, const struct pkos_catalog *, char *err, size_t errlen);
    /* read 성공 + pkos_graph_check(저장 집합 | 필수 집합) 통과면 0, 무효면 1, 오류면 -1 */
int pkos_gen_commit(const char *state_dir, const struct pkos_catalog *, pkos_set features, unsigned *out_id,
                    char *err, size_t errlen);  /* features | 필수 집합을 기록. 그 결과가 pkos_graph_check를 통과해야 한다 */
int pkos_gen_switch(const char *state_dir, unsigned id, const struct pkos_catalog *, char *err, size_t errlen);
    /* 유효 세대로만 전환. 무효·id 0·없는 세대는 -1 (current는 부팅이 거부할 세대를 가리키지 않는다) */
int pkos_gen_rollback(const char *state_dir, const struct pkos_catalog *, unsigned *out_id, char *err, size_t errlen);
    /* current보다 작은 id 중 가장 큰 "유효" 세대로 전환(무효는 건너뜀). 없으면 1과 "되돌릴 이전 세대가 없습니다".
       current가 없거나 깨졌거나, 후보를 판정하다 오류가 나면 -1(더 오래된 세대를 시도하지 않음) */
int pkos_gen_list(const char *state_dir, unsigned *ids, int max, char *err, size_t errlen);
    /* 오름차순 개수. max보다 많으면 -1(잘린 목록을 돌려주지 않는다) */
int pkos_gen_latest_valid(const char *state_dir, const struct pkos_catalog *, unsigned *out_id, char *err, size_t errlen);
    /* 무효는 건너뜀. 유효 세대가 없으면 1, 유효 세대를 찾기 전에 오류가 나면 -1 */
```
- 디스크 형식:
  - 세대 파일: `state_dir/generations/<id>/features`. 기능 이름을 한 줄에 하나씩, 바이트 오름차순, 각 줄은 `\n`으로 끝난다(빈 집합은 빈 파일). 중복·역순·빈 줄·CR·마지막 줄바꿈 누락·8192바이트 초과·정규 파일이 아닌 것은 형식 오류다.
  - `<id>`: 1..4294967295 십진수, 앞자리 0 금지. 그 밖의 이름(`7.tmp`, `007`, `abc`)은 무시한다.
  - 활성 세대: `state_dir/current`. 정확히 `generations/<id>`를 가리키는 상대 경로 심볼릭 링크다.
  - 저장소 안의 심볼릭 링크는 `current`뿐이다. 세대 항목이나 features가 링크면 무효(1), `generations/` 자체가 링크면 손상된 저장소라 모든 함수가 -1이다(O_NOFOLLOW로 연다).
- 파일 시스템 접근은 state_dir fd 기준 `*at` 호출만 쓴다(경로 이어붙이기 없음). commit/switch/rollback은 state_dir에 배타 flock을 잡아 쓰기를 직렬화한다.
- 커밋 순서: flock → `generations/` 없으면 생성 + state_dir fsync → id = 최댓값 + 1(최댓값이 4294967295면 overflow 오류) → 남은 `<id>.tmp` 정리 → `<id>.tmp/features`를 O_EXCL로 만들어 부분 쓰기·EINTR을 처리하며 전부 쓰기 → 파일 fsync, close 확인, tmp 디렉터리 fsync → `rename(<id>.tmp, <id>)` → `generations/` fsync → `current.tmp` 심볼릭 링크 → `rename(current.tmp, current)` → state_dir fsync. 링크 교체 전에 실패하면 만든 세대 디렉터리를 지운다.
- **필수 집합:** `pkos_graph_required(cat, &out, err, errlen)`(Task 2 graph에 추가) = 잠긴 기능 + 그 의존성 닫힘. 실행 집합은 항상 `저장 집합 | 필수 집합`이다. 카탈로그는 필수 집합을 만족할 수 없으면 로드를 거부한다.
- **남은 `<id>.tmp`:** features 외 파일이 있으면 지우지 않고 `leftover generations/<id>.tmp holds unexpected files; remove it` 오류를 낸다.
- **fsync 예외:** `current` 교체 뒤 state_dir fsync가 실패하면 링크는 이미 바뀌어 되돌릴 수 없다. 이때는 -1("fsync: ...")을 돌려주되 새 세대를 지우지 않는다. 호출자는 오류 후 `pkos_gen_current`를 다시 읽는다.

- [x] **Step 1: 실패하는 테스트 작성** — `tests/unit/test_generation.c` (임시 디렉터리 + catalog-basic, 56개)
  - 필수 집합: 빈 요청도 `core` 기록, 잠긴 기능이 빠진 세대도 유효, 잠긴 기능의 의존성이 유효성 판정에 포함, 낯선 파일이 든 `.tmp`는 경로를 알려주고 지운 뒤에는 커밋 성공
  - current 손상(2)과 I/O 오류(-1) 구분, 심볼릭 링크 세대 항목·features는 무효, 링크된 `generations/`는 오류
  - 무효/오류 구분: 형식 오류·FIFO·초과 크기·features 없음·디렉터리 아님 → 1, 없는 세대·id 0·read/openat 오류 → -1, 무효 세대로 switch 거부, rollback/latest_valid가 I/O 오류에서 멈춤(건너뛰지 않음)
  - 기본: commit/read와 파일 바이트 정확성, 빈 집합, current 없음 → 1, 상대 링크, 범위 밖 비트·의존성 불충족 commit 거부, 임시 파일 잔존 없음
  - rollback: 가장 가까운 이전 유효 세대, 무효·불충족 세대 건너뛰기, 없으면 1 + 정확한 메시지 + current 유지, current 없음/깨짐 → -1
  - list: 비정규 이름 무시, 숫자 정렬, max 초과 -1, 300개 세대(고정 버퍼 의존 없음), id overflow, 남은 `.tmp` 교체
  - 엄격한 읽기: 알 수 없음·역순·중복·빈 줄·마지막 줄바꿈·CR·공백·대문자·8192/8193 경계·FIFO(alarm)·없는 세대
  - current 엄격성: 정규 파일, 숫자 아님, 앞자리 0, `../`, 절대 경로, 같은 길이 다른 디렉터리, 끊긴 링크, 긴 대상
  - 장애 주입: 1바이트 부분 쓰기 성공, write EIO, fsync 단계별 1..3, 마지막 fsync 예외(commit/switch/rollback), 디렉터리·링크 rename 실패, readdir EIO
  - 경로·동시성: 700바이트 state 경로, PATH_MAX 초과, 8 프로세스 × 10 동시 commit → 1..80 모두 유효
- [x] **Step 2: 실패 확인** — `make test-unit` / Expected: 링크 실패
- [x] **Step 3: 구현** — 위 커밋 순서를 그대로 따른다.
- [x] **Step 4: 통과 확인** — `make test-unit` / Expected: PASS. 변이 검사로 테스트가 실제 결함을 잡는지 확인.
- [ ] **Step 5: Commit** — `git commit -m "Add generation store with atomic switch and rollback"`

---

### Task 4: 통신 규약 명세와 메시지 코덱

**Files:**
- Create: `docs/protocol.md`(규범 명세), `src/lib/proto.{h,c}`, `src/lib/text.{h,c}`(이름·인터페이스·텍스트 규칙 공용 구현. manifest와 generation도 이것을 쓴다), `tests/unit/test_proto.c`, `tests/fuzz/fuzz_proto.c`, `tests/fuzz/seeds/{proto,manifest}/`
- Modify: `Makefile`(`fuzz-run` 타깃, 퍼저도 UB에서 멈춤)

**Interfaces:**
- Produces (`src/lib/proto.h`. 형식의 정본은 `docs/protocol.md`):
```c
#define PKOS_PROTO_VERSION 1
#define PKOS_MSG_MAX 4096            /* 헤더 포함 */
#define PKOS_MSG_HDR 8
#define PKOS_TLV_MAX 16
enum pkos_msg_type { REGISTER=1, UNREGISTER=2, CONNECT=3, CONNECT_OK=4, DENIED=5, INCOMING=6,
                     RECONCILE=7, RESULT=8, STATUS=9, STATUS_ITEM=10, STATUS_END=11,
                     APP_BASE=100 };   /* 0, 12..99 예약 */
enum pkos_tag { NAME=1, IFACE=2, REASON=3, PEER=4, TEXT=5, STATE=6, COUNT=7 };
enum pkos_state { RUNNING=1, STOPPED=2, FAILED=3 };   /* STATE 값. supervisor도 이 enum을 쓴다 */
enum pkos_deny { NOT_DECLARED=1, NO_PROVIDER=2, MALFORMED=3 };
void pkos_msg_init(struct pkos_msg *, uint16_t type);
int  pkos_msg_put_str/put_u32(...);   /* tag 0, 중복 tag, 17번째, 공간 부족이면 -1(메시지 불변) */
int  pkos_msg_put_text_fit(...);      /* 남은 공간에 맞게 UTF-8 문자 경계에서 자름. 0 전부, 1 잘림, -1 불변 */
int  pkos_msg_get_str(...);           /* 없음, NUL 포함, dst 부족이면 -1(dst 불변) */
int  pkos_msg_get_text(...);          /* get_str + TEXT 규칙(UTF-8, LF/TAB 외 제어 문자 금지) */
int  pkos_msg_get_u32(...);           /* 없음, 길이 ≠ 4면 -1 */
ssize_t pkos_msg_encode(...);         /* decode가 거부할 메시지면 -1 */
int  pkos_msg_decode(...);            /* 0 / -1, 오류 시 출력 불변 */
int  pkos_msg_send(int sock, const struct pkos_msg *, int fd);
    /* 0 / -1(errno). 잘못된 메시지나 fd 규칙 위반은 EINVAL. MSG_NOSIGNAL */
int  pkos_msg_recv(int sock, struct pkos_msg *, int *fd_out);
    /* 0 정상, 1 EOF, 2 잘못된 메시지(받은 fd 모두 닫음, 연결은 계속 사용 가능), -1 소켓 오류 */
```
- **계획 대비 변경(사용자 보고 완료):**
  - recv 반환값을 4가지로 나눴다. broker는 2면 `DENIED{MALFORMED}`로 응답하고 계속, -1이나 1이면 부품을 정리한다.
  - 시스템 메시지(1~9)의 스키마(필수·허용 tag, 값 형식, fd 개수)를 codec이 encode·decode·send·recv 모두에서 검사한다. 응용 메시지(100~)는 구조만 검사한다.
  - 중복 tag, tag 0, type 0, 예약 type 10~99는 잘못된 메시지다.
  - `pkos_msg_get_text` 추가: 다른 부품이 보낸 텍스트를 터미널에 찍기 전에 검사한다.

- [x] **Step 1: 실패하는 테스트 작성** — `tests/unit/test_proto.c`(28개: STATUS_ITEM/END 스키마, 시스템 메시지 크기 상한, `put_text_fit`, 64부품 STATUS 스트림 포함)
  - 정해진 바이트열(골든) 왕복, 모든 시스템 스키마의 정상형 왕복
  - 프레이밍 거부: 헤더 0~7바이트(정확한 크기 힙 버퍼로 과다 읽기 검출), 버전 0/2, type 0/10/99, body_len 불일치(크게, 작게, TLV 경계에서 짧게), TLV 헤더 잘림, TLV 넘침, tag 0, 중복 tag, 17개 TLV, 4096/4097 경계, 16개 TLV
  - 스키마 거부: 필수 tag 누락, 허용되지 않은 tag, 잘못된 IFACE/NAME/PEER, REASON 3·5바이트와 범위 밖 값, TEXT의 ESC·CR·잘못된 UTF-8·C1·NUL
  - put/get 계약, encode 거부
  - send/recv: fd 전달과 close-on-exec, 추가 fd 닫힘(EPIPE로 확인), fd 규칙 위반, 쓰레기 뒤 정상 메시지, 앞 4096바이트가 유효한 초과 패킷, 제어 데이터 잘림(40개 fd), SCM_CREDENTIALS 거부, EOF와 EBADF, 닫힌 상대에게 보내도 SIGPIPE 없음
- [x] **Step 2: 실패 확인** — 링크 실패
- [x] **Step 3: `docs/protocol.md` 작성, 코덱과 송수신 구현**
- [x] **Step 4: 통과 확인** — `make test-unit`
- [x] **Step 5: 퍼저** — `tests/fuzz/fuzz_proto.c`. 오라클: 독립 구현한 명세 검사기(UTF-8은 RFC 3629 바이트 범위표로)와 수락/거부 일치, 수락한 입력은 encode와 put 재조립 모두 원래 바이트열, 모든 tag의 접근자 결과가 원시 바이트와 일치. Run: `make fuzz-run FUZZ_TIME=60`
- [ ] **Step 6: Commit** — `git commit -m "Add protocol spec and message codec with fd passing"`

---

### Task 5: 연결 정책과 broker

**Files:**
- Create: `src/lib/policy.{h,c}`, `src/broker/broker.{h,c}`, `src/broker/main.c`, `tests/unit/test_broker.c`

**Interfaces:**
- Consumes: catalog(Task 2), proto(Task 4)
- Produces:
```c
/* policy.h */
int pkos_policy_check(const struct pkos_catalog *, const char *requester, const char *iface,
                      pkos_set running_comps, int *provider_out);
    /* 0 = 허용(*provider_out = comp 인덱스), 그 외 enum pkos_deny 값.
       iface가 requester의 requires에 없으면 NOT_DECLARED, 제공자가 running이 아니면 NO_PROVIDER */
/* broker.h */
struct pkos_broker;   /* 내부: catalog 포인터, 부품별 소켓 fd 배열[PKOS_CATALOG_MAX], running 집합 */
struct pkos_broker *pkos_broker_new(const struct pkos_catalog *, int init_sock);
int  pkos_broker_run(struct pkos_broker *);      /* init_sock이 EOF가 될 때까지 poll 루프, 0 반환 */
void pkos_broker_free(struct pkos_broker *);
```
- **메시지 흐름:**
  - init → broker: `REGISTER{NAME}` + 부품 소켓 fd, `UNREGISTER{NAME}`
  - 부품 → broker: `CONNECT{IFACE}`
  - broker의 응답:
    - 허용: `socketpair(SOCK_SEQPACKET)`을 만들어 제공자에게 `INCOMING{IFACE, PEER=요청자}` + 한쪽 끝을, 요청자에게 `CONNECT_OK{IFACE}` + 다른 쪽 끝을 보낸 뒤 자기 사본은 닫는다.
    - 거부: `DENIED{IFACE, REASON}`
  - `pkos_msg_recv`가 2(잘못된 메시지)면 `DENIED{REASON=MALFORMED}`로 응답하고 그 부품 소켓을 계속 서비스한다. 1(EOF)이나 -1(소켓 오류)이면 그 부품을 running에서 뺀다.
  - 부품 소켓은 non-blocking으로 다룬다. 송신이 `EAGAIN`이면 그 부품을 정리한다(응답을 읽지 않는 부품이 broker를 멈추지 못하게).
  - 부품 소켓에서 EOF가 나면 해당 부품을 running에서 뺀다.
- `pkos-broker` 실행 파일: `pkos-broker --catalog <system_dir>`. init 소켓은 fd 3이다. 로그는 `pkos-broker: allow clockd -> log.write@1 (logd)` 또는 `pkos-broker: deny probe -> log.write@1 (1)` 형식으로 stderr에 찍는다.

- [ ] **Step 1: 실패하는 테스트 작성** — `tests/unit/test_broker.c`. broker를 `fork`한 자식에서 실행하고, 부모가 init 역할을 하며 socketpair를 REGISTER로 넘긴다.
  - `test_policy_not_declared`: probe → `log.write@1` → `PKOS_DENY_NOT_DECLARED`
  - `test_policy_allowed`: running = `{clockd, probe}`, probe → `time.now@1` → 0, `*provider_out == comp_index("clockd")`
  - `test_policy_no_provider`: running = `{probe}`, probe → `time.now@1` → `PKOS_DENY_NO_PROVIDER`
  - `test_broker_connect_ok`: logd, clockd 등록 → clockd 소켓으로 CONNECT `log.write@1` → clockd는 CONNECT_OK와 fd를, logd는 INCOMING(PEER `"clockd"`)과 fd를 받음. 두 fd로 주고받은 바이트가 일치
  - `test_broker_denies_undeclared`: probe가 `log.write@1` 요청 → DENIED REASON 1
  - `test_broker_survives_garbage`: clockd 소켓으로 7바이트 쓰레기, 이어서 fd 2개를 첨부한 메시지 전송 → 각각 DENIED MALFORMED. 그 뒤 정상 CONNECT도 성공
  - `test_broker_unregister`: logd UNREGISTER 후 clockd CONNECT → DENIED REASON 2
- [ ] **Step 2: 실패 확인** — `make test-unit` / Expected: 링크 실패
- [ ] **Step 3: policy와 broker 구현, `pkos-broker` main 추가** — Makefile `all`에 `build/bin/pkos-broker`를 추가한다.
- [ ] **Step 4: 통과 확인** — `make test-unit` / Expected: PASS
- [ ] **Step 5: Commit** — `git commit -m "Add connection policy and broker"`

---

### Task 6: 클라이언트 라이브러리와 데모 부품

**Files:**
- Create: `src/lib/client.{h,c}`, `components/logd.c`, `components/clockd.c`, `components/probe.c`, `tests/unit/test_client.c`

**Interfaces:**
- Consumes: proto(Task 4), broker(Task 5. 테스트에서 fork해서 사용)
- Produces:
```c
#define PKOS_BROKER_FD 3
int pkos_connect(const char *iface, int *deny_reason);
    /* 채널 fd 반환. 거부되면 -1과 *deny_reason. 응답을 기다리는 동안 도착한 INCOMING은
       내부 큐(최대 8)에 저장 */
int pkos_next_incoming(char *iface, size_t ilen, char *peer, size_t plen);
    /* 큐 → 소켓 순으로 다음 INCOMING을 기다려 채널 fd 반환. broker EOF면 -1 */
int pkos_broker_fd(void);   /* poll에 쓰기 위한 fd */
```
- **응용 메시지(`docs/protocol.md`에 추가):**
  - `log.write@1`: 클라이언트 → logd `LOG_WRITE=100{TEXT}`. 응답 없음.
  - `time.now@1`: 클라이언트 → clockd `TIME_GET=110`, clockd → `TIME_VALUE=111{TEXT=<CLOCK_REALTIME 초, 10진수>}`
- **부품의 동작(출력은 stdout, 줄 단위, 각 줄마다 fflush):**
  - `logd`: poll로 broker fd와 채널들을 감시한다. LOG_WRITE를 받으면 `pkos_msg_get_text`로 꺼내(TEXT 규칙 위반이면 버린다) `logd: [<peer>] <text>`를 출력한다. TEXT에 LF가 있으면 줄마다 같은 접두사를 붙인다.
  - `clockd`: 시작하면 `log.write@1`에 연결해 `clockd started`를 보낸다. 연결이 거부되면 `clockd: log.write@1 unavailable`을 출력하고 종료 코드 1로 끝난다. 이후 TIME_GET 요청에 응답한다.
  - `probe`: 시작 시 한 번 다음을 출력한 뒤 `pause()` 상태로 대기한다.
    - `probe: time.now@1 OK <값>` 또는 `probe: time.now@1 DENIED <n>`
    - `probe: log.write@1 OK` 또는 `probe: log.write@1 DENIED <n>`
    - `probe: uid=<getuid()>`
    - `probe: state-read DENIED` 또는 `ALLOWED`: `open("/pkos/state", O_RDONLY|O_DIRECTORY)`의 성공 여부. 경로에는 `PKOS_ROOT` 환경 변수가 있으면 그 값을 접두사로 붙인다.
    - `probe: netifs=<n>`: `/proc/net/dev`에서 인터페이스 줄 수. 읽기에 실패하면 `-1`
    - 시작 직후 time.now@1 연결이 거부되면 `probe: time.now@1 DENIED <n>`만 출력하고 종료 코드 1로 끝난다.

- [ ] **Step 1: 실패하는 테스트 작성** — `tests/unit/test_client.c`. fork한 broker와 fork한 "부품" 자식을 두고, 자식은 `dup2`로 fd 3을 맞춘다.
  - `test_connect_ok_and_incoming`: logd 역할 자식이 `pkos_next_incoming` → iface `"log.write@1"`, peer `"clockd"`. clockd 역할 자식의 `pkos_connect` 반환값 ≥ 0
  - `test_connect_denied_reason`: probe 역할 자식 `pkos_connect("log.write@1")` → -1, reason 1
  - `test_incoming_queued_during_connect`: clockd가 time.now 요청을 받는 중에 log.write 연결도 진행하는 상황에서 INCOMING이 유실되지 않음
- [ ] **Step 2: 실패 확인** — `make test-unit` / Expected: 링크 실패
- [ ] **Step 3: client 구현과 데모 부품 3개 작성** — Makefile `all`에 `build/bin/{logd,clockd,probe}`를 추가한다. 부품은 Task 10에서 정적 링크되므로 glibc NSS 함수(`getpwnam` 등)를 쓰지 않는다.
- [ ] **Step 4: 통과 확인** — `make test-unit && make all` / Expected: PASS, 바이너리 생성
- [ ] **Step 5: Commit** — `git commit -m "Add client library and demo components"`

---

### Task 7: init 감독자(호스트 모드)와 호스트 통합 테스트

**Files:**
- Create: `src/init/supervisor.{h,c}`, `src/init/main.c`, `src/init/sandbox.h`(Task 9에서 채울 인터페이스와 no-op 구현), `src/init/sandbox.c`, `tests/integration/test_host.py`, `tests/fixtures/catalog-crash/...`
- Modify: `Makefile` (`test-host` 타깃: `make all` 후 `python3 -m unittest discover -s tests/integration -p 'test_host.py' -v`)

**Interfaces:**
- Consumes: catalog, graph, generation, proto(Task 2~4), `pkos-broker` 실행 파일(Task 5)
- Produces:
```c
/* sandbox.h — Task 9가 구현을 채운다 */
struct pkos_sandbox_opts { int enabled; const char *root; uid_t uid; };
pid_t pkos_sandbox_spawn(const struct pkos_manifest *, const struct pkos_sandbox_opts *, int broker_fd);
    /* fork → (enabled면 격리 적용) → fd 3 = broker_fd → execve(root + exec).
       Task 7 구현은 격리 없이 fork + dup2 + execve만 한다 */
/* supervisor.h */
struct pkos_supervisor;
struct pkos_supervisor *pkos_sup_new(const struct pkos_catalog *, const char *root, int sandbox, int broker_ctl);
int  pkos_sup_reconcile(struct pkos_supervisor *, pkos_set target_features);
    /* 대상에 없는 부품은 start_order(정지 대상 집합)의 역순으로 정지(SIGTERM, 2초 후 SIGKILL)
       후 UNREGISTER. 새 부품은 start_order의 level 단위로: 같은 level 안에서는 순서대로
       socketpair 생성 → REGISTER(broker 쪽 끝) → spawn(부품 쪽 끝). 1단계 구현은 level 안에서도
       순차로 띄워도 되지만, level 경계를 넘어 섞으면 안 된다 */
void pkos_sup_on_child_exit(struct pkos_supervisor *, pid_t, int status);
    /* 대상 집합에 있는 부품이면 재시작. 10초 창 안에서 3회를 넘기면 FAILED로 표시하고
       "pkos-init: <name> failed" 로그 */
int  pkos_sup_count(const struct pkos_supervisor *);   /* 카탈로그 부품 수 */
int  pkos_sup_entry(const struct pkos_supervisor *, int i, const char **name, enum pkos_state *st);
    /* i번째 부품(카탈로그 순서). 범위 밖이면 -1. 고정 크기 텍스트 버퍼를 쓰지 않는다:
       목록은 STATUS_ITEM으로 항목마다 보낸다(protocol.md §4.1) */
```
- **`pkos-init` 실행:** `pkos-init [--root DIR] [--sandbox on|off]`. 기본값은 `--root /`, `--sandbox on`.
  - PID 1이면 `/proc`, `/sys`, `/sys/fs/cgroup`(cgroup2), `/dev`(devtmpfs), `/run`(tmpfs)을 마운트한다.
  - 부팅 순서:
    1. 카탈로그를 로드한다.
    2. 현재 세대를 결정한다.
       - `pkos_gen_current`가 1(없음)이고 세대도 하나도 없으면 `default-features`로 세대 1을 커밋한다.
       - current가 손상(2)이거나 `pkos_gen_valid`가 1(무효)이면 `pkos_gen_latest_valid`로 고른 세대로 `pkos_gen_switch`하고 `pkos-init: generation <n> invalid, using <m>`을 로그로 남긴다(current가 깨져 n을 알 수 없으면 `pkos-init: current generation unreadable, using <m>`).
       - `latest_valid`가 1(유효 세대 없음)일 때만 `default-features`로 새 세대를 커밋한다.
       - `pkos_gen_current`, `pkos_gen_valid`, `latest_valid` 중 하나라도 -1(I/O 오류)이면 세대를 바꾸거나 새로 쓰지 않는다. `pkos-init: generation store error: <err>`를 남기고 `default-features`로 메모리에서만 부팅한다(디스크의 사용자 구성을 덮어쓰지 않기 위해).
       - 부품을 띄울 집합은 `읽은 세대 집합 | pkos_graph_required`다.
    3. `pkos-broker`를 fd 3에 socketpair를 연결해 시작한다. broker는 샌드박스에 넣지 않는다.
    4. 재조정을 실행한다.
    5. `ROOT/run/pkos/init.sock`(SOCK_SEQPACKET)을 연다.
    6. `pkos-init: ready generation <n>`을 출력한다.
    7. PID 1이면 `/bin/sh`를 `/dev/console`에서 실행하고, 종료되면 다시 띄운다.
  - **이벤트 루프:** signalfd(SIGCHLD, SIGTERM)와 제어 소켓을 poll한다.
  - **제어 메시지:**
    - `RECONCILE` → 현재 세대를 다시 읽고 재조정한 뒤 `RESULT{TEXT="ok generation <n>"}`로 응답한다. 실패하면 `TEXT="error: ..."`를 `pkos_msg_put_text_fit`으로 넣는다(길면 문자 경계에서 잘림).
    - `STATUS` → `pkos_sup_entry`로 부품마다 `STATUS_ITEM{NAME, STATE}`, 마지막에 `STATUS_END{COUNT}`(protocol.md §6.2).
    - 제어 클라이언트 소켓은 non-blocking. 응답 송신이 실패하면(`EAGAIN`, `EPIPE` 등) 그 클라이언트만 닫고 계속한다. 응답을 다 보내기 전에는 같은 연결의 다음 요청을 읽지 않는다.
  - 호스트 모드(PID 1이 아닐 때)는 SIGTERM을 받으면 모든 부품과 broker를 정리하고 종료 코드 0으로 끝난다.
  - 부품이 시작될 때마다 `pkos-init: started <name> in <ms> ms`를 로그로 남긴다. 측정 구간은 spawn 호출부터 fork 반환까지다.
- **호스트 테스트 준비:** 임시 루트에 `pkos/system`(데모 카탈로그 복사), `pkos/bin`(build/bin의 부품 복사), `pkos/state`, `run/pkos`를 만든다.

- [ ] **Step 1: 실패하는 테스트 작성** — `tests/integration/test_host.py` (unittest, subprocess, select. 출력 대기 헬퍼의 기본 타임아웃은 10초)
  - `test_boot_default`: init 시작 → `pkos-init: ready generation 1`, `logd: [clockd] clockd started`, `probe: time.now@1 OK`, `probe: log.write@1 DENIED 1` 출력 확인
  - `test_status`: 제어 소켓에 STATUS를 보냄 → `STATUS_ITEM`이 카탈로그 순서로 `clockd`/`logd`/`probe` 모두 running, 이어서 `STATUS_END{COUNT=3}`. 소켓 클라이언트는 Python `socket.AF_UNIX, SOCK_SEQPACKET`으로 와이어 형식을 직접 작성·해석한다(codec을 쓰지 않는 독립 구현).
  - `test_status_client_gone`: STATUS를 보내자마자 연결을 닫는 클라이언트 10개 → init이 살아 있고, 다음 STATUS에 정상 응답
  - `test_reconcile_new_generation`: 세대 2를 `{core, logging}`으로 직접 커밋하는 헬퍼(정규 형식 `core\nlogging\n` 파일 쓰기 + 심볼릭 링크)를 쓴 뒤 RECONCILE → STATUS에서 `clockd stopped`, `probe stopped`
  - `test_invalid_generation_fallback` (Review Focus 3번): 세대 2 파일에 `bogus`를 쓰고 current를 2로 바꾼 뒤 init 시작 → `generation 2 invalid, using 1`. 세대 디렉터리는 헬퍼가 직접 만든다(`pkos_gen_switch`는 무효 세대로 전환하지 않으므로)
  - `test_crash_loop_marked_failed` (Review Focus 4번): `tests/fixtures/catalog-crash`(부품 `ghost`의 exec가 존재하지 않음, 기능 `ghost`가 기본 활성) → 12초 안에 `pkos-init: ghost failed`. 이후 STATUS 응답에 `ghost failed`가 있고 init 프로세스는 살아 있음
  - `test_clean_shutdown`: SIGTERM → 5초 안에 종료 코드 0, 부품 프로세스가 남지 않음(`/proc`에서 pid 확인)
- [ ] **Step 2: 실패 확인** — `make test-host` / Expected: FAIL(`pkos-init` 없음)
- [ ] **Step 3: supervisor, main, no-op sandbox 구현** — 부품의 stdout과 stderr은 init에서 상속한다.
- [ ] **Step 4: 통과 확인** — `make test-host && make test-unit` / Expected: PASS
- [ ] **Step 5: Commit** — `git commit -m "Add init supervisor and host integration tests"`

---

### Task 8: `pkos` CLI

**Files:**
- Create: `src/cli/pkos.c`
- Modify: `tests/integration/test_host.py`, `Makefile`(`all`에 `build/bin/pkos` 추가)

**Interfaces:**
- Consumes: catalog, graph, generation, proto(Task 2~4), init 제어 소켓(Task 7)
- **명령과 정확한 출력:**
  - `pkos [--root DIR] feature list` — 기능마다 한 줄
    - 형식: `[x] <name> <title>` 또는 `[ ] <name> <title>`
    - 잠긴 기능이면 줄 끝에 ` (잠김)`을 붙인다. name은 12칸 왼쪽 정렬이다.
    - `[x]` 여부는 실행 집합(`저장 집합 | pkos_graph_required`) 기준이다. add/remove도 실행 집합을 `enabled`로 넘긴다.
  - `pkos feature remove <name> [-y]`
    - 영향받는 기능이 있으면 `영향: 다음 기능도 함께 제거됩니다: a, b`(이름순, 쉼표와 공백 구분)를 출력하고 확인을 받는다.
    - 영향이 없으면 바로 적용한다.
  - `pkos feature add <name> [-y]`
    - 함께 추가되는 기능이 있으면 `다음 기능도 함께 추가됩니다: a, b`를 출력하고 확인을 받는다.
  - 확인 프롬프트: `계속할까요? [y/N] `. `-y`가 없고 stdin이 tty가 아니면 `취소됨`을 출력하고 종료 코드 1로 끝난다. tty에서 y가 아닌 답을 받아도 `취소됨`과 종료 코드 1이다.
  - 적용 성공: 세대를 커밋하고 `적용됨: 세대 <n>`을 출력한 뒤 init에 RECONCILE을 보낸다.
  - `pkos rollback` → `롤백됨: 세대 <n>` 출력 후 RECONCILE. 이전 세대가 없으면 `오류: 되돌릴 이전 세대가 없습니다`, 종료 코드 1.
  - `pkos status` → `세대: <n>`, 이어서 `기능: a, b, ...`, 이어서 `STATUS_ITEM`마다 `<name> running|stopped|failed` 한 줄.
    - 응답 검증(protocol.md §6.2): COUNT 불일치, 이름 순서 위반·중복, `STATUS_END` 전 연결 종료, 다른 type이면 부품 줄을 하나도 출력하지 않고 `오류: init 상태 응답이 올바르지 않습니다`, 종료 코드 1.
  - init 소켓에 연결할 수 없으면 `경고: init에 연결할 수 없어 다음 부팅 때 적용됩니다`를 출력한다(종료 코드 0).
  - graph 오류는 `오류: <graph err>`를 출력하고 종료 코드 1로 끝낸다.
  - generation API가 -1을 돌려주면 `오류: <err>`를 출력하고 종료 코드 1로 끝낸다. commit/rollback 오류 뒤에는 `pkos_gen_current`를 다시 읽어, 세대가 바뀌었으면(fsync 예외) `경고: 세대 <n>이(가) 적용되었지만 디스크 기록이 확인되지 않았습니다`도 출력한다.
  - 잘못된 사용법이면 사용법을 출력하고 종료 코드 2로 끝낸다.

- [ ] **Step 1: 실패하는 테스트 추가** — `test_host.py` (init을 띄운 상태에서 CLI를 subprocess로 실행)
  - `test_cli_list`: `[x] core` 줄이 ` (잠김)`으로 끝남, `[x] diagnostics` 존재
  - `test_cli_remove_with_impact`: `feature remove logging -y` → 출력에 `영향: 다음 기능도 함께 제거됩니다: diagnostics, time`과 `적용됨: 세대 2`. 이어서 `status`에 `clockd stopped`
  - `test_cli_remove_locked`: `feature remove core -y` → 종료 코드 1, `오류: 'core' 기능은 잠겨 있어 제거할 수 없습니다`
  - `test_cli_noninteractive_cancel` (Review Focus 5번): stdin=DEVNULL로 `feature remove logging`(`-y` 없음) → 종료 코드 1, `취소됨`, 세대 1 유지, 2초 안에 종료
  - `test_cli_add_closure`: logging 제거 후 `feature add diagnostics -y` → `다음 기능도 함께 추가됩니다: logging, time`, init 출력에 `probe: time.now@1 OK`가 다시 나타남
  - `test_cli_status_rejects_bad_response`: init 대신 Python 가짜 서버를 `run/pkos/init.sock`에 띄워 (a) COUNT 불일치, (b) 이름 역순, (c) `STATUS_END` 전 종료를 각각 응답 → 매번 종료 코드 1, `오류: init 상태 응답이 올바르지 않습니다`, 부품 줄 출력 없음
  - `test_cli_rollback`: 제거 후 `rollback` → `롤백됨: 세대 1`, status에서 `clockd running`
- [ ] **Step 2: 실패 확인** — `make test-host` / Expected: FAIL(`pkos` 없음)
- [ ] **Step 3: CLI 구현**
- [ ] **Step 4: 통과 확인** — `make test-host` / Expected: PASS
- [ ] **Step 5: Commit** — `git commit -m "Add pkos CLI with impact preview and rollback"`

---

### Task 9: 샌드박스

**Files:**
- Modify: `src/init/sandbox.c`, `src/init/supervisor.c`(UID 할당)

**Interfaces:**
- Consumes/Produces: Task 7의 `pkos_sandbox_spawn`(시그니처 그대로)
- **`enabled`일 때 자식 프로세스에서의 적용 순서:**
  1. 부모: `clone(CLONE_NEWNS|CLONE_NEWPID|CLONE_NEWIPC|CLONE_NEWUTS|(net==0 ? CLONE_NEWNET : 0))`
  2. 마운트 전파를 `MS_PRIVATE|MS_REC`로 바꾸고 새 `/proc`을 마운트한다.
  3. cgroup: `/sys/fs/cgroup/pkos/<name>`을 만들고 `memory.max`를 쓴 뒤(`memory_max` 0이면 `max`) `cgroup.procs`에 자기 pid를 쓴다. 부모 쪽 준비로 `/sys/fs/cgroup/cgroup.subtree_control`과 `/sys/fs/cgroup/pkos/cgroup.subtree_control`에 `+memory`를 쓴다.
  4. `setgroups(0, NULL)` → `setgid(uid)` → `setuid(uid)`. UID는 `10000 + comp 인덱스`다.
  5. `prctl(PR_SET_NO_NEW_PRIVS, 1)`
  6. Landlock: `LANDLOCK_ACCESS_FS_*` 중 커널 ABI가 지원하는 전체를 handled로 둔다. `ro_paths`와 `/proc`에는 READ_FILE, READ_DIR, EXECUTE만 허용하고 나머지는 모두 거부한다. 지원하지 않는 커널이면 부품을 시작하지 않는다(fail closed). 이때 로그는 `pkos-init: landlock unavailable, refusing <name>`이다.
  7. seccomp: 기본 동작은 `SECCOMP_RET_KILL_PROCESS`이고 허용 목록 방식이다. 아키텍처가 x86_64가 아니면 kill한다. 허용 목록은 정적 glibc 부품 3개가 실제로 쓰는 시스템 콜로 시작한다(QEMU에서 kill로 확인한 뒤 최소한으로 추가). 목록은 `sandbox.c` 상단의 배열 하나로 둔다.
  8. `execve`
- 1~5에서 실패하면 자식은 `_exit(127)`로 끝난다. 그러면 Task 7의 재시작과 failed 처리가 그대로 적용된다.
- 호스트 모드(`--sandbox off`)의 동작은 바뀌지 않는다.

- [ ] **Step 1: 실패하는 검증 작성** — 이 태스크의 검증은 Task 10의 QEMU 테스트가 담당한다. 여기서는 호스트에서 돌릴 수 있는 테스트 `tests/unit/test_seccomp.c`만 작성한다. `pkos_seccomp_install()`을 `sandbox.h`에 노출하고, 이를 fork한 자식에서 호출한 뒤 목록에 없는 `getppid()`를 실행하면 자식이 `SIGSYS`로 종료되는 것을 확인한다.
- [ ] **Step 2: 실패 확인** — `make test-unit` / Expected: 링크 실패
- [ ] **Step 3: 구현**
- [ ] **Step 4: 통과 확인** — `make test-unit && make test-host` / Expected: PASS(호스트 모드 동작 불변)
- [ ] **Step 5: Commit** — `git commit -m "Add component sandbox: namespaces, uid, landlock, seccomp, cgroup"`

---

### Task 10: 부팅 이미지와 QEMU 통합 테스트

**Files:**
- Create: `scripts/fetch-kernel.sh`, `scripts/mkimage.sh`, `tests/integration/test_qemu.py`
- Modify: `Makefile`(`image`, `test-qemu`), `docs/superpowers/specs/2026-12-14-pkos-design.md` 3절(의존성 목록에 "busybox: 1단계 테스트 이미지의 콘솔 셸 전용"을 추가. 의존성을 추가할 때는 문서를 갱신해야 한다는 규칙에 따른 것)

**Interfaces:**
- Consumes: 모든 바이너리(정적 링크 빌드 `build/static/bin/*`. Makefile에서 `-static` 변형을 추가한다)
- **도구 설치(개발 환경):** `apt-get update && apt-get install -y qemu-system-x86 busybox-static cpio`
- **`fetch-kernel.sh`:**
  - Ubuntu 24.04의 `linux-image-unsigned-<버전>-generic` 패키지를 `apt-get download`로 받아 `dpkg-deb -x`로 풀고 `build/kernel/vmlinuz`에 둔다.
  - 버전 문자열은 스크립트 상단 변수 하나로 고정한다. 받은 버전을 기록해 보수적 운영 원칙을 지킨다.
  - 이미 있으면 다시 받지 않는다.
- **`mkimage.sh`:**
  - `build/rootfs/`에 다음을 배치한다.
    - `/init`: pkos-init 정적 바이너리
    - `/pkos/bin/{pkos-broker,pkos,logd,clockd,probe}`
    - `/pkos/system`(데모 카탈로그), `/pkos/state`
    - `/bin/busybox`와 `sh`, `cat`, `grep`, `pidof`, `poweroff`, `ls` 심볼릭 링크
    - `/usr/bin/pkos`: `/pkos/bin/pkos`를 가리키는 심볼릭 링크
  - `cpio -o -H newc | gzip`으로 `build/initramfs.cpio.gz`를 만든다.
  - init은 `/pkos/bin/pkos-broker`를 실행한다. 경로는 `ROOT/pkos/bin/pkos-broker`로 고정한다.
- **QEMU 실행 명령:**
  ```
  qemu-system-x86_64 -m 512M -nographic -no-reboot -kernel build/kernel/vmlinuz \
    -initrd build/initramfs.cpio.gz -append "console=ttyS0 panic=-1 lsm=lockdown,yama,landlock"
  ```

- [ ] **Step 1: 실패하는 테스트 작성** — `tests/integration/test_qemu.py` (QEMU stdin과 stdout을 파이프로 연결. 부팅 대기 타임아웃은 120초, TCG 환경을 감안함)
  - `test_boot_and_isolation`:
    - `pkos-init: ready generation 1` 출력
    - `probe: uid=10002`(probe의 카탈로그 인덱스는 2)
    - `probe: state-read DENIED`
    - `probe: netifs=1`(lo만 보임)
    - `probe: log.write@1 DENIED 1`
  - `test_cli_flow`: 셸에 다음을 순서대로 입력하고 출력을 확인한다.
    - `pkos feature remove logging -y` → `적용됨: 세대 2`
    - `pkos status` → `clockd stopped`
    - `pkos rollback` → `롤백됨: 세대 1`
    - 이후 `logd: [clockd] clockd started`가 다시 나타남
  - `test_memory_budget`: `grep VmRSS /proc/$(pidof logd)/status`의 값이 3072 kB 이하. clockd와 probe도 같은 기준. 측정값은 테스트 출력에 기록한다.
  - 각 테스트는 끝에 `poweroff -f`로 QEMU를 종료한다.
- [ ] **Step 2: 실패 확인** — `make test-qemu` / Expected: FAIL(이미지 없음)
- [ ] **Step 3: 스크립트 작성, 정적 빌드 추가, 설계 문서의 의존성 목록 갱신**
- [ ] **Step 4: 통과 확인** — `make image && make test-qemu` / Expected: PASS. 부품이 SIGSYS로 죽으면 init 로그에 failed가 찍힌다. 이 경우 Task 9 허용 목록에 해당 시스템 콜만 추가하고 커밋 메시지에 그 이름을 적는다.
- [ ] **Step 5: Commit** — `git commit -m "Add boot image build and QEMU integration tests"`

---

### Task 11: 벤치마크, 측정 기록, README

**Files:**
- Create: `tests/bench/bench.c`, `docs/benchmarks.md`, `README.md`
- Modify: `Makefile`(`bench`)

**Interfaces:**
- Consumes: broker(Task 5), client(Task 6), proto(Task 4)
- `bench` 출력은 정확히 다음 두 줄이다.
  ```
  connect_us=<평균>
  rtt_us=<평균>
  ```
  - `connect_us`: broker를 fork하고 가짜 부품 두 개를 등록한 뒤 연결 1000회의 평균
  - `rtt_us`: 직통 채널에서 64바이트 메시지 왕복 10000회의 평균
  - 종료 코드: `connect_us > 1000` 또는 `rtt_us > 100`이면 1(설계 문서 11절 목표)

- [ ] **Step 1: bench 작성 후 실행** — Run: `make bench` / Expected: 두 줄 출력, 종료 코드 0
- [ ] **Step 2: `docs/benchmarks.md` 작성** — 다음을 측정 환경(CPU, 커널, QEMU TCG 여부)과 함께 기록한다.
  - bench 결과
  - Task 10의 VmRSS 값
  - QEMU 부팅 로그의 `started <name> in <ms> ms` 값
  - 목표를 넘는 항목이 있으면 그 사실과 원인 추정을 적는다(조정은 설계 문서를 갱신해서 한다).
- [ ] **Step 3: `README.md` 작성** — 프로젝트 한 문단 소개, 빌드와 테스트 명령(`make all test-unit test-host image test-qemu bench`), 데모 시나리오, 라이선스(MIT)
- [ ] **Step 4: 전체 검증** — Run: `make all test-unit test-host fuzz image test-qemu bench` / Expected: 모두 성공
- [ ] **Step 5: Commit 후 push** — `git commit -m "Add benchmarks, measurements and README"` 후 `git push -u origin lino/zealous-albattani-fdg994`
