# Chipyard devcontainer

This devcontainer has everything needed to build Chipyard. Your checkout is mounted from
the host at `/home/vscode/chipyard`, and everything you build stays there, so rebuilding
the container doesn't lose it.

| I want to... | Go to |
|---|---|
| Build Chipyard for the first time | [1. Build](#1-build) |
| Continue a build that failed | [2. Resume a failed build](#2-resume-a-failed-build) |
| Check that the build works | [3. Test the build](#3-test-the-build) |
| Use it in a new terminal | [4. Daily use](#4-daily-use) |
| Rebuild everything or a single step | [5. Rebuild](#5-rebuild) |
| Fix an error | [6. Troubleshooting](#6-troubleshooting) |
| Know what differs from upstream Chipyard | [7. Background](#7-background) |

## 1. Build

**On the host, before opening the container:** `/opt/Xilinx` (the Vivado install) and
`~/.Xilinx` must exist, or the container won't start. Create the second one with
`mkdir -p ~/.Xilinx`. If you don't use Vivado, remove both from `mounts` in
`devcontainer.json`.

**In VS Code:** run "Dev Containers: Reopen in Container". Then, in a terminal:

```bash
cd ~/chipyard
conda activate base
./build-setup.sh riscv-tools
```

It takes from about 10 minutes on a fast machine to an hour or more, and ends with
`Setup complete!`. Until then:

- **Decline VS Code's "Import build" prompt** (from the Metals extension). Importing too
  early puts files where the submodules need to go. Import it after the build.
- **Run only one `build-setup.sh` at a time.** Two at once break each other's environment.

### Leaving out FireSim

FireSim (steps 6 and 7) is included. If you don't need it, skip it to save time and
several GB of downloads:

```bash
./build-setup.sh riscv-tools --skip-firesim
```

To add it later, run the build with `--resume` and without `--skip-firesim`.

### The build steps

| Step | What it does |
|---|---|
| 1 | Conda environment (`.conda-env`, 5-7 GB) |
| 2 | Submodules |
| 3 | RISC-V tools: Spike, proxy kernel, tests |
| 4 | ctags |
| 5 | Compile the Chipyard Scala sources |
| 6, 7 | FireSim, and compile its Scala sources |
| 8, 9 | FireMarshal, and its base Linux images |
| 10 | CIRCT (`firtool`) |
| 11 | Clean up |

## 2. Resume a failed build

Fix the cause (see [Troubleshooting](#6-troubleshooting)), then run the same command
again with `--resume`:

```bash
conda activate base
./build-setup.sh riscv-tools --resume
```

It skips the steps that already finished. If step 1 was interrupted, it deletes the
incomplete conda environments and starts that step again.

`--resume` doesn't notice changed sources. If you pulled or edited something after a step
finished, [redo that step](#redo-one-step).

## 3. Test the build

Run these from `~/chipyard`, after `source env.sh`.

**Compiler and Spike** (seconds). Prints `Hello world from core 0, a spike`:

```bash
cmake -S tests -B tests/build && cmake --build tests/build --target hello
spike tests/build/hello.riscv
```

**Simulated Rocket core** (compiles a simulator the first time). Prints
`Hello world from core 0, a rocket`:

```bash
make -C sims/verilator -j16 CONFIG=RocketConfig run-binary BINARY=$PWD/tests/build/hello.riscv LOADMEM=1
```

**Linux in QEMU.** Log in as `root`, leave with `poweroff`:

```bash
marshal launch br-base.json
```

## 4. Daily use

In every new terminal:

```bash
cd ~/chipyard
source env.sh
```

This activates Chipyard's conda environment, sets `$RISCV`, and puts the RISC-V tools and
`marshal` on `PATH`.

## 5. Rebuild

### Redo one step

Delete its record, then resume. For example, step 5:

```bash
rm .conda-env/.chipyard-setup/step-5
./build-setup.sh riscv-tools --resume
```

Steps 6 and 7 belong together, and so do 8 and 9: delete both records.

### Start over

```bash
conda activate base
rm -rf .conda-env .conda-lock-env
./build-setup.sh riscv-tools
```

## 6. Troubleshooting

Find the error message below. Unless it says otherwise, continue with
[`--resume`](#2-resume-a-failed-build) after the fix.

### VS Code

**`No Python found. Would you like to install uv and use it to install Python?`**
Decline, and rebuild the container. Its image is old and lacks the system Python that VS
Code looks for.

**Metals log: `Scala instance jar ... doesn't exist!`** or **`dependency missing ... -sources.jar`**
The editor's project files (`.bloop/`) point to downloaded jars that are gone. Press
`Ctrl+Shift+P` and run "Metals: Import build". This only affects editor features, not the
Chipyard build. It shouldn't return after a container rebuild, because the jars are now
[kept in Docker volumes](#scala-download-volumes).

### Step 1: conda

**`CondaError: Run 'conda init' before 'conda activate'`**
The container image is old. Rebuild it, or run this in the current terminal:
```bash
source /opt/conda/etc/profile.d/conda.sh
```

**`Conda environment directories already exist!`**
There was an earlier build. Use `--resume` to continue it, or [start over](#start-over).

**`.conda-env has no record of completed steps, so --resume cannot be used`**
The environment was made before `--resume` existed. Skip the finished steps by hand, for
example to continue at step 5:
```bash
source env.sh
./build-setup.sh riscv-tools -s 1 -s 2 -s 3 -s 4
```

**`conda-lock install` prints its help text and exits**
The lockfile is missing. Restore it, then [start over](#start-over):
```bash
git checkout -- conda-reqs/conda-lock-reqs/
```

**`zstd C API versions mismatch`**
The container image is old. Rebuild it.

### Step 2: submodules

**`destination path '...' already exists and is not an empty directory`**
Usually the project was imported in VS Code before the submodules were downloaded. Just
use `--resume`: it removes the generated files. If it warns that a directory contains
other files, move those away first.

**`clone of 'https://github.com/ibm/rocc-software' ... failed`**
That repository no longer exists. This checkout already works around it, so update your
checkout ([details](#gemminis-rocc-software)).

### Step 3: RISC-V tools

**`undefined reference to __isoc23_strtol`**
The conda lockfiles are for an older glibc, usually after merging upstream.
[Regenerate them](#glibc-239-lockfiles).

**`.conda-env/bin/install: not found`**
Two builds were running at once. Stop both and [start over](#start-over).

### Step 5: Scala

**`not found: object gemmini`** or **`not found: type Gemmini`**
The Gemmini submodule is empty. See [Empty submodules](#empty-submodules).

### Step 6: FireSim

**`git-lfs: not found`** or **`FireSim needs git-lfs`**
The container image is old. Rebuild it, or install the tool in the current one:
```bash
sudo apt-get update && sudo apt-get install -y git-lfs
```
Then continue with `--resume`. It also completes the submodules that the
failed run left without files.

### Steps 8 and 9: FireMarshal

**Step 8 seems frozen**
It is cloning the Linux kernel, which can show nothing for about 10 minutes. Wait. This
size should grow eventually:
```bash
du -sh .git/modules/software/firemarshal/modules/riscv-linux
```

**`FileNotFoundError: 'depmod'`** or **`cpio is not installed`**
The container image is old. Rebuild it, or install the tools in the current one:
```bash
sudo apt-get update && sudo apt-get install -y kmod cpio
```

**Linux panics at boot: `VFS: Unable to mount root fs on unknown-block(0,0)`**
The image was built without `cpio`, which FireMarshal doesn't report. Install it as above,
then rebuild the image, and any other Linux image built without it:
```bash
source env.sh
marshal clean br-base.json && marshal build br-base.json
```

### Step 10: CIRCT

**`download-release-or-nightly-circt.sh: No such file or directory`**
The `tools/install-circt` submodule is empty. See [Empty submodules](#empty-submodules).

**`If conda initialization skipped, $RISCV variable must be defined`**
You used `-s 1` without Chipyard's environment. Use `--resume` instead, or run
`source env.sh` first.

### Empty submodules

A submodule can end up with no files in it, for example when step 2 is interrupted or the
files are deleted on the host. A plain `git submodule update` doesn't bring them back.
Force it:

```bash
git submodule update --init --force <path>      # e.g. generators/gemmini
```

This **discards local changes** in that submodule, so only use it when files are missing.
Step 2 repairs submodules that were never checked out by itself.

If `git status` instead shows new or changed files in a submodule after a build (for
example in `toolchains/riscv-tools/riscv-tools-feedstock`), that is normal build output.
To hide it:

```bash
git config submodule.<path>.ignore dirty
```

## 7. Background

You don't need this section to build. It explains how this setup differs from upstream
Chipyard, for maintaining it or for building outside the container.

This checkout is `dev` merged with upstream `main` (June 2026 release, `0acc1e1d`).
`dockerfiles/Dockerfile` is something else: upstream's CI image, which clones Chipyard
itself.

### What the image adds

On top of Ubuntu 24.04 (glibc 2.39), `.devcontainer/Dockerfile` installs:

| Tool | Why |
|---|---|
| Miniforge in `/opt/conda`, pinned by `MINIFORGE_VERSION` | Step 1 needs conda |
| `kmod` and `cpio` | FireMarshal needs them to build Linux images |
| `git-lfs` | FireSim's AWS F2 submodules keep files in Git LFS (about 750 MB) |
| `python3` (3.12) | Only for VS Code. Chipyard uses Python 3.10 from `.conda-env` |
| X11 and font libraries | Vivado needs them |

`/opt/conda` is writable through the `conda` group instead of by owner, because VS Code
changes the user's uid to match the host's.

### Scala download volumes

Rebuilding the container deletes everything outside the checkout, except these two
directories, which `devcontainer.json` puts in Docker volumes:

| Directory | Volume | Contents |
|---|---|---|
| `~/.cache/coursier` | `chipyard-coursier-<id>` | Jars and the JDK downloaded by sbt and Metals (1-2 GB) |
| `~/.sbt` | `chipyard-sbt-<id>` | The Scala version that sbt itself runs on, when started by Metals |

This saves downloading them again, and keeps the paths in `.bloop/` valid. Each checkout
has its own volumes. They only hold downloads, so deleting them is safe. To do that, for
example if a jar is corrupt, delete the container first, then on the host:

```bash
docker volume ls --filter name=chipyard-     # find the names
docker volume rm <name>
```

Then reopen the container and run "Metals: Import build".

### Building outside the container

On Ubuntu 24.04, install the same prerequisites yourself (`git-lfs` is only for FireSim):

```bash
sudo apt-get update && sudo apt-get install -y kmod cpio git-lfs
cd /tmp
curl -fsSLO "https://github.com/conda-forge/miniforge/releases/latest/download/Miniforge3-Linux-x86_64.sh"
bash Miniforge3-Linux-x86_64.sh -b -p "$HOME/miniforge3"
```

Run `source ~/miniforge3/etc/profile.d/conda.sh` in each new terminal before
`conda activate` or `source env.sh`. A build made in the container doesn't work on the
host, or the other way around, because `env.sh` and `.conda-env` contain absolute paths.

### glibc 2.39 lockfiles

The conda lockfiles must match the system's glibc. Upstream's are for 2.34; the ones
committed here are for 2.39 (`sysroot_linux-64=2.39`).

If a merge brings back the 2.34 lockfiles, step 1 **doesn't notice**, because it only
checks `conda-reqs/chipyard-base.yaml`. Step 3 then fails. To regenerate the lockfiles
and build with them, delete the environments and run:

```bash
conda activate base
rm -rf .conda-env .conda-lock-env
./build-setup.sh riscv-tools --use-unpinned-deps
```

Chipyard is tied to `conda-lock` 2.5.7 (4.1.0 conflicts with other pinned packages), which
needs two workarounds:

- `build-setup.sh` runs it with Python 3.12, because it crashes on 3.15.
- `generate-conda-lockfiles.sh` passes it a new URL for the PyPI name mapping, because the
  built-in one is dead.

### Gemmini's `rocc-software`

The pinned `gemmini-rocc-tests` gets `rocc-software` from `github.com/ibm/rocc-software`,
which no longer exists. Upstream switched to `ucb-bar/rocc-software`, a copy that doesn't
contain the pinned commit. Step 2 therefore clones that copy at a fixed commit
(`9492c0ab`) and tells git to ignore the difference.

The workaround is in `scripts/init-submodules-no-riscv-tools-nolog.sh`. Remove it once
`gemmini-rocc-tests` is updated past `0dd98db`.

### Script changes

| Script | Change |
|---|---|
| `scripts/build-setup.sh` | `--resume`; checks for `git-lfs` before setting up FireSim; step 9 checks for `cpio`; step 10 restores an empty `install-circt` |
| `scripts/init-submodules-no-riscv-tools-nolog.sh` | Cleans up generated files, repairs empty submodules, `rocc-software` workaround |
| `scripts/firesim-setup.sh` | Completes FireSim submodules left without files by a failed run |
| `scripts/generate-conda-lockfiles.sh` | New PyPI mapping URL |

`--resume` keeps its records in `.conda-env/.chipyard-setup/`. It doesn't work with
`--conda-env-name`.
