set -eu
cmake -S routes/vapoursynth -B build -DCMAKE_BUILD_TYPE=Release -DPMVS_FETCH_GPU_DEPS=ON -DCMAKE_SHARED_LINKER_FLAGS='-static-libstdc++ -static-libgcc' -DCMAKE_EXE_LINKER_FLAGS='-static-libstdc++ -static-libgcc'
cmake --build build --target pushmpc_vs portable_test --parallel "$(getconf _NPROCESSORS_ONLN)"
/opt/python/cp312-cp312/bin/python -I -B scripts/run-tests.py --in build portable_test
so=routes/vapoursynth/bin/pushmpc_vs.so
echo "--- dynamic dependencies"; objdump -p "$so" | grep NEEDED
max=$(objdump -T "$so" | grep -o 'GLIBC_[0-9.]*' | sort -t. -k2,2n -k3,3n -u | tail -1)
echo "highest GLIBC symbol version: $max"
objdump -p "$so" | grep NEEDED | grep -q 'libstdc++' && { echo "::error::libstdc++ is linked dynamically"; exit 1; }
case $max in GLIBC_2.2[0-8]|GLIBC_2.1*|GLIBC_2.[0-9]) ;; *) echo "::error::needs $max (> 2.28)"; exit 1 ;; esac
