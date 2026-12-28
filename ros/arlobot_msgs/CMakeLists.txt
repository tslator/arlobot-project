# arlobot_msgs — minimal ament_cmake message package (plan §7.1, C14).
# Built into the bridge Docker image only (B3 owns the image); the
# arlobot Python dist never depends on it at import time.
cmake_minimum_required(VERSION 3.16)
project(arlobot_msgs)

# Humble's rosidl generator still uses FindPythonInterp/FindPythonLibs.
if(POLICY CMP0148)
  cmake_policy(SET CMP0148 OLD)
endif()

find_package(ament_cmake REQUIRED)
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  "msg/Status.msg"
)

ament_export_dependencies(rosidl_default_runtime)
ament_package()
