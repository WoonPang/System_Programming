# fic · 파일 무결성 검사 및 변경 탐지

`fic`는 기준 시점과 현재 폴더를 비교하는 Linux용 C11 명령줄 도구다. 게임 런처에서 파일 무결성 검사를 실행해 게임이 다시 작동한 경험에서 출발했다. 과제 폴더를 백업한 뒤 변경된 파일을 찾아 제출 전에 다시 복사할 대상을 판단하는 데 쓸 수 있다.

`init`은 일반 파일의 상대 경로, 크기, 수정 시각(초·나노초), CRC32를 기준으로 저장한다. `check`는 두 목록에서 같은 상대 경로를 짝짓고, 크기·수정 시각·CRC32 중 하나라도 다르면 `MODIFIED`로 표시한다. 완료 결과는 `report.log`에 기록한다.

CRC32는 크기와 수정 시각이 같아도 바이트가 달라진 경우를 찾기 위해 사용했다. 파일을 최대 64 KiB씩 읽으며 계산하고 검사값은 파일마다 16진수 8자리로 저장한다. 서로 다른 내용이 같은 값을 만들 수 있으므로 백업 자료의 우발적인 변경을 확인하는 용도로 사용한다. [비교 규칙과 설계 근거](docs/fic_user-scenario.md#46-같은-경로의-변경-판정과-crc32-선택-근거)

## 실행 환경

- Linux 일반 사용자 계정, C11 컴파일러, `make`.
- 시연과 자동 테스트에는 Python 3이 필요하다. Alpine Linux 3.24.4(aarch64), GCC 15.2.0, Python 3.14.11에서 검증했다.
- 대상 디렉토리와 상태 디렉토리를 먼저 만든다. 상태 디렉토리는 대상 트리 밖에 둔다.

## 빌드와 전체 시연

아래 명령은 저장소 루트에서 실행한다.

~~~sh
cd src
make
sh demo.sh
make test
~~~

시연 스크립트는 임시 디렉토리에 예시 자료를 만들고 종료할 때 정리한다. 정상 검사, 잘못된 인자와 읽기 오류, 동시 요청, SIGINT를 순서대로 확인한다. 개별 상황을 보려면 같은 `src/` 디렉토리에서 다음 명령을 실행한다.

### 1. 정상 실행과 결과 검증

~~~sh
work=$(mktemp -d)
mkdir -p "$work/data/sub" "$work/state"
printf 'abc' > "$work/data/sub/edit.txt"
printf 'old' > "$work/data/old.txt"

./fic init "$work/data" "$work/state"
./fic check "$work/data" "$work/state"
cp "$work/state/baseline.tsv" "$work/baseline.before"

python3 - "$work/data/sub/edit.txt" <<'PY'
import os
from pathlib import Path
import sys

file = Path(sys.argv[1])
before = file.stat()
file.write_bytes(b"xyz")
os.utime(file, ns=(before.st_atime_ns, before.st_mtime_ns))
after = file.stat()
assert (before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns)
PY
mv "$work/data/old.txt" "$work/old.txt"
printf 'new' > "$work/data/new.txt"

status=0
./fic check "$work/data" "$work/state" > "$work/output" || status=$?
cat "$work/output"
printf 'exit=%s\n' "$status"
test "$status" -eq 1
cmp "$work/output" "$work/state/report.log"
cmp "$work/baseline.before" "$work/state/baseline.tsv"
~~~

첫 검사는 변경 0건을 출력한다. 두 번째 검사는 `ADDED new.txt`, `DELETED old.txt`, `MODIFIED sub/edit.txt`를 출력한다. `abc`에서 `xyz`로 바뀐 파일은 모두 3바이트이며, 수정 시각을 복원해도 CRC32가 `352441c2`에서 `eb8eba67`로 달라진다.

### 2. 동일 상태 디렉토리에 대한 동시 요청

~~~sh
python3 test_fic.py ./fic FicTests.test_05_competing_fic_process
~~~

테스트가 첫 검사 자식을 잠시 정지시켜 경쟁 시점을 고정한다. 같은 상태 경로를 쓰는 두 번째 검사가 `busy`와 코드 2를 반환하는지, 첫 검사 종료 후 재실행이 가능한지 확인한다.

### 3. 잘못된 입력

~~~sh
status=0
./fic check ./data || status=$?
printf 'exit=%s\n' "$status"
test "$status" -eq 2
~~~

상태 경로가 빠져 사용법과 코드 2가 표시된다. 읽기 권한 오류와 기존 기준·로그 보존은 Linux 일반 계정에서 아래 명령으로 확인한다.

~~~sh
python3 test_fic.py ./fic FicTests.test_03_unreadable_preserves_outputs
~~~

### 4. SIGINT로 실행 중 중단

~~~sh
python3 test_fic.py ./fic FicTests.test_04_sigint_cancels_and_reaps
~~~

테스트가 부모에게 Ctrl+C와 같은 SIGINT를 보낸다. 확정 전이면 `CANCELLED`와 코드 130이 반환된다. 기존 기준·로그 보존, 임시 파일 정리, 자식 회수, 재실행 성공을 함께 검사한다.

| 종료 코드 | 의미 |
|---|---|
| 0 | 기준 생성 성공 또는 변경 없는 검사 |
| 1 | 검사를 완료했고 변경을 발견함 |
| 2 | 인자, 기준, 잠금, 스캔 또는 저장 오류 |
| 130 | 확정 전 SIGINT로 취소 |

## 제출 문서

- [사용자 시나리오와 UML](docs/fic_user-scenario.md)
- [요구사항·기능·함수·테스트 명세](docs/fic_spec.xlsx)
- [최종 보고서 PDF](docs/fic_report.pdf) · [XeLaTeX 원본](docs/fic_report.tex)
- [발표자료 PDF](slides/fic_slides.pdf)

보고서는 XeLaTeX와 한글 패키지 `kotex`로 빌드한다. Noto CJK 글꼴이 있으면 우선 사용하고, 기본 은글꼴로도 빌드할 수 있다. 저장소 루트에서 다음 명령을 실행한다.

~~~sh
cd docs
xelatex -halt-on-error fic_report.tex
xelatex -halt-on-error fic_report.tex
~~~

## 시연 영상

Linux 시연 영상은 54초이며, 정상 검사와 변경 감지, 잘못된 입력과 읽기 권한 오류, 동시 요청 및 SIGINT 중단을 확인할 수 있다.

- [Google Drive에서 시연 영상 보기](https://drive.google.com/file/d/1JJbvLFCV36tjoDQdEGEVHsp5bApRbbqy/view?usp=sharing)
- [GitHub 저장소의 원본 MP4](demo/fic_demo.mp4)

## 참고

- [RFC 1952 부록 8, CRC-32 계산 예제](https://www.rfc-editor.org/rfc/rfc1952.html)
