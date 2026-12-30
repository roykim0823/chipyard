# Chipyard devcontainer image: installs all prerequisites (apt deps + conda) as a
# non-root `vscode` user, but does NOT clone or build Chipyard. The Chipyard
# source is bind-mounted from the host at /home/vscode/chipyard (see
# devcontainer.json), and you run the build inside the container:
#
#   cd ~/chipyard
#   conda activate base
#   ./build-setup.sh riscv-tools
#
# Derived from chipyard/dockerfiles/Dockerfile, with these fixes/additions:
#   - ubuntu:24.04 (glibc 2.39) instead of 20.04; build-setup.sh auto-regenerates
#     the conda lockfiles for sysroot_linux-64=2.39 (avoids the __isoc23_strtol
#     link error from the stock 2.34-pinned lockfiles).
#   - adds kmod (depmod), required by FireMarshal; the original omits it.
#   - installs a pinned Miniforge release directly (upstream removed the
#     .github/scripts/install-conda.sh bootstrap this image used to fetch).
#   - non-root `vscode` user (uid 1000) with passwordless sudo, for devcontainer use.
#   - does not clone Chipyard (bind-mounted from the host) and does not run the
#     stale `setup.sh` (renamed to build-setup.sh upstream).

FROM ubuntu:24.04

# Miniforge release to install; override with --build-arg MINIFORGE_VERSION=<tag>.
# Releases: https://github.com/conda-forge/miniforge/releases
ARG MINIFORGE_VERSION=26.11.0-0
ARG USERNAME=vscode
ARG USER_UID=1000
ARG USER_GID=1000

ENV DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-c"]

# Host-level deps. Most of Chipyard's toolchain comes from conda; these cover
# cloning, the conda installer, FireMarshal's cached-image unzip, depmod and cpio, a few
# host-compiled helpers, plus basics expected inside a devcontainer.
# git-lfs is for FireSim (build-setup.sh step 6), whose AWS F2 submodules keep
# files in Git LFS; `git lfs install` makes git use it for every user.
# python3 (3.12 on ubuntu:24.04) is for VS Code: its Python extension wants a
# system Python and does not accept the conda one, so without it every rebuild
# prompts to install uv and download the latest Python. Chipyard uses conda's.
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
        wget \
        git \
        git-lfs \
        sudo \
        bc \
        unzip \
        build-essential \
        kmod \
        cpio \
        locales \
        openssh-client \
        less \
        procps \
        python3 \
        python3-venv \
        vim \
    && locale-gen en_US.UTF-8 \
    && git lfs install --system --skip-repo \
    && rm -rf /var/lib/apt/lists/*

# Runtime libraries for the host's Vivado (bind-mounted at /opt/Xilinx, see
# devcontainer.json). Batch-mode synthesis/impl and the GUI/Hardware Manager
# both load these X11/font libs; ubuntu:24.04 base ships none of them.
RUN apt-get update && apt-get install -y --no-install-recommends \
        libx11-6 \
        libxext6 \
        libxrender1 \
        libxtst6 \
        libxi6 \
        libfreetype6 \
        libfontconfig1 \
        libgtk-3-0t64 \
        net-tools \
    && rm -rf /var/lib/apt/lists/*
ENV LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8

# Create the non-root `vscode` user. ubuntu:24.04 ships an `ubuntu` user at
# uid 1000, so remove it first to free the id, then add `vscode` with sudo.
RUN userdel -r ubuntu 2>/dev/null || true \
    && groupadd --gid ${USER_GID} ${USERNAME} \
    && useradd --uid ${USER_UID} --gid ${USER_GID} -m -s /bin/bash ${USERNAME} \
    && echo "${USERNAME} ALL=(ALL) NOPASSWD:ALL" > /etc/sudoers.d/${USERNAME} \
    && chmod 0440 /etc/sudoers.d/${USERNAME} \
    && groupadd --system conda \
    && usermod -aG conda ${USERNAME}

# Install conda (Miniforge) system-wide to /opt/conda. The config matches what
# Chipyard's old install-conda.sh set up: flexible channel priority, ucb-bar
# channel, no prompt changes, no auto-activated base, and conda init for
# login shells (/etc/profile.d). VS Code terminals are interactive non-login
# shells, so /etc/bash.bashrc loads conda too. build-setup.sh creates its own
# conda-lock env, so conda-lock is not installed here.
#
# /opt/conda is writable through the `conda` group rather than owned by the user:
# VS Code changes the user's uid/gid to match the host's but leaves files outside
# the home directory alone, so ownership by uid would not survive that.
RUN installer="Miniforge3-${MINIFORGE_VERSION}-Linux-$(uname -m).sh" \
    && url="https://github.com/conda-forge/miniforge/releases/download/${MINIFORGE_VERSION}" \
    && cd /tmp \
    && curl -fsSLO "${url}/${installer}" \
    && curl -fsSLO "${url}/${installer}.sha256" \
    && sha256sum -c "${installer}.sha256" \
    && bash "${installer}" -b -p /opt/conda \
    && rm "${installer}" "${installer}.sha256" \
    && /opt/conda/bin/conda config --system --set channel_priority flexible \
    && /opt/conda/bin/conda config --system --set changeps1 false \
    && /opt/conda/bin/conda config --system --set auto_activate_base false \
    && /opt/conda/bin/conda config --system --add channels ucb-bar \
    && /opt/conda/bin/conda init --no-user --system bash \
    && echo '. /opt/conda/etc/profile.d/conda.sh' >> /etc/bash.bashrc \
    && /opt/conda/bin/conda clean -afy \
    && chgrp -R conda /opt/conda \
    && chmod -R g+rwX /opt/conda \
    && find /opt/conda -type d -exec chmod g+s {} +

ENV PATH=/opt/conda/bin:${PATH}
USER ${USERNAME}

# Mount points for the Scala cache volumes (see "mounts" in devcontainer.json).
# They must exist here and belong to the user: Docker copies the owner of the
# image's directory to a new, empty volume. Without them the volumes would belong
# to root, and sbt and Metals could not write to them.
RUN mkdir -p ~/.cache/coursier ~/.sbt

WORKDIR /home/${USERNAME}/chipyard

# Build is intentionally left to the user:
#   conda activate base && ./build-setup.sh riscv-tools
CMD ["/bin/bash"]
