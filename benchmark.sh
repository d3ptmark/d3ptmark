#!/usr/bin/env bash
# Headless benchmark of both binaries: OpenGL, then the selected presets/backends.
#
#   ./benchmark.sh [demo]
#
# D3_RESOLUTION defaults to 1280x1024 physical pixels (not Retina points).
# Presets scale the traced resolution from it (r_ptRenderScale); no quality overrides.
#
# D3_BASEPATH: directory containing base/. On Mac prefer build/, otherwise d3data/.
# D3_BUILD_DIR, D3_OUT, D3_BINARIES, D3_BACKENDS and D3_PRESETS override the run matrix.
# D3_APPLE_POWER_SNAPSHOT optionally reads an already running external collector.
# This script never starts powermetrics/sudo. See docs/PathTracer.md.
# Results: results/<timestamp>/summary.csv and one directory per run with
#   console.log
#   ptreports|glreports/benchmark/run_00001/   metadata.json, frames.csv, settings.csv, telemetry.csv
# Images remain disabled (save_image 0).

cd "$(dirname "$0")" || exit 1
DEMO="${1:-demo1.demo}"
RES="${D3_RESOLUTION:-1280x1024}"
BUILD="${D3_BUILD_DIR:-$PWD/build}"
if [ "$(uname -s)" = Darwin ]; then
	DEFAULT_BACKENDS="opencl"
	DEFAULT_BASEPATH="$BUILD"
else
	DEFAULT_BACKENDS="cuda opencl"
	DEFAULT_BASEPATH="$PWD/d3data"
fi
if [ ! -d "$DEFAULT_BASEPATH/base" ]; then
	if [ -d "$PWD/d3data/base" ]; then
		DEFAULT_BASEPATH="$PWD/d3data"
	else
		DEFAULT_BASEPATH="$BUILD"
	fi
fi
BASEPATH="${D3_BASEPATH:-$DEFAULT_BASEPATH}"
OUT="${D3_OUT:-$PWD/results/$(date +%Y%m%d_%H%M%S)_$$}"
PRESETS="${D3_PRESETS:-low:1 gameplay_low:1 cinematic_low:1}"
BACKENDS="${D3_BACKENDS:-$DEFAULT_BACKENDS}"
BINARIES="${D3_BINARIES:-d3ptmark-pt d3ptmark-le}"
SNAPSHOT="${D3_APPLE_POWER_SNAPSHOT:-}"
if [[ ! "$RES" =~ ^[1-9][0-9]*x[1-9][0-9]*$ ]]; then
	echo "D3_RESOLUTION must be WIDTHxHEIGHT in physical pixels" >&2
	exit 1
fi
if [ ! -d "$BASEPATH/base" ]; then
	echo "Doom 3 data not found: $BASEPATH/base (set D3_BASEPATH)" >&2
	exit 1
fi
if [ -n "$SNAPSHOT" ] && [[ "$SNAPSHOT" != /* ]]; then
	echo "D3_APPLE_POWER_SNAPSHOT must be an absolute path" >&2
	exit 1
fi
for entry in $PRESETS; do
	if [[ ! "$entry" =~ ^[a-z_]+:[1-9][0-9]*$ ]]; then
		echo "D3_PRESETS requires preset:spp pairs" >&2
		exit 1
	fi
done

mkdir -p "$OUT" || exit 1
echo "run,exit_code,fps" > "$OUT/summary.csv"
echo "Data: $BASEPATH; output: $OUT"
echo "Physical drawable: $RES; presets: $PRESETS; backends: $BACKENDS"
echo "Images: disabled; optional power snapshot: ${SNAPSHOT:-disabled}"
FAILED=0
RAN=0

run() {	# name binary engine-args...
	local name="$1" binary="$2"
	shift 2
	echo "== $name"
	mkdir -p "$OUT/$name" || return 1
	# savedata is shared so the OpenCL kernel cache is reused; the run's screenshots and
	# reports are moved into its own directory afterwards
	"$BUILD/$binary" --headless +set fs_basepath "$BASEPATH" +set fs_savepath "$OUT/savedata" \
		+set fs_configpath "$OUT/config/$name" +set com_skipIntroVideos 1 +set r_screenshotFormat 2 \
		+set r_ptApplePowerSnapshot "$SNAPSHOT" +set r_windowHighDPI 0 +set r_fullscreen 0 \
		+set r_mode -1 +set r_customWidth "${RES%x*}" +set r_customHeight "${RES#*x}" \
		"$@" > "$OUT/$name/console.log" 2>&1
	local code=$?
	if [ -d "$OUT/savedata/base/screenshots" ]; then
		mv "$OUT/savedata/base/screenshots"/* "$OUT/$name/" 2>/dev/null
		rmdir "$OUT/savedata/base/screenshots"
	fi
	local fps
	fps=$(sed -n 's/.*Effective playback: \([0-9.]*\).*/\1/p' "$OUT/$name/console.log" | tail -1)
	echo "$name,$code,$fps" | tee -a "$OUT/summary.csv"
	return $code
}

for binary in $BINARIES; do
	if [ ! -x "$BUILD/$binary" ]; then
		echo "$BUILD/$binary not found, skipping it"
		continue
	fi
	RAN=1
	run "${binary#d3ptmark-}_opengl" "$binary" +r_glBenchmark "$DEMO" uncapped save_image 0 || FAILED=1
	for backend in $BACKENDS; do
		# warm-up on a one-frame demo: compiles/caches the OpenCL kernels outside the measured
		# runs, and skips backends this binary or machine cannot use
		run "${binary#d3ptmark-}_${backend}_warmup" "$binary" +set r_ptBackend "$backend" \
			+r_ptBenchmark shot_demo001 1 uncapped save_image 0 || continue
		for entry in $PRESETS; do
			preset="${entry%:*}" spp="${entry#*:}"
			run "${binary#d3ptmark-}_${backend}_${preset}" "$binary" +set r_ptBackend "$backend" \
				+set r_ptPreset "$preset" +r_ptBenchmark "$DEMO" "$spp" uncapped save_image 0 || FAILED=1
		done
	done
done

echo "summary: $OUT/summary.csv"
[ "$RAN" = 1 ] || exit 1
exit "$FAILED"
