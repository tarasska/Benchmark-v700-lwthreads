FC_NASL=/home/tskazhenik/tskazhenik/nasl-tools
FC_BOOST="$FC_NASL/external/boost"

mkdir -p runner/sweep_results
FC_OUT=$(mktemp -d "$PWD/runner/sweep_results/fc_cpu16-31_XXXXXX")

nohup bash -s -- "$PWD" "$FC_NASL" "$FC_BOOST" "$FC_OUT" \
  > "$FC_OUT/run.log" 2>&1 <<'BASH' &
set -euo pipefail

cpp=$1
nasl=$2
boost=$3
out=$4
build="$cpp/build_fiber_fc/$(basename "$out")"

trap 'printf "%s\n" "$?" > "$out/exit-code.txt"' EXIT
cd "$cpp"

lscpu > "$out/cpu.txt"
git -C .. rev-parse HEAD > "$out/revision.txt"
git -C .. submodule update --init -- cpp/json cpp/common/recordmgr </dev/null

cmake -S common/fiber_fc/tests -B "$build/tests" \
  -DBoost_ROOT="$boost" -DBoost_NO_SYSTEM_PATHS=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$build/tests" -j 4
ctest --test-dir "$build/tests" --output-on-failure

common=(
  --nasl-root "$nasl" --boost-root "$boost" --jobs 4
  --variants native control age adaptive
  --ds treiber_stack_fc_opt mcs_queue_fc stack_fiber_fc queue_fiber_fc
  --carriers 16 --cpus 16-31
  --yield-every 100
  --check-every 4 --ready-wait-ns 50000
  --timeout 120
)

# При ошибке пробного прогона основная серия не начинается.
python3 runner/run_fiber_fc_experiment.py "${common[@]}" \
  --batch-sizes 32 --clients 1 16 2048 \
  --time-ms 1000 --repeats 1 --background-fibers 1 \
  --build-root "$build/bg1" --results-dir "$out/smoke"

status=0
for bg in 0 1; do
  if ! python3 runner/run_fiber_fc_experiment.py "${common[@]}" \
    --batch-sizes 4 16 32 64 \
    --clients 1 16 64 256 1024 2048 \
    --time-ms 5000 --repeats 3 \
    --background-fibers "$bg" \
    --build-root "$build/bg$bg" \
    --results-dir "$out/bg$bg"
  then
    status=1
  fi
done
exit "$status"
BASH

printf 'Каталог результатов: %s\n' "$FC_OUT"