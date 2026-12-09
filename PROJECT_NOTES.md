# xv6 Scheduling Project

## Build configurations

The default scheduler is RR. Select another implementation at build time:

```sh
make clean
make qemu SCHEDULER=RR CPUS=1

make clean
make qemu SCHEDULER=MLFQ CPUS=1

make clean
make qemu SCHEDULER=CFS CPUS=1
```

Use `CPUS=1` for the required deterministic scheduler experiments. The code also uses xv6 process locks when built with multiple CPUs.

## Added interfaces

- `getprocs(struct pinfo *buffer, int max_entries)`: returns a snapshot of process metadata. Kernel-to-user transfer uses `copyout`.
- `setnice(int pid, int nice)`: sets a process nice value in the range -20 through 19.
- `ps`: prints process IDs, parent IDs, state, memory size, name and scheduler metadata.
- `mlfqtest`: starts CPU-bound child processes to observe queue selection and aging.
- `cfstest`: exercises the `setnice` system call under CFS.

## MLFQ policy

- Queue 1: round-robin with a five-tick quantum.
- Queue 2: shortest-burst-first selection, using the configured confidence probability to accept each candidate in ascending burst-time order; the final candidate is selected if all earlier candidates are rejected.
- Queue 3: FCFS and non-preemptive until the process yields, sleeps or exits.
- Runnable processes age after 800 waiting ticks in queue 3 (promotion to queue 2) and another 800 waiting ticks in queue 2 (promotion to queue 1). A process is never demoted.
- New processes enter queue 3. `init` and `sh` are assigned queue 1.
- The SJF random source is a 32-bit LCG: `x[n+1] = (1664525*x[n] + 1013904223) mod 2^32`. These are full-period parameters for modulus 2^32.

## CFS policy

CFS selects the runnable process with the smallest virtual runtime and breaks ties by lower PID. It calculates slices from a 12-tick scheduling period with a 2-tick minimum granularity. Runtime is charged in proportion to the standard Linux nice-weight table; new and awakened processes are clamped to at least the minimum active `vruntime`. `setnice` validates the range -20..19 and updates the process weight. `ps` and `procdump` show nice and virtual runtime.

## CFS tests

Build and run the same weighted workload under CFS and RR:

```sh
make clean
make qemu SCHEDULER=CFS CPUS=1
```

At the xv6 prompt, run `ps` and `cfstest`. Repeat with a clean RR build:

```sh
make clean
make qemu SCHEDULER=RR CPUS=1
```

Then run `cfstest` again. The test compares equal-duration loop counters: CFS should give nice 0 roughly three times the CPU share of nice 5 (weights 1024:335), while RR should give them similar shares.

## Tests

For `getprocs`, `getprocstest` checks parent IDs and stable sleeping children; `gpmtest` checks zero, negative, oversized, and invalid-buffer arguments. For MLFQ, `mlfqtest` checks the initial Q3 placement, Q3-to-Q2-to-Q1 aging, and the SJF choice for the lowest burst. With `MLFQ_TRACE=1`, the kernel also prints Q1 quantum expirations and aging promotions. `cfstest` compares equal-duration CPU work under CFS and RR.

Run the short, observable MLFQ demonstration from the host project directory:

```sh
make clean
make qemu SCHEDULER=MLFQ CPUS=1 MLFQ_AGING_TICKS=5 MLFQ_TRACE=1
```

Then, at the xv6 `$` prompt, run:

```text
ps
getprocstest
gpmtest
mlfqtest
ps
```

The test build lowers the aging threshold only to make the two promotions quick to observe; ordinary MLFQ builds retain the required 800-tick threshold. Omit `MLFQ_AGING_TICKS=5` and `MLFQ_TRACE=1` for the normal build. Run existing `usertests` separately as a regression test.
