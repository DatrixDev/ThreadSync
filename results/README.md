# results/

Generated files only:

- `benchmark_<timestamp>.csv` - exported by `threadsync benchmark` (or menu 12).
  Columns: suite, variant, threads, workload, runs, mean_ms, min_ms, max_ms,
  stddev_ms, throughput, throughput_unit, speedup, efficiency, completed,
  failed, avg_wait_us, contention, verified, cpu_count.
- `report_<module>_<timestamp>.txt` - a module report saved from the TUI
  report screen (key `s`).

The folder is empty in the source package: numbers must come from running
the program on the target machine, never from a file shipped with the code.
