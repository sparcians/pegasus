# Dhrystone Workloads

This directory builds the Dhrystone 2.1 benchmark in three optimization
variants for Pegasus. The default configuration uses 1,000 iterations and
`ARCH_CFG=simple`.

## Prerequisites

Add the appropriate RISC-V cross compiler and its matching `objdump` to
`PATH`:

- Bare-metal: `riscv64-unknown-elf-gcc` and `riscv64-unknown-elf-objdump`
- Linux: `riscv64-unknown-linux-gnu-gcc` and
  `riscv64-unknown-linux-gnu-objdump`

## Build

From the Pegasus repository root, build the bare-metal binaries with the
default Make target:

```sh
make -C workloads/dhrystone
```

This is the `bin-bare-metal` target. It creates:

```text
workloads/dhrystone/bin/dhrystone_opt1.1000.gcc.bare.riscv
workloads/dhrystone/bin/dhrystone_opt2.1000.gcc.bare.riscv
workloads/dhrystone/bin/dhrystone_opt3.1000.gcc.bare.riscv
```

To build the Linux binaries instead:

```sh
make -C workloads/dhrystone bin-linux
```

This creates:

```text
workloads/dhrystone/bin/dhrystone_opt1.1000.gcc.linux.riscv
workloads/dhrystone/bin/dhrystone_opt2.1000.gcc.linux.riscv
workloads/dhrystone/bin/dhrystone_opt3.1000.gcc.linux.riscv
```

## Run on Pegasus

For a bare-metal binary:

```sh
cd <build>/sim
./pegasus workloads/dhrystone/bin/dhrystone_opt1.1000.gcc.bare.riscv
```

Replace `opt1` with `opt2` or `opt3` to run another variant.

Linux binaries require the same stack, global-pointer, thread-pointer, and
system-call-emulation setup used by the Pegasus regression:

```sh
cd <build>/sim
./pegasus \
  --reg "core0.hart0.sp 0x0000003ffffff000" \
  --reg "core0.hart0.gp 0x77000" \
  --reg "core0.hart0.tp 0x7d000" \
  -p top.extension.sim.enable_syscall_emulation true \
  workloads/dhrystone/bin/dhrystone_opt1.1000.gcc.linux.riscv
```

Replace `opt1` with `opt2` or `opt3` to run another variant.
