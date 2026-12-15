# The Linux release is built in this image, so its conec has LLVM linked in statically.
#
# Why a container: a static link needs libPolly.a, which Debian/Ubuntu's LLVM ships in
# libpolly-23-dev, and apt.llvm.org offers that package only at the newest 23.1.x. A host that
# installed llvm-23-dev earlier has an older LLVM without it, and conec falls back to the shared
# libLLVM (CMakeLists.txt, "No Polly archive"). Here both packages are installed together, so
# they are one version. The host's own LLVM (the nightly Linux tests use it) is left alone.
#
#   docker build -t cone-release-build -f tools/release/linux-build.Dockerfile tools/release
#   docker run --rm -v <work>:/work -v <tools/release>:/rel:ro cone-release-build \
#       python3 /rel/release.py linux --hash <full> --source-tar /work/src.tar.gz --work /work/work --out /work/out
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq \
 && apt-get install -y -qq --no-install-recommends ca-certificates gnupg wget lsb-release \
        build-essential cmake ninja-build python3 git xz-utils \
        zlib1g-dev libzstd-dev libxml2-dev libedit-dev libffi-dev \
 && wget -qO /etc/apt/trusted.gpg.d/apt.llvm.org.asc https://apt.llvm.org/llvm-snapshot.gpg.key \
 && echo "deb https://apt.llvm.org/noble/ llvm-toolchain-noble-23 main" > /etc/apt/sources.list.d/llvm23.list \
 && apt-get update -qq \
 && apt-get install -y -qq --no-install-recommends llvm-23-dev libpolly-23-dev \
 && rm -rf /var/lib/apt/lists/* \
 && test -n "$(find /usr/lib/llvm-23/lib -name 'libPolly.a')" \
 && test "$(dpkg-query -W -f='${Version}' llvm-23-dev)" = "$(dpkg-query -W -f='${Version}' libpolly-23-dev)"

# llvm-config-23 and lsb_release are what release.py's BUILD-INFO.txt asks for
ENV PATH=/usr/lib/llvm-23/bin:$PATH
WORKDIR /work
