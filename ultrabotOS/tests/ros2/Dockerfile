# Tooling only: the agv-platform sources are mounted read-only at run time, never copied in.
FROM ros:jazzy-ros-base
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libopencv-dev libssl-dev libyaml-cpp-dev \
      ros-jazzy-cv-bridge ros-jazzy-image-transport ros-jazzy-vision-msgs \
      ros-jazzy-tf2-geometry-msgs ros-jazzy-joy ros-jazzy-diagnostic-msgs \
      ros-jazzy-rclcpp-lifecycle ros-jazzy-lifecycle-msgs \
 && rm -rf /var/lib/apt/lists/*
COPY check.sh /check.sh
COPY wrapper /wrapper
RUN useradd --create-home --uid 10001 check
USER check
WORKDIR /home/check
ENTRYPOINT ["/check.sh"]
