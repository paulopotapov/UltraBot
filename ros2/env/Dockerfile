# The pinned environment, without the code: scripts/docker.sh mounts the repository.
FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09
ARG ROS_DISTRO=jazzy
ARG MICROMAMBA=https://github.com/mamba-org/micromamba-releases/releases/download/2.10.0-0/micromamba-linux-64
ARG MICROMAMBA_SHA256=443d1d661dae658b6759b11202ab3f914678e4a0fff571d27c0d574182d1b520
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl git patch \
    && rm -rf /var/lib/apt/lists/*
# Only for networks that inspect TLS: docker build --secret id=ca,src=ca-bundle.crt
RUN --mount=type=secret,id=ca if [ -s /run/secrets/ca ]; then export CURL_CA_BUNDLE=/run/secrets/ca; fi \
    && curl -fsSL -o /usr/local/bin/micromamba "$MICROMAMBA" \
    && echo "$MICROMAMBA_SHA256  /usr/local/bin/micromamba" | sha256sum -c && chmod +x /usr/local/bin/micromamba
COPY $ROS_DISTRO.lock /tmp/env.lock
ENV MAMBA_ROOT_PREFIX=/opt/mamba
RUN --mount=type=secret,id=ca if [ -s /run/secrets/ca ]; then export MAMBA_SSL_VERIFY=/run/secrets/ca; fi \
    && micromamba create -y -q -n ros --file /tmp/env.lock && micromamba clean -a -y -q
# The environment has these under their long names only; CMake looks for the short ones
RUN for tool in ar ranlib nm ld strip objcopy objdump readelf; do \
      ln -s "/opt/mamba/envs/ros/bin/x86_64-conda-linux-gnu-$tool" "/usr/local/bin/$tool"; done
RUN git config --system --add safe.directory '*'
ENTRYPOINT ["micromamba", "run", "-n", "ros"]
CMD ["bash"]
