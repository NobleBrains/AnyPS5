# libc

## add Functional

- [Run report callers](../../../core/libs/prx/libc/src/RunReport.cpp) (libc) - `missing.functions[].callers` takes the first guest address that `backtrace` (`CaptureStackBackTrace` on Windows) returns; no converted title has been run, so how the offset maps to the title's own file, on Windows in particular, is not verified. A missing function reached with no guest frame within 32 frames has no `callers`. The Windows and macOS child-process test of a recorded caller is not built.
