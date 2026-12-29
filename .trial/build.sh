#!/usr/bin/env bash
# build.sh <variant>
set -euo pipefail
v="$1"; out=timings; mkdir -p $out
own() { python .trial/own.py; }
clean() { local a=() one; for one in $(own); do a+=(--package "$one"); done; cargo clean "${a[@]}" 2>&1 | tail -1; }
A=(--package=showcase --package=plana_playtest --package=third_person_sample --package=first_person_sample --package=template_3d --package=plana_runtime)
B=(--workspace "${A[@]/#--package=/--exclude=}")
t=(); p=(--workspace)
case "$v" in
  splita*) p=("${A[@]}") ;; splitb*) p=("${B[@]}") ;;
  rest*) t=(--tests); p=(--workspace --exclude plana_render --exclude plana_playtest --exclude showcase --exclude plana_runtime --exclude plana_agent) ;;
  levels*) t=(--tests); p=(--package plana_playtest --package showcase) ;;
esac
case "$v" in *nounit*) python .trial/nounit.py ;; esac
case "$v" in rest*|levels*) source <(cargo llvm-cov show-env --sh) ;; esac
build() {
  local s=$SECONDS; cargo test "${t[@]}" "${p[@]}" --no-run --timings > $1.log 2>&1 || { tail -40 $1.log; exit 1; }
  echo "RESULT $v $1 $((SECONDS - s)) s, compiled $(grep -c ' Compiling ' $1.log)"; cp target/cargo-timings/cargo-timing.html $out/$v-$1.html
}
if [ "$v" = sccache ]; then
  export RUSTC_WRAPPER=sccache SCCACHE_DIR="$PWD/sccache-store" SCCACHE_CACHE_SIZE=20G
  build cold; du -sh "$SCCACHE_DIR" | sed 's/^/RESULT store /'
  cargo clean; sccache -z >/dev/null; build same; sccache -s | sed 's/^/RESULT /' | head -30
  clean; echo 'pub const TRIAL: u32 = 1;' >> engine/render/src/lib.rs; build render_changed
  clean; echo 'pub const TRIAL: u32 = 1;' >> engine/world/src/lib.rs; build world_changed
else
  build restored; clean; build own_only
fi
