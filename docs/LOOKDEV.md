# 룩뎁(Look-dev) 씬: 셰이더·조명 전후 비교

셰이더, 조명, 노출, 톤매퍼, 후처리를 바꿀 때는 이 씬에서 바꾸기 전과 후를 같은 조건으로 찍어 비교합니다.

일반 조명·셰이딩의 CI 골든도 이 씬에서 찍습니다: `tests/golden/`의 `lookdev_day_medium_320x240.png`(낮 무릎 위 샷: PBR 키트, 툰, CSM)와 `lookdev_night_face_320x240.png`(밤 얼굴: 그림자 있는 키 스포트 아래 툰 얼굴), 테스트 `TestLookDevScenes.cpp` `[golden]`.
특정 기능을 지키는 골든(볼류메트릭 빔, 타임라인 컷 전환, 에이전트 캡처, RHI 삼각형·큐브)만 자기 씬에 따로 둡니다.
같은 낮 무릎 위 샷에 FXAA·TAA를 켠 안티에일리어싱 전용 골든 두 장(`lookdev_day_medium_fxaa_320x240.png`, `lookdev_day_medium_taa_320x240.png`)도 있습니다.
의도한 룩 변경이면 골든을 지우고 CI 로그의 `GOLDEN64` 줄(Lavapipe 프레임)을 새 골든으로 커밋하고, 커밋에 이유를 적습니다.

## 구성

- **씬** `content/scenes/lookdev_{day,night,indoor}.scene.json` (JSON을 직접 고칩니다)
  - `day` 구름 낀 낮: 태양 94,000 lux, EV100 14.5, 하늘과 환경광은 야외 머티리얼 샘플 레벨과 같은 HDRI의 1K판 `content/skies/rural_asphalt_road_1k/`(Poly Haven, CC0, 값 1 = 15,000 nits)
    방향광은 HDRI 속 태양과 같은 방향에 놓습니다.
    어두운 풀숲 배경 때문에 자동 노출이 화면을 밝히므로, 카메라의 노출 보정 -0.7 EV로 18% 회색 구를 중간 회색에 맞춥니다.
  - `night` 밤: 가로등 스포트(Toon 키 라이트) + 푸른 달빛 8 lux(실제 보름달 0.3 lux보다 밝게 연출) + 어두운 하늘, EV100 5.5
  - `indoor` 실내: 천장 트랙 스포트(Toon 키 라이트) + 따뜻한 스탠드 800 lm + 벽 두 면, 하늘은 약한 반사광 역할 15 nits, EV100 7.0
  - 각 프리셋의 EV100은 첫 촬영을 보고 캐릭터가 낮과 비슷한 밝기로 읽히도록 맞췄습니다(광원 값은 실제 장비 기준 그대로).
- **키트** `content/models/lookdev_kit/` (생성기 `scripts/content/generate_lookdev_kit.py`, CC0): 받침대 위 18% 회색 구(비금속, 거칠기 0.6)와 크롬 구(금속, 거칠기 0.05), 앞면에 24색 컬러 차트(sRGB 표준값을 선형 알베도로 변환).
- **캐릭터** 공개 테스트 캐릭터 `vroid_sample_a`가 mpfb2 Idle 클립으로 제자리에 서 있습니다(바람 0, 자동 깜빡임 꺼짐).
- **구도** 세 프리셋 씬에 같은 카메라 5개: `Shot_Medium`(무릎 위+키트, 기본 카메라, 골든 구도), `Shot_Full`(전신+키트), `Shot_Face`(얼굴), `Shot_Feet`(발·바닥 접지 그림자, AO), `Shot_Kit`(구와 차트).
- **배경 PBR 씬** `content/scenes/lookdev_materials.scene.json`: 캐릭터 없이 벽으로 둘러싼 마당에 PBR 재질 키트와 상자 반사 프로브를 두고 낮 태양으로 비춥니다.
  카메라는 `Shot_Wide`(기본), `Shot_Floor`(젖은 바닥을 낮게 본 샷, SSR 확인), `Shot_Metals`, `Shot_Specials`입니다.
- **PBR 재질 키트** `content/models/pbr_material_kit/` (생성기 `scripts/content/generate_pbr_material_kit.py`, CC0): 거칠기 0.1~0.9 철 구 5개(다중 산란 보정), 클리어코트 자동차 도장, 알파 블렌드 유리(IOR 1.5), 천(specular 0.3), 보석(IOR 2.4), 클리어코트와 타일 디테일 노멀(`cook.json`)을 얹은 젖은 바닥, 뒷벽.

## 찍기와 비교

```powershell
# 1. 바꾸기 전 빌드로 찍기 (scratch/lookdev/before/, 16장, Debug 빌드로도 동작)
python scripts/capture/lookdev_capture.py --label before
# 2. 코드를 바꾸고 다시 빌드한 뒤 찍기
python scripts/capture/lookdev_capture.py --label after
# 3. 비교 페이지 (scratch/lookdev/compare_before_vs_after/index.html + 이미지 폴더)
python scripts/capture/lookdev_compare.py --before scratch/lookdev/before --after scratch/lookdev/after
```

- 비교 페이지는 슬라이더, 나란히, 차이(×1~×32 증폭), 전만/후만 보기를 지원하고, 이미지마다 바뀐 픽셀 비율을 표시합니다.
  브라우저가 로컬 파일 픽셀 읽기를 막으면 그 폴더에서 `python -m http.server`로 엽니다.
- Visualization mode도 함께: `--views Lit,WorldNormal,OrmMaterial,CsmCascades,ScreenOcclusion`
- 일부만: `--presets night --shots face,feet` (`--shots`를 빼면 씬에 있는 `Shot_*` 카메라를 모두 찍습니다)
- 코드 대신 Tuning 값을 A/B할 때는 같은 빌드에서 `--patch <도메인> '<JSON>'`을 붙여 찍습니다(예: `--patch render '{"auto_exposure_enabled":false}'`).
  씬의 툰 룩은 환경 엔티티의 `Toon` 컴포넌트이므로 씬 파일에서 바꿔 찍습니다.
  적용한 패치는 `manifest.json`과 페이지 상단에 남습니다.
- 실행 파일은 `build/windows-debug` → `windows-release` 순서로 찾고, `--exe`로 지정할 수 있습니다.
  전후를 다른 작업 트리에서 빌드했다면 각각 `--exe`를 주면 됩니다.
- 찍기는 결정적입니다: 씬마다 60틱 진행 후 포즈를 멈춘 채 샷마다 8프레임 렌더(TAA·AO 누적)하고 마지막 프레임을 저장합니다.

## 로컬 전용 캐릭터로 찍기

배포할 수 없는 모델(AGENTS 규칙 `local-only-content`)은 프리셋 씬을 gitignore된 폴더(`content/local/scenes/lookdev/`)에 복사하고, 캐릭터 엔티티의 `mesh_asset_path`·`avatar_asset_path`·`skeleton_asset_path`를 그 모델의 쿠킹된 키로 바꿔 찍습니다.
키가 다르면 `Shot_*` 카메라 높이도 눈 높이에 맞춰 고칩니다.

```powershell
python scripts/capture/lookdev_capture.py --label <이름> --scene-dir engine://local/scenes/lookdev
```

복사한 로컬 씬은 커밋하지 않습니다.

## 머티리얼 샘플 레벨

CC0 스캔 PBR 재질(2K) 16종을 [Blender 매뉴얼의 셰이더 볼](../scripts/content/shader_ball/README.md)에 입혀 두 줄로 놓은 레벨입니다.
하늘과 환경광은 CC0 HDRI이고, 야외 하늘로 열리며 에디터에서 스튜디오 하늘로 바꿀 수 있습니다.
금속, 자동차 도장, 고무, 가죽, 천, 타일, 대리석, 바위, 벽돌, 콘크리트, 회벽, 나무, 흙이 들어 있어 셰이더·조명 변경이 실제 표면에서 어떻게 보이는지 확인합니다.
저장소에 셰이더 볼 메시가 포함되어 있어 Blender를 설치할 필요가 없습니다.
스크립트가 내려받은 텍스처와 HDRI는 `downloads/`에, 생성한 모델과 레벨은 `content/local/`에 저장됩니다.

```powershell
# Poly Haven·ambientCG에서 받아(약 232 MB, sha256 확인) 레벨을 만들기: 쿠커 빌드와 Pillow(pip install pillow) 필요
python scripts/content/fetch_material_samples.py
# 레벨 열기
.\build\windows-release\bin\plana.exe --editor --maximized --scene engine://local/scenes/material_samples/material_samples.scene.json
# 모든 Shot_* 카메라 찍기
python scripts/capture/lookdev_capture.py --label samples --presets material_samples
```

- 텍스처를 블록 압축(BC7)으로 쿠킹하므로 Debug 쿠커로는 10분 넘게 걸리고, Release 쿠커가 있으면 그것을 먼저 씁니다.
- 카메라는 `Shot_Wide`(기본, 전체), 네 개씩 묶은 `Shot_Metals`·`Shot_Soft`·`Shot_Stone`·`Shot_Wood`, 하나를 크게 보는 `Shot_CarPaint`·`Shot_Leather`·`Shot_Brick`입니다.
- 하늘은 `SunAndSky` 엔티티의 Details에서 `Environment`의 `SkyTexturePath`를 바꾸면 바로 바뀝니다.
  야외는 `engine://skies/rural_asphalt_road`, 스튜디오는 `engine://skies/studio_small_09`입니다.
  스튜디오 하늘에서는 `DirectionalLight`의 `Enabled`도 끕니다.
- 방향광은 야외 HDRI 속 태양과 같은 방향에 놓습니다.
  HDRI의 태양은 너무 작고 밝아 환경광에서 잘라 내므로, 직접광과 그림자는 방향광이 맡습니다.
- 재질을 더하려면 스크립트의 `MATERIALS`에 출처와 sha256을 한 줄 더합니다.
  재질마다 `content/local/materials/<이름>/README.md`에 출처와 라이선스가 남습니다.

## 도시 골목 레벨

CC0 스캔 모델과 재질로 만든 작은 도시 골목에 툰 캐릭터를 세운 레벨입니다.
렌더러를 실제 게임에 가까운 화면에서 평가하고, 무엇이 부족한지 고르는 기준 장면으로 씁니다.
낮(`lookdev_day`)과 밤(`lookdev_night`) 두 씬이 같은 배치를 쓰고 조명만 다릅니다.

```powershell
# Poly Haven에서 받아(약 330 MB, sha256 확인) 레벨을 만들기: 쿠커 빌드와 Pillow(pip install pillow) 필요
python scripts/content/fetch_city_alley.py
# 레벨 열기
.\build\windows-release\bin\plana.exe --editor --maximized --scene engine://local/scenes/city_alley/lookdev_day.scene.json
# 모든 Shot_* 카메라를 화면 공간 반사(SSR)까지 켜고 찍기
python scripts/capture/lookdev_capture.py --label alley --presets day,night --scene-dir engine://local/scenes/city_alley --patch render '{"screen_reflection_quality":"High"}'
```

- 앰비언트 오클루전, 블룸, 태양 접촉 그림자, `GiVolume`, `ReflectionProbe`, 데칼은 씬에 켜져 있습니다.
  SSR은 씬이 아니라 World 튜닝 `"render"`의 값이라 찍을 때 `--patch`로 켭니다.
- 카메라는 `Shot_Wide`(기본, 골목 전체), `Shot_Behind`(캐릭터 뒤 눈높이), `Shot_Medium`(캐릭터 상반신), `Shot_Wall`(벽과 소품), `Shot_Ground`(물웅덩이를 낮게 본 샷)입니다.
- 건물 벽은 모듈식 파사드 모델을 3 m 칸으로 쌓고, 맞는 CC0 모델이 없는 바닥·전선·차양·간판은 `scripts/content/city_alley_kit.py`가 만듭니다.
- 배치만 고쳤을 때는 `--scenes-only`로 씬 파일만 다시 씁니다.
- 모델마다 `content/local/models/<이름>/README.md`에 출처와 라이선스가 남습니다.
