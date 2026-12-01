# Pending unit tests

These sources are intentionally inactive. They are not listed in CMake and
`HS_ENABLE_PENDING_UT` is not defined by the build. Each source also has a
default-off preprocessor guard, so adding a source alone does not register tests.

| Source | Coverage |
| --- | --- |
| `internal/lily_bytecode.cpp` | Slot masks, queue order, report IDs, quiet bits, binary literals, alignment |
| `hyperscan/lily_regression.cpp` | Duplicate reports, combinations, exhaustion, termination, scratch reuse, serialization, SOM |
| `internal/fdr_differential.cpp` | Scalar oracle versus FDR/NeoFDR, strides/domains, masks/groups, history, flood, termination |
| `hyperscan/block_regression.cpp` | Independent blocks, stream/vector boundaries, EOD, alignment, scan modes |
| `internal/dump_diagnostics.cpp` | All five optional diagnostics, bounds, malformed tables, aliases, dependency cycles |

`pending_ut_util.h` contains shared fixtures; it is guarded by the same macro.
The dump suite additionally requires `DUMP_SUPPORT`.

No tests were executed when these sources were added. Syntax-only compilation
can temporarily define `HS_ENABLE_PENDING_UT=1` without linking or executing a
test binary. This checks compilation, not the correctness of runtime assertions.
The assertions describe intended behavior; pending cases may expose current bugs.

Enabled syntax checks on the local x86 WSL host used the existing build-only
`compare.h` scalar compatibility overlay, since the repository version contains
ARM NEON code. Production headers were not changed. This does not validate ARM
compilation, linking, or runtime results.

Future activation requires both adding the desired sources to the appropriate
unit-test target and explicitly defining `HS_ENABLE_PENDING_UT=1`. No such build
or configuration changes are included here.
The fixtures use `hs_compile_multi_int` and internal Rose structures; a future
target must link compiler internals, for example through the static internal
unit-test target. The directory names alone do not determine link requirements.
