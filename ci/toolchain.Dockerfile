# The image every release-gate group and the coverage run work in: the pinned Python tooling, and
# PlatformIO with the toolchains it installs the way a build installs them. CI tags the image with a
# hash of what decides its contents (scripts/toolchain_key.py), and builds it only when the registry
# has no such tag.

# The runners' job image (machine-setup's tools/ci-job-image): Ubuntu with git, zstd, node for the
# JavaScript actions, and Python 3.14, the newest the pioarduino platform runs on. Its
# gitea-act-runner.job-image label comes along, and is what the runners' cleanup finds superseded
# copies of this image by.
FROM ghcr.io/mrnoname3/act-ubuntu:26.04@sha256:fc6a4c8db725a578e335410ca5fc9581f431ba690b39b440379b10aabc61bec0 AS tooling
# g++ for the native tests. The workspace a runner hands a job container is its own user's, and git
# refuses, as root, to work in a repository someone else owns.
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends g++ \
 && rm -rf /var/lib/apt/lists/* \
 && git config --system --add safe.directory '*'
# By path rather than through HOME, which a CI runner may point elsewhere in a job container.
ENV PATH=/opt/pio/bin:$PATH PLATFORMIO_CORE_DIR=/root/.platformio
COPY requirements-dev.txt /tmp/requirements/requirements-dev.txt
COPY ota/requirements.txt /tmp/requirements/ota/requirements.txt
RUN python3 -m venv /opt/pio \
 && /opt/pio/bin/pip install --no-cache-dir -r /tmp/requirements/requirements-dev.txt \
 && rm -rf /tmp/requirements

# PlatformIO gets a venv of its own, so its pins and the tooling's never resolve against each other.
# The project is copied only into this stage, which the published image takes nothing else from.
FROM tooling AS packages
COPY . /tmp/project
# One step, so that what it removes never lands in a layer. Configuring an environment installs what
# it builds with, and `pio project metadata` configures every one in file order: the ESP32 ones before
# the ESP8266 ones that name its esptool. Left out afterwards: the download and install staging, and
# what only another ESP chip or picolibc uses.
RUN python3 -m venv /opt/platformio \
 && /opt/platformio/bin/pip install --no-cache-dir -r /tmp/project/requirements-ci.txt \
 && cd /tmp/project \
 && /opt/platformio/bin/pio project metadata > /dev/null \
 && test -x /root/.platformio/packages/tool-cppcheck/cppcheck \
 && test -d /root/.platformio/packages/tool-esptoolpy/esptool \
 && cd /root/.platformio \
 && rm -rf .cache dist tools packages/toolchain-xtensa-esp-elf/picolibc \
 && find packages/framework-arduinoespressif32-libs packages/toolchain-xtensa-esp-elf/xtensa-esp-elf/lib \
      -mindepth 1 -maxdepth 1 -type d -name 'esp32?*' -exec rm -rf {} +

FROM tooling
ENV PATH=/opt/pio/bin:/opt/platformio/bin:$PATH
COPY --from=packages /opt/platformio /opt/platformio
COPY --from=packages /root/.platformio /root/.platformio
