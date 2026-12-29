# {display_name}

프라나 엔진으로 만드는 게임입니다.
엔진은 이 폴더 밖에 설치되어 있고, 엔진을 업데이트해도 이 폴더의 파일은 바뀌지 않습니다.

| 폴더, 파일 | 내용 |
| --- | --- |
| `{name}.plana` | 게임의 이름, 첫 씬, 언어 (JSON). 탐색기에서 더블클릭하면 이 게임이 Editor에서 열립니다 |
| `content/scenes`, `content/prefabs`, `content/materials` | 씬, 프리팹, 재질 (JSON) |
| `content/tuning` | 입력과 조정 값 |
| `src`, `Cargo.toml` | 게임의 Rust 코드. 처음에는 없고, 그동안은 엔진의 템플릿이 1인칭 이동을 맡습니다 |
| `content/cooked`, `target` | 엔진이 만드는 파일. 고치지 않습니다 |

- 이 폴더의 파일은 `game://`로, 엔진의 파일은 `engine://`로 적습니다.
  엔진의 파일은 고치지 않고 이 폴더로 복사해 씁니다.
- `plana`는 설치된 엔진 폴더의 실행 파일입니다.
  `plana --game <이 폴더>`는 플레이, `--editor`를 더하면 Editor, `--content-check --log-level warn`은 JSON 검사입니다.
- 새 게임 규칙이 필요하면 `plana --game <이 폴더> --add-code`로 코드를 만듭니다.
  엔진의 crate는 `Cargo.toml`에 적지 않아도 `plana_world`처럼 이름으로 쓸 수 있습니다.
  로그는 `use plana_core::log;` 뒤에 `log::info!`, `log::warn!`, `log::error!`로 남깁니다.
- 코드는 `cargo`로 빌드하지 않습니다.
  `plana`가 게임을 열 때 자기 컴파일러로 빌드하고, Editor 안에서는 `engine_rebuild_restart` 명령이 빌드해 실행 중인 게임에 넣습니다.
- 이미 있는 것을 다시 만들지 않습니다.
  - 캐릭터의 걷기, 점프, 움직이는 발판: `CharacterMovement` 컴포넌트와 코드의 `PlayerCharacters`.
  - 화면의 키 안내: `InputPrompt` 노드에 액션 이름을 적으면 플레이어가 바꾼 키의 그림이 나옵니다.
    문구에 키 이름을 적지 않습니다.
  - 공격 범위처럼 눈으로 확인할 선: `mut lines: SrvMut<DebugDraw>`를 받는 시스템에서 `lines.wire_sphere(...)`.
- `Query`로 받은 `Transform`은 필드에 바로 대입할 수 없고 `transform.edit(|it| it.position = next)`로 바꿉니다.
- 게임 규칙의 테스트는 `tests/all/main.rs`에 적고 `plana --game <이 폴더> --test`로 돌립니다.
  테스트에서도 게임의 crate와 엔진의 crate를 이름으로 쓸 수 있고, 하나라도 실패하면 종료 코드가 1입니다.
- `plana --game <이 폴더> --package <새 폴더>`는 배포할 패키지를 만듭니다.
